#include "tormix/scarlett2/device_model.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <map>

#include "tormix/mixer/taper.hpp"

namespace tormix::scarlett2 {

namespace {

std::string_view destKey(PortType t) {
  switch (t) {
    case PortType::Analogue: return "line";
    case PortType::Spdif: return "spdif";
    case PortType::Adat: return "adat";
    case PortType::Mix: return "mixer";
    case PortType::Pcm: return "usb";
    case PortType::None: break;
  }
  return {};
}

std::optional<PortType> destType(std::string_view key) {
  for (auto t : {PortType::Analogue, PortType::Spdif, PortType::Adat, PortType::Mix, PortType::Pcm})
    if (destKey(t) == key) return t;
  return std::nullopt;
}

// Channels: physical inputs, then the computer's playback (not the mixes).
bool isChannelType(PortType t) {
  return t == PortType::Analogue || t == PortType::Spdif || t == PortType::Adat || t == PortType::Pcm;
}

std::string channelLabel(Port p) {
  switch (p.type) {
    case PortType::Analogue: return std::format("In {}", p.index + 1);
    case PortType::Spdif: return std::format("S/PDIF {}", p.index + 1);
    case PortType::Adat: return std::format("ADAT {}", p.index + 1);
    case PortType::Pcm: return std::format("Playback {}", p.index + 1);
    default: return {};
  }
}

std::string groupName(PortType t) {
  switch (t) {
    case PortType::Analogue: return "Line outputs";
    case PortType::Spdif: return "S/PDIF outputs";
    case PortType::Adat: return "ADAT outputs";
    case PortType::Mix: return "Mixer inputs";
    case PortType::Pcm: return "To the computer";
    case PortType::None: break;
  }
  return {};
}

std::vector<std::string> sourceLabels(const Model& m) {
  std::vector<std::string> labels;
  for (int i = 0; i < sourceCount(m); ++i) {
    const auto p = *sourceAt(m, i);
    labels.push_back(isChannelType(p.type) ? channelLabel(p) : sourceName(m, p));  // channels: as named
  }
  return labels;
}

float level(std::uint32_t meter) { return std::min(1.0f, static_cast<float>(meter) / 4095.0f); }

char mixLetter(int mix) { return static_cast<char>('a' + mix); }

std::string sendId(int mix, int channel) { return std::format("mix.{}.input.{}.level", mixLetter(mix), channel); }

// "mix.c.input.12.level" -> {2, 12}
std::optional<std::pair<int, int>> parseSend(const Model& m, std::string_view id) {
  constexpr std::string_view kHead = "mix.";
  constexpr std::string_view kMid = ".input.";
  constexpr std::string_view kTail = ".level";
  if (!id.starts_with(kHead) || !id.ends_with(kTail) || id.size() < kHead.size() + 1 + kMid.size() + 1 + kTail.size())
    return std::nullopt;
  const int mix = id[kHead.size()] - 'a';
  if (mix < 0 || mix >= mixCount(m) || id.substr(kHead.size() + 1, kMid.size()) != kMid) return std::nullopt;
  const auto first = kHead.size() + 1 + kMid.size();
  const auto num = id.substr(first, id.size() - first - kTail.size());
  int n = 0;
  if (std::from_chars(num.data(), num.data() + num.size(), n).ec != std::errc{}) return std::nullopt;
  if (n < 1 || n > channelCount(m)) return std::nullopt;
  return std::pair{mix, n};
}

// "output.3.volume" -> {3, "volume"}; "input.5.mixer" -> {5, "mixer"}
std::optional<std::pair<int, std::string_view>> parseNumbered(std::string_view id, std::string_view prefix) {
  if (!id.starts_with(prefix)) return std::nullopt;
  const auto rest = id.substr(prefix.size());
  const auto dot = rest.find('.');
  if (dot == std::string_view::npos) return std::nullopt;
  int n = 0;
  if (std::from_chars(rest.data(), rest.data() + dot, n).ec != std::errc{}) return std::nullopt;
  return std::pair{n, rest.substr(dot + 1)};
}

// The first mixer input `source` is routed to, or -1.
int mixerInputOf(const Model& m, std::span<const int> routing, int source) {
  for (int k = 0; k < mixInputCount(m); ++k) {
    const int d = destinationIndex(m, {PortType::Mix, k});
    if (d >= 0 && static_cast<std::size_t>(d) < routing.size() && routing[static_cast<std::size_t>(d)] == source)
      return k;
  }
  return -1;
}

constexpr std::string_view kStandalone = "device.standalone";
constexpr std::string_view kLocked = "device.clock.locked";
constexpr std::string_view kClockSource = "device.clockSource";  // as the Quantum's
constexpr std::string_view kMute = "device.mute";
constexpr std::string_view kDim = "device.dim";
constexpr std::string_view kKnob = "device.monitorKnob";

float volumeValue(int db) { return db <= kLineOutMinDb ? 0.0f : static_cast<float>(dbToVolume(db)); }

}  // namespace

std::string deviceIdFor(std::string_view serial) { return std::format("scarlett2-{}", serial); }

std::string routeParamId(const Model& m, int destination) {
  const auto p = destinationAt(m, destination);
  if (!p) return {};
  return std::format("route.{}.{}", destKey(p->type), p->index + 1);
}

std::optional<int> routeDestination(const Model& m, std::string_view paramId) {
  if (!paramId.starts_with("route.")) return std::nullopt;
  const auto rest = paramId.substr(6);
  const auto dot = rest.find('.');
  if (dot == std::string_view::npos) return std::nullopt;
  const auto type = destType(rest.substr(0, dot));
  if (!type) return std::nullopt;
  const auto num = rest.substr(dot + 1);
  int n = 0;
  if (std::from_chars(num.data(), num.data() + num.size(), n).ec != std::errc{} || n < 1) return std::nullopt;
  const int d = destinationIndex(m, {*type, n - 1});
  return d >= 0 ? std::optional(d) : std::nullopt;
}

std::optional<int> inputNumber(const Model& m, int source) {
  const auto p = sourceAt(m, source);
  if (!p || !isChannelType(p->type)) return std::nullopt;
  int n = 0;
  for (int i = 0; i <= source; ++i)
    if (auto q = sourceAt(m, i); q && isChannelType(q->type)) ++n;
  return n;
}

int channelSource(const Model& m, int channel) {
  for (int i = 0; i < sourceCount(m); ++i)
    if (inputNumber(m, i) == channel) return i;
  return -1;
}

int channelCount(const Model& m) {
  int n = 0;
  for (int i = 0; i < sourceCount(m); ++i)
    if (inputNumber(m, i)) ++n;
  return n;
}

int outputPairCount(const Model& m) { return lineOutCount(m) / 2; }

std::string outputPairName(const Model& m, int pair) {
  const auto left = static_cast<std::size_t>((pair - 1) * 2);
  if (left < m.lineOutNames.size()) {
    const std::string_view name = m.lineOutNames[left];
    if (name.ends_with(" L")) return std::string(name.substr(0, name.size() - 2));
  }
  return std::format("Line {}/{}", pair * 2 - 1, pair * 2);
}

std::vector<std::pair<std::string, ParamValue>> stateValues(const Model& m, const DeviceState& state) {
  std::vector<std::pair<std::string, ParamValue>> out;
  const auto sources = static_cast<std::size_t>(sourceCount(m));
  for (int d = 0; d < destinationCount(m); ++d) {
    const int src = static_cast<std::size_t>(d) < state.routing.size() ? state.routing[static_cast<std::size_t>(d)] : -1;
    if (src < 0) continue;  // not reported: leave it out rather than guess
    out.emplace_back(routeParamId(m, d), enumValue(static_cast<std::size_t>(src), sources));
  }
  out.emplace_back(std::string(kStandalone), state.standalone ? 1.0f : 0.0f);
  out.emplace_back(std::string(kLocked), state.locked ? 1.0f : 0.0f);
  if (state.clockSource >= 0 && static_cast<std::size_t>(state.clockSource) < state.clockSources.size())
    out.emplace_back(std::string(kClockSource),
                     enumValue(static_cast<std::size_t>(state.clockSource), state.clockSources.size()));

  // Outputs (when read): per pair, from its left line.
  const auto lines = static_cast<std::size_t>(lineOutCount(m));
  if (state.lineVolume.size() >= lines && state.lineMute.size() >= lines && state.lineKnob.size() >= lines) {
    for (int p = 1; p <= outputPairCount(m); ++p) {
      const auto l = static_cast<std::size_t>((p - 1) * 2);
      const bool knob = state.lineKnob[l];
      out.emplace_back(std::format("output.{}.volume", p), volumeValue(knob ? state.knobDb : state.lineVolume[l]));
      out.emplace_back(std::format("output.{}.mute", p), state.lineMute[l] ? 1.0f : 0.0f);
      out.emplace_back(std::format("output.{}.knob", p), knob ? 1.0f : 0.0f);
    }
    out.emplace_back(std::string(kMute), state.mute ? 1.0f : 0.0f);
    out.emplace_back(std::string(kDim), state.dim ? 1.0f : 0.0f);
    out.emplace_back(std::string(kKnob), volumeValue(state.knobDb));
  }

  // The mixer (when read): per channel, the gain of the mixer input it is routed to.
  if (state.mixes.size() == static_cast<std::size_t>(mixCount(m)) && !state.routing.empty()) {
    for (int n = 1; n <= channelCount(m); ++n) {
      const int k = mixerInputOf(m, state.routing, channelSource(m, n));
      out.emplace_back(std::format("input.{}.mixer", n), k >= 0 ? 1.0f : 0.0f);
      for (int mix = 0; mix < mixCount(m); ++mix) {
        const auto& gains = state.mixes[static_cast<std::size_t>(mix)];
        float v = 0.0f;
        if (k >= 0 && static_cast<std::size_t>(k) < gains.size() && gains[static_cast<std::size_t>(k)] > 0)
          v = static_cast<float>(dbToFader(mixValueToDb(gains[static_cast<std::size_t>(k)])));
        out.emplace_back(sendId(mix, n), v);
      }
    }
  }
  return out;
}

DeviceModel makeDeviceModel(const Model& m, std::string_view serial, std::uint32_t firmware, const DeviceState& state) {
  DeviceModel dm;
  dm.info = DeviceInfo{.id = deviceIdFor(serial), .name = std::string(m.name), .serial = std::string(serial),
                       .firmware = std::to_string(firmware), .backend = "scarlett2"};
  dm.caps = Capabilities{.preamps = false, .sends = true, .routing = true, .stereoLink = false, .meters = true,
                         .scenes = false};
  for (int i = 0; i < sourceCount(m); ++i) {
    const auto p = *sourceAt(m, i);
    const auto n = inputNumber(m, i);
    if (!n) continue;
    const auto kind = p.type == PortType::Analogue ? ChannelKind::Analog
                      : p.type == PortType::Pcm    ? ChannelKind::Playback
                                                   : ChannelKind::Digital;
    dm.inputs.push_back(Channel{.number = *n, .id = std::format("input.{}", *n), .hardwareLabel = channelLabel(p),
                                .userLabel = {}, .kind = kind, .stereoPartner = std::nullopt});
  }
  for (int mix = 0; mix < mixCount(m); ++mix) {
    const auto name = sourceName(m, {PortType::Mix, mix});  // "Mix A"
    dm.mixes.push_back(Mix{.id = std::string(1, mixLetter(mix)), .label = name, .hardwareLabel = name});
  }

  auto add = [&](Param p) {
    p.value = 0.0f;
    dm.params.insert_or_assign(p.info.id, std::move(p));
  };
  auto toggle = [&](std::string id, std::string nativeId, bool readOnly, std::string label, std::string group,
                    bool transient = false) {
    Param p;
    p.info = ParamInfo{.id = std::move(id), .nativeId = std::move(nativeId), .kind = ParamKind::Toggle, .min = 0,
                       .max = 1, .units = {}, .curve = Curve::Linear, .enumLabels = {}, .enumBlocked = {},
                       .readOnly = readOnly, .label = std::move(label), .group = std::move(group),
                       .transient = transient};
    add(std::move(p));
  };
  auto level = [&](std::string id, std::string nativeId, Curve curve, bool readOnly, std::string label,
                   std::string group) {
    Param p;
    p.info = ParamInfo{.id = std::move(id), .nativeId = std::move(nativeId), .kind = ParamKind::Continuous,
                       .min = curve == Curve::Fader ? kMixMinDb : static_cast<double>(kLineOutMinDb),
                       .max = curve == Curve::Fader ? kMixMaxDb : 0.0, .units = "dB", .curve = curve,
                       .enumLabels = {}, .enumBlocked = {}, .readOnly = readOnly, .label = std::move(label),
                       .group = std::move(group), .transient = false};
    add(std::move(p));
  };

  // Routing
  const auto labels = sourceLabels(m);
  for (int d = 0; d < destinationCount(m); ++d) {
    const auto dst = *destinationAt(m, d);
    std::vector<std::string> blocked(labels.size());
    bool any = false;
    for (int src = 0; src < sourceCount(m); ++src) {
      const auto s = sourceAt(m, src);
      if (dst.type == PortType::Mix && s && s->type == PortType::Mix) {
        blocked[static_cast<std::size_t>(src)] = "A mix can't feed the mixer: it would feed back into itself";
        any = true;
      }
    }
    if (!any) blocked.clear();
    Param p;
    p.info = ParamInfo{.id = routeParamId(m, d), .nativeId = std::format("mux/{:#05x}", portId(dst)),
                       .kind = ParamKind::Enum, .min = 0, .max = static_cast<double>(labels.size() - 1),
                       .units = {}, .curve = Curve::Linear, .enumLabels = labels, .enumBlocked = std::move(blocked),
                       .readOnly = false, .label = destinationName(m, dst), .group = groupName(dst.type),
                       .transient = false};
    add(std::move(p));
  }

  // Outputs and monitor section
  for (int pair = 1; pair <= outputPairCount(m); ++pair) {
    const auto name = outputPairName(m, pair);
    const auto line = static_cast<std::uint32_t>((pair - 1) * 2);
    level(std::format("output.{}.volume", pair), std::format("data/{:#x}", m.config.lineOutVolume + line * 2),
          Curve::Volume, false, name, "Outputs");
    toggle(std::format("output.{}.mute", pair), std::format("data/{:#x}", m.config.muteSwitch + line), false,
           name + ": mute", "Outputs");
    toggle(std::format("output.{}.knob", pair), std::format("data/{:#x}", m.config.swHwSwitch + line), false,
           name + ": follows the monitor knob", "Outputs");
  }
  toggle(std::string(kMute), std::format("data/{:#x}", m.config.dimMute), false, "Mute", "", true);
  toggle(std::string(kDim), std::format("data/{:#x}", m.config.dimMute + 1), false, "Dim", "", true);
  level(std::string(kKnob), std::format("data/{:#x}", m.config.masterVolume), Curve::Volume, true, "Monitor knob",
        "Device");

  // The mixer
  for (int n = 1; n <= channelCount(m); ++n) {
    toggle(std::format("input.{}.mixer", n), "mux/mixer", false, "In the mixer", "");
    for (int mix = 0; mix < mixCount(m); ++mix) level(sendId(mix, n), std::format("mix/{}", mix), Curve::Fader, false, {}, {});
  }

  toggle(std::string(kStandalone), std::format("data/{:#x}", m.config.standalone), false,
         "Standalone (keeps routing without a computer)", "Device");
  toggle(std::string(kLocked), "sync", true, "Clock locked", "Device");
  if (!state.clockSources.empty()) {
    Param p;
    p.info = ParamInfo{.id = std::string(kClockSource), .nativeId = "clock", .kind = ParamKind::Enum, .min = 0,
                       .max = static_cast<double>(state.clockSources.size() - 1), .units = {}, .curve = Curve::Linear,
                       .enumLabels = state.clockSources, .enumBlocked = {}, .readOnly = false, .label = "Clock source",
                       .group = "Device", .transient = false};
    add(std::move(p));
  }

  for (auto& [id, v] : stateValues(m, state))
    if (auto* p = dm.find(id)) p->value = v;
  return dm;
}

std::vector<MeterLevel> meterLevels(const Model& m, std::span<const int> routing, std::span<const std::uint32_t> meters) {
  const auto by = levelsBySource(m, routing, meters);
  std::vector<MeterLevel> out;
  for (int i = 0; i < sourceCount(m); ++i)
    if (auto n = inputNumber(m, i)) out.push_back({std::format("input.{}", *n), level(by[static_cast<std::size_t>(i)])});
  for (int d = 0; d < destinationCount(m) && static_cast<std::size_t>(d) < routing.size(); ++d) {
    const int src = routing[static_cast<std::size_t>(d)];
    const float v = src > 0 && static_cast<std::size_t>(src) < by.size() ? level(by[static_cast<std::size_t>(src)]) : 0.0f;
    out.push_back({routeParamId(m, d), v});
  }
  return out;
}

std::expected<Change, std::string> changeFor(const Model& m, std::string_view paramId, const ParamValue& value) {
  const auto* f = std::get_if<float>(&value);
  if (!f) return std::unexpected(std::format("{} takes a number", paramId));
  const bool on = *f >= 0.5f;
  if (auto d = routeDestination(m, paramId)) {
    const auto src = enumIndex(*f, static_cast<std::size_t>(sourceCount(m)));
    if (!src) return std::unexpected("no sources");
    const auto dp = destinationAt(m, *d);
    const auto sp = sourceAt(m, static_cast<int>(*src));
    if (dp && sp && dp->type == PortType::Mix && sp->type == PortType::Mix)
      return std::unexpected("A mix can't feed the mixer: it would feed back into itself");
    Change c;
    c.route = std::pair{*d, static_cast<int>(*src)};
    return c;
  }
  Change c;
  if (paramId == kStandalone) {
    c.standalone = on;
    return c;
  }
  if (paramId == kClockSource) {  // its choices are the device's: planChanges knows them
    c.clockSource = *f;
    return c;
  }
  if (paramId == kMute) {
    c.monitorMute = on;
    return c;
  }
  if (paramId == kDim) {
    c.monitorDim = on;
    return c;
  }
  if (auto s = parseSend(m, paramId)) {
    c.send = Change::Send{.mix = s->first, .channel = s->second, .db = *f <= 0.0f ? kMixMinDb : faderToDb(*f)};
    return c;
  }
  if (auto o = parseNumbered(paramId, "output."); o && o->first >= 1 && o->first <= outputPairCount(m)) {
    Change::Output out;
    out.pair = o->first;
    if (o->second == "volume") {
      out.what = Change::Output::What::Volume;
      const double db = *f <= 0.0f ? kLineOutMinDb : volumeToDb(*f);
      out.db = std::clamp(static_cast<int>(std::lround(db)), kLineOutMinDb, 0);
    } else if (o->second == "mute" || o->second == "knob") {
      out.what = o->second == "mute" ? Change::Output::What::Mute : Change::Output::What::Knob;
      out.on = on;
    } else {
      return std::unexpected(std::format("unknown parameter '{}'", paramId));
    }
    c.output = out;
    return c;
  }
  if (auto i = parseNumbered(paramId, "input."); i && i->second == "mixer" && i->first >= 1 && i->first <= channelCount(m)) {
    c.inMixer = Change::InMixer{.channel = i->first, .on = on};
    return c;
  }
  if (paramId == kLocked || paramId == kKnob) return std::unexpected(std::format("{} is read-only", paramId));
  return std::unexpected(std::format("unknown parameter '{}'", paramId));
}

Plan planChanges(const Model& m, const DeviceState& state, std::span<const Change> changes) {
  Plan plan;
  auto routing = state.routing;
  bool routed = false;
  std::map<int, std::vector<std::uint16_t>> mixes;  // changed mixes, all gains
  const auto& c = m.config;
  const auto lines = static_cast<std::size_t>(lineOutCount(m));
  const bool outputsRead = state.lineKnob.size() >= lines;

  auto mixerDest = [&](int k) { return static_cast<std::size_t>(destinationIndex(m, {PortType::Mix, k})); };
  // Routes `source` to a free mixer input (fed by nothing), unless it's in the mixer already.
  const bool mixesRead = state.mixes.size() == static_cast<std::size_t>(mixCount(m));
  auto addToMixer = [&](int source) -> std::expected<int, std::string> {
    if (const int k = mixerInputOf(m, routing, source); k >= 0) return k;
    for (int k = 0; k < mixInputCount(m); ++k)
      if (mixerDest(k) < routing.size() && routing[mixerDest(k)] == 0) {
        routing[mixerDest(k)] = source;
        routed = true;
        // A freed input keeps its gains in every mix: the new source starts silent in all of
        // them, not at the levels the old one had.
        if (mixesRead)
          for (int mix = 0; mix < mixCount(m); ++mix) {
            const auto& now = state.mixes[static_cast<std::size_t>(mix)];
            const auto i = static_cast<std::size_t>(k);
            if (i < now.size() && now[i] != 0) mixes.try_emplace(mix, now).first->second[i] = 0;
          }
        return k;
      }
    return std::unexpected(
        std::format("all {} mixer inputs are in use: free one first (Routing, Mixer inputs)", mixInputCount(m)));
  };
  auto config = [&](std::uint32_t offset, std::uint32_t size, std::uint32_t value, std::uint32_t act) {
    plan.configs.push_back({offset, size, value, act});
    plan.save = true;
  };
  auto s16 = [](int db) { return static_cast<std::uint32_t>(static_cast<std::uint16_t>(static_cast<std::int16_t>(db))); };
  auto knob = state.lineKnob;  // as this batch's own knob switches leave it

  for (const auto& ch : changes) {
    if (ch.route && static_cast<std::size_t>(ch.route->first) < routing.size()) {
      routing[static_cast<std::size_t>(ch.route->first)] = ch.route->second;
      routed = true;
    }
    if (ch.standalone) plan.standalone = ch.standalone;
    if (ch.clockSource) {
      if (const auto i = enumIndex(*ch.clockSource, state.clockSources.size()))
        plan.clockSource = static_cast<int>(*i);
      else
        plan.errors.push_back("This Scarlett's clock source can't be set here");
    }
    if (ch.monitorMute) config(c.dimMute, 1, *ch.monitorMute ? 1 : 0, activate::DimMute);
    if (ch.monitorDim) config(c.dimMute + 1, 1, *ch.monitorDim ? 1 : 0, activate::DimMute);
    if (ch.output) {
      const auto& o = *ch.output;
      const auto left = static_cast<std::uint32_t>((o.pair - 1) * 2);
      if (o.what == Change::Output::What::Volume && outputsRead && knob[left]) {
        plan.errors.push_back(std::format("{} follows the monitor knob: turn that off to set its volume here",
                                          outputPairName(m, o.pair)));
      } else {
        for (std::uint32_t line = left; line < left + 2; ++line) {
          switch (o.what) {
            case Change::Output::What::Volume:
              config(c.lineOutVolume + line * 2, 2, s16(o.db), activate::LineOuts);
              break;
            case Change::Output::What::Mute:
              config(c.muteSwitch + line, 1, o.on ? 1 : 0, activate::LineOuts);
              break;
            case Change::Output::What::Knob:
              // Like the Linux driver: the volume takes the knob's, the mute the monitor mute's.
              config(c.lineOutVolume + line * 2, 2, s16(state.knobDb), activate::LineOuts);
              config(c.muteSwitch + line, 1, state.mute ? 1 : 0, activate::LineOuts);
              config(c.swHwSwitch + line, 1, o.on ? 1 : 0, activate::SwHw);
              if (line < knob.size()) knob[line] = o.on;
              break;
          }
        }
      }
    }
    if (ch.inMixer) {
      const int source = channelSource(m, ch.inMixer->channel);
      if (ch.inMixer->on) {
        if (auto k = addToMixer(source); !k) plan.errors.push_back(k.error());
      } else {
        for (int k = 0; k < mixInputCount(m); ++k)
          if (mixerDest(k) < routing.size() && routing[mixerDest(k)] == source) {
            routing[mixerDest(k)] = 0;
            routed = true;
          }
      }
    }
    if (ch.send) {
      const auto& s = *ch.send;
      if (!mixesRead) {
        plan.errors.push_back("the mixer hasn't been read yet");
        continue;
      }
      auto k = addToMixer(channelSource(m, s.channel));
      if (!k) {
        plan.errors.push_back(k.error());
        continue;
      }
      auto it = mixes.try_emplace(s.mix, state.mixes[static_cast<std::size_t>(s.mix)]).first;
      if (static_cast<std::size_t>(*k) < it->second.size()) it->second[static_cast<std::size_t>(*k)] = mixDbToValue(s.db);
    }
  }
  if (routed) plan.routing = std::move(routing);
  for (auto& [mix, gains] : mixes) plan.mixes.emplace_back(mix, std::move(gains));
  return plan;
}

}  // namespace tormix::scarlett2
