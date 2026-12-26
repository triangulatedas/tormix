#include "tormix/quantum/usb_backend.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <thread>

#include <nlohmann/json.hpp>

#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/soft_model.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"

namespace tormix::quantum {

namespace {

using namespace std::chrono_literals;


namespace global = usb::global;
namespace input = usb::input;

// A choice's labels as a Param holds them.
std::vector<std::string> labels(std::span<const std::string_view> from) { return {from.begin(), from.end()}; }

Param makeParam(std::string id, ParamKind kind, float value) {
  Param p;
  p.info.id = std::move(id);
  p.info.kind = kind;
  p.info.readOnly = true;  // until the list it goes into says it takes writes (statusParams: usbWritable)
  p.value = value;
  return p;
}

Param level(std::string id, double min, double max, std::string units, Curve curve, float value) {
  Param p = makeParam(std::move(id), ParamKind::Continuous, value);
  p.info.min = min;
  p.info.max = max;
  p.info.units = std::move(units);
  p.info.curve = curve;
  return p;
}

std::optional<Param> choice(std::string id, std::vector<std::string> labels, std::int32_t index) {
  if (index < 0 || static_cast<std::size_t>(index) >= labels.size()) return std::nullopt;  // a value not known
  Param p = makeParam(std::move(id), ParamKind::Enum, enumValue(static_cast<std::size_t>(index), labels.size()));
  p.info.enumLabels = std::move(labels);
  return p;
}

float linear(double v, double min, double max) { return static_cast<float>(std::clamp((v - min) / (max - min), 0.0, 1.0)); }

Param text(std::string id, std::string value, std::string label = {}) {
  Param p;
  p.info.id = std::move(id);
  p.info.kind = ParamKind::Text;
  p.info.readOnly = true;
  p.info.label = std::move(label);
  if (!p.info.label.empty()) p.info.group = "Device";
  p.value = std::move(value);
  return p;
}

// The parameter a global setting is, for the globals that are one parameter ("" for the rest).
std::string_view globalParamId(std::uint32_t id) {
  switch (id) {
    case global::kMuteButton: return "device.muteButtonMode";
    case global::kMainOut: return "device.mainOutVolume";
    case global::kDimAmount: return "device.dimLevel";
    case global::kMainEncoder: return "device.mainOutVolumeLink";
    case global::kSpeakerMode: return "device.speakerSelectMode";
    case global::kPhones1: return "device.phones1_volume";
    case global::kPhones1Source: return "device.phones1_src";
    case global::kPhones2: return "device.phones2_volume";
    case global::kPhones2Source: return "device.phones2_src";
    case global::kSpdifSource: return "device.spdifSource";
    case global::kLedBrightness: return "device.ledBrightness";
    default: return "";
  }
}

// The parameters the status holds, with their values; ids as the UCNET backend's (PROTOCOL.md).
std::vector<Param> statusParams(const usb::Device& d, const usb::StatusLayout& l, const usb::Status& s) {
  const auto mixes = usb::mixNames(l, d.captureChannels, d.playbackChannels);
  std::vector<Param> out;
  auto add = [&](std::optional<Param> p) {
    if (p) out.push_back(std::move(*p));
  };
  for (const auto& g : s.globals) {
    switch (g.id) {
      case global::kDimMute:
        add(makeParam("device.mute", ParamKind::Toggle, (g.i & 2) ? 1.0f : 0.0f));
        add(makeParam("device.dim", ParamKind::Toggle, (g.i & 1) ? 1.0f : 0.0f));
        break;
      case global::kMuteButton: add(choice("device.muteButtonMode", labels(usb::kMuteButtonLabels), g.i)); break;
      case global::kMainOut: add(level("device.mainOutVolume", kFaderFloorDb, 0.0, "gain", Curve::Volume, static_cast<float>(dbToVolume(g.f)))); break;
      case global::kDimAmount: add(level("device.dimLevel", -30.0, 0.0, "gain", Curve::Linear, linear(g.f, -30.0, 0.0))); break;
      case global::kMainEncoder: {
        std::vector<std::string> choices;
        for (const auto& c : l.mainEncoder) choices.push_back(c.label);
        add(choice("device.mainOutVolumeLink", std::move(choices), usb::mainEncoderIndex(l, g.i)));
        break;
      }
      case global::kSpeakerMode: {
        const auto it = std::ranges::find(usb::kSpeakerModes, g.i);
        if (it != usb::kSpeakerModes.end())
          add(choice("device.speakerSelectMode", labels(usb::kSpeakerModeLabels),
                     static_cast<std::int32_t>(it - usb::kSpeakerModes.begin())));
        break;
      }
      case global::kSpeakers:
        add(makeParam("device.speakerA", ParamKind::Toggle, (g.i & 1) ? 1.0f : 0.0f));
        add(makeParam("device.speakerB", ParamKind::Toggle, (g.i & 2) ? 1.0f : 0.0f));
        break;
      case global::kPhones1: add(level("device.phones1_volume", kFaderFloorDb, 0.0, "gain", Curve::Volume, static_cast<float>(dbToVolume(g.f)))); break;
      case global::kPhones2: add(level("device.phones2_volume", kFaderFloorDb, 0.0, "gain", Curve::Volume, static_cast<float>(dbToVolume(g.f)))); break;
      case global::kPhones1Source: add(choice("device.phones1_src", mixes, usb::mixIndex(l, g.i))); break;
      case global::kPhones2Source: add(choice("device.phones2_src", mixes, usb::mixIndex(l, g.i))); break;
      case global::kSpdifSource: {
        auto sources = mixes;
        sources.emplace_back(usb::kSpdifOwnLabel);
        add(choice("device.spdifSource", std::move(sources),
                   g.i == usb::kSpdifOwnSource ? static_cast<std::int32_t>(mixes.size()) : usb::mixIndex(l, g.i)));
        break;
      }
      case global::kLedBrightness: add(level("device.ledBrightness", 0.0, 100.0, "%", Curve::Linear, linear(g.i, 0.0, 100.0))); break;
      default: break;
    }
  }
  // <id>.blocked: why the device ignores a setting now, or "" when it doesn't.
  for (const auto& rule : l.settingRules) {
    const auto setting = std::ranges::find(s.globals, rule.setting, &usb::GlobalValue::id);
    const auto when = std::ranges::find(s.globals, rule.when, &usb::GlobalValue::id);
    const auto id = globalParamId(rule.setting);
    if (setting == s.globals.end() || when == s.globals.end() || id.empty()) continue;
    out.push_back(text(std::format("{}.blocked", id), when->i != rule.whenOff ? rule.why : std::string{}));
  }
  for (std::size_t i = 0; i < s.inputs.size(); ++i) {
    const auto& in = s.inputs[i];
    const auto n = i + 1;
    add(level(std::format("input.{}.gain", n), 0.0, 75.0, "gain", Curve::Linear, linear(in.gain, 0.0, 75.0)));
    add(level(std::format("input.{}.trim", n), -12.0, 12.0, "gain", Curve::Linear, linear(in.trim, -12.0, 12.0)));
    add(makeParam(std::format("input.{}.phantom", n), ParamKind::Toggle, in.phantom ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.pad", n), ParamKind::Toggle, in.pad ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.hpf", n), ParamKind::Toggle, in.hpf ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.link", n), ParamKind::Toggle, in.link ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.autogain", n), ParamKind::Toggle, in.autoGain ? 1.0f : 0.0f));
    // Gain or trim, as the device says (the network Quantum's preampactive): off = the trim works.
    if (i < l.inputs.size() && l.inputs[i].kind == usb::StatusLayout::Source::Analog)
      add(makeParam(std::format("input.{}.x.preampactive", n), ParamKind::Toggle, in.trimInput ? 0.0f : 1.0f));
  }
  for (auto& p : out) {
    p.info.readOnly = p.info.kind == ParamKind::Text || !usbWritable(p.info.id);
    p.info.transient = usbTransient(p.info.id);
  }
  return out;
}

// The clock and rate, and the channels off at that rate.
std::vector<Param> audioParams(const usb::Device& d, const usb::StatusLayout& l, const usb::AudioState& a) {
  std::vector<Param> out;
  if (!a.clocks.empty() && a.clock >= 0 && static_cast<std::size_t>(a.clock) < a.clocks.size()) {
    auto p = choice("device.clockSource", a.clocks, a.clock);
    p->info.label = "Clock source";
    p->info.group = "Device";
    out.push_back(std::move(*p));
    const auto valid = static_cast<std::size_t>(a.clock) < a.clockValid.size() ? a.clockValid[static_cast<std::size_t>(a.clock)]
                                                                              : std::nullopt;
    if (valid) {
      Param locked = makeParam("device.clock.locked", ParamKind::Toggle, *valid ? 1.0f : 0.0f);
      locked.info.label = "Clock locked";
      locked.info.group = "Device";
      out.push_back(std::move(locked));
    }
  }
  out.push_back(text("device.sampleRate", rateText(a.rate), "Sample rate"));
  for (std::size_t i = 0; i < l.inputs.size(); ++i) {
    const auto& ch = l.inputs[i].channel;
    std::optional<std::string> why;  // nullopt: no limit touches this input
    for (const auto& limit : l.rateLimits) {
      const bool touched = std::ranges::any_of(limit.off, [&](const auto& c) { return c.capture == ch.capture && c.index == ch.index; });
      if (!touched) continue;
      if (!why) why = "";
      if (a.rate > limit.aboveHz && why->empty())
        why = std::format("{} is off above {}", usb::channelName(ch, d.captureChannels, d.playbackChannels),
                          rateText(limit.aboveHz));
    }
    if (why) out.push_back(text(std::format("input.{}.blocked", i + 1), *why));
  }
  // The mixes the rate turns off, as choices of the phones' and S/PDIF's sources.
  const auto mixes = usb::mixNames(l, d.captureChannels, d.playbackChannels);
  std::vector<std::string> mixBlocked(mixes.size());
  for (std::size_t k = 0; k < l.mixes.size() && k < mixes.size(); ++k)
    for (const auto& limit : l.rateLimits) {
      const auto& first = l.mixes[k];
      const bool off = std::ranges::any_of(limit.off, [&](const auto& c) { return c.capture == first.capture && c.index == first.index; });
      if (off && a.rate > limit.aboveHz && mixBlocked[k].empty())
        mixBlocked[k] = std::format("{} is off above {}", mixes[k], rateText(limit.aboveHz));
    }
  out.push_back(text("device.phones1_src.blockedChoices", blockedChoicesText(mixBlocked)));
  if (std::ranges::contains(l.globals, global::kPhones2Source, &usb::StatusLayout::Global::id))
    out.push_back(text("device.phones2_src.blockedChoices", blockedChoicesText(mixBlocked)));
  auto spdif = mixBlocked;
  spdif.emplace_back();  // "S/PDIF Out": its own input, never off
  out.push_back(text("device.spdifSource.blockedChoices", blockedChoicesText(spdif)));
  return out;
}

ChannelKind channelKind(usb::StatusLayout::Source s) {
  switch (s) {
    case usb::StatusLayout::Source::Analog: return ChannelKind::Analog;
    case usb::StatusLayout::Source::Digital: return ChannelKind::Digital;
    case usb::StatusLayout::Source::Computer: return ChannelKind::Playback;
  }
  return ChannelKind::Other;
}

std::string deviceIdFor(const usb::Device& d) { return "quantum-" + (d.serial.empty() ? std::string("0") : d.serial); }

}  // namespace

std::string rateText(unsigned hz) {
  if (hz == 0) return "not known yet (no audio has run)";
  if (hz % 1000 == 0) return std::format("{} kHz", hz / 1000);
  return std::format("{:.1f} kHz", hz / 1000.0);
}

namespace {

constexpr std::array kWritableGlobals = std::to_array<std::string_view>(
    {"device.mute", "device.dim", "device.muteButtonMode", "device.mainOutVolume", "device.dimLevel",
     "device.mainOutVolumeLink", "device.speakerSelectMode", "device.speakerA", "device.speakerB",
     "device.phones1_volume", "device.phones2_volume", "device.phones1_src", "device.phones2_src",
     "device.spdifSource", "device.ledBrightness", "device.mixerMode"});
// The moment's state, not settings: the knobs' volumes, mute and dim (auto gain running too).
constexpr std::array kTransientGlobals = std::to_array<std::string_view>(
    {"device.mute", "device.dim", "device.mainOutVolume", "device.phones1_volume", "device.phones2_volume"});
constexpr std::array kWritableInput =
    std::to_array<std::string_view>({"gain", "trim", "phantom", "pad", "hpf", "link", "autogain", "name"});

// "input.5.gain" -> {5, "gain"}.
std::optional<std::pair<int, std::string_view>> inputSetting(std::string_view id) {
  if (!id.starts_with("input.")) return std::nullopt;
  id.remove_prefix(6);
  const auto dot = id.find('.');
  int n = 0;
  if (dot == std::string_view::npos || std::from_chars(id.data(), id.data() + dot, n).ptr != id.data() + dot || n < 1)
    return std::nullopt;
  return std::pair{n, id.substr(dot + 1)};
}

bool on(float v) { return v >= 0.5f; }

// "main" -> 0, "aux3" -> 3.
std::optional<std::size_t> mixNumber(std::string_view id) {
  if (id == "main") return 0;
  if (!id.starts_with("aux")) return std::nullopt;
  std::size_t k = 0;
  const auto* end = id.data() + id.size();
  if (std::from_chars(id.data() + 3, end, k).ptr != end || k == 0) return std::nullopt;
  return k;
}
std::string mixId(std::size_t k) { return k == 0 ? std::string("main") : std::format("aux{}", k); }
std::string sendId(std::size_t k, std::size_t n) { return std::format("mix.{}.input.{}.level", mixId(k), n); }
std::string masterId(std::size_t k) { return std::format("mix.{}.level", mixId(k)); }
std::string mainId(std::size_t n, std::string_view what) { return std::format("mix.main.input.{}.{}", n, what); }

bool isLevel(std::string_view id) { return id.ends_with(".level"); }

// A pan's gain into one side, in dB: constant power, scaled so the centre is −3 dB exactly, as
// Universal Control sends it; nullopt where it is off.
std::optional<float> panDb(float pan, int side) {
  constexpr double kHalfPi = std::numbers::pi / 2;
  const double a = side == 0 ? std::cos(pan * kHalfPi) : std::sin(pan * kHalfPi);
  if (a < 1e-6) return std::nullopt;
  if (std::abs(pan - 0.5f) < 1e-6f) return -3.0f;
  static const double scale = -3.0 / (20.0 * std::log10(std::cos(kHalfPi / 2)));
  return static_cast<float>(20.0 * std::log10(a) * scale);
}

}  // namespace

bool usbMixParam(std::string_view id) {
  if (!id.starts_with("mix.")) return false;
  auto rest = id.substr(4);
  const auto dot = rest.find('.');
  if (dot == std::string_view::npos || !mixNumber(rest.substr(0, dot))) return false;
  const auto main = rest.starts_with("main.");
  rest.remove_prefix(dot + 1);
  if (rest == "level") return true;
  const auto in = inputSetting(rest);
  if (!in) return false;
  return in->second == "level" || (main && (in->second == "pan" || in->second == "mute" || in->second == "solo"));
}

float usbMixToModel(std::string_view id, float v) { return isLevel(id) ? static_cast<float>(dbToFader(v)) : v; }
float usbMixFromModel(std::string_view id, float v) {
  // To 0.0001 dB: the taper's round trip leaves 0 dB at 5e-7.
  if (isLevel(id)) return static_cast<float>(std::round(faderToDb(v) * 1e4) / 1e4);
  return id.ends_with(".pan") ? std::clamp(v, 0.0f, 1.0f) : (on(v) ? 1.0f : 0.0f);
}

UsbMix usbFullMix(const DeviceModel& m, const usb::StatusLayout& l, const UsbMix& copy) {
  UsbMix mix;
  const auto floor = static_cast<float>(kFaderFloorDb);
  for (std::size_t k = 0; k < m.mixes.size(); ++k) {
    mix[masterId(k)] = 0.0f;
    for (std::size_t n = 1; n <= m.inputs.size(); ++n) mix[sendId(k, n)] = floor;
  }
  for (const auto& s : l.defaultSends)
    if (s.mix < m.mixes.size() && s.input < m.inputs.size()) mix[sendId(s.mix, s.input + 1)] = 0.0f;
  for (const auto& ch : m.inputs) {
    const auto n = static_cast<std::size_t>(ch.number);
    mix[mainId(n, "pan")] = ch.stereoPartner ? (*ch.stereoPartner > ch.number ? 0.0f : 1.0f) : 0.5f;
    mix[mainId(n, "mute")] = 0.0f;
    mix[mainId(n, "solo")] = 0.0f;
  }
  for (const auto& [id, v] : copy)
    if (auto it = mix.find(id); it != mix.end() && std::isfinite(v))
      it->second = isLevel(id) ? std::clamp(v, static_cast<float>(kFaderFloorDb), static_cast<float>(kFaderTopDb)) : usbMixFromModel(id, v);
  return mix;
}

std::vector<usb::Gain> usbMixGains(const DeviceModel& m, const usb::StatusLayout& l, const UsbMix& mix) {
  auto get = [&](const std::string& id, float otherwise) {
    const auto it = mix.find(id);
    return it == mix.end() ? otherwise : it->second;
  };
  const auto inputs = std::min(m.inputs.size(), l.inputs.size());
  bool anySolo = false;
  for (std::size_t n = 1; n <= inputs; ++n) anySolo = anySolo || on(get(mainId(n, "solo"), 0));
  std::vector<usb::Gain> out;
  out.reserve(m.mixes.size() * inputs * 2);
  for (std::size_t k = 0; k < std::min(m.mixes.size(), l.mixNumbers.size()); ++k) {
    const float master = get(masterId(k), 0.0f);
    for (std::size_t n = 1; n <= inputs; ++n) {
      const bool off = on(get(mainId(n, "mute"), 0)) || (k == 0 && anySolo && !on(get(mainId(n, "solo"), 0)));
      const float level = get(sendId(k, n), static_cast<float>(kFaderFloorDb));
      const float pan = get(mainId(n, "pan"), 0.5f);
      for (std::uint8_t side = 0; side < 2; ++side) {
        const auto p = panDb(pan, side);
        const float db = off || !p ? usb::kGainOff : std::max(usb::kGainOff, level + *p + master);
        out.push_back({.source = l.inputs[n - 1].mixSource, .mix = l.mixNumbers[k], .side = side, .db = db});
      }
    }
  }
  return out;
}

bool usbTransient(std::string_view paramId) {
  if (std::ranges::find(kTransientGlobals, paramId) != kTransientGlobals.end()) return true;
  if (paramId.ends_with(".x.preampactive")) return true;  // the device's, not a setting
  const auto in = inputSetting(paramId);
  return in && in->second == "autogain";
}

bool usbWritable(std::string_view paramId) {
  if (std::ranges::find(kWritableGlobals, paramId) != kWritableGlobals.end()) return true;
  if (usbMixParam(paramId)) return true;
  const auto in = inputSetting(paramId);
  return in && std::ranges::find(kWritableInput, in->second) != kWritableInput.end();
}

namespace {

using Messages = std::expected<std::vector<usb::Message>, std::string>;

// A setting of the device as it is written: the value 0..1, its choice's index, and in its own units.
struct Setting {
  float v = 0;
  std::optional<std::size_t> index;
  double scaled = 0;
};

std::vector<usb::Message> one(usb::Message m) {
  std::vector<usb::Message> out;
  out.push_back(std::move(m));
  return out;
}
std::vector<usb::Message> globalInt(std::uint32_t id, std::int32_t x) {
  return one(usb::makeSetInt(0, usb::kSectionGlobal, 0, id, x));
}
std::vector<usb::Message> globalFloat(std::uint32_t id, double x) {
  return one(usb::makeSetFloat(0, usb::kSectionGlobal, 0, id, static_cast<float>(x)));
}

float current(const DeviceModel& m, std::string_view id) {
  const auto* p = m.find(id);
  const auto* x = p ? std::get_if<float>(&p->value) : nullptr;
  return x ? *x : 0.0f;
}

// Both speakers' bits in one value (1 A, 2 B), as the mode allows: "A - B" plays one of them,
// "A - A + B" always A and B with it or not.
Messages writeSpeaker(const DeviceModel& m, bool isA, float v) {
  const auto* mode = m.find("device.speakerSelectMode");
  const auto modeIndex = mode ? enumIndex(*mode) : std::nullopt;
  if (!modeIndex || *modeIndex == 0) return std::unexpected(std::string("Speaker switching is off"));
  if (*modeIndex == 1) return globalInt(global::kSpeakers, isA == on(v) ? 1 : 2);
  if (!isA) return globalInt(global::kSpeakers, on(v) ? 3 : 1);
  if (!on(v)) return std::unexpected(std::string("A is always on in A - A + B"));
  return globalInt(global::kSpeakers, 1 | (on(current(m, "device.speakerB")) ? 2 : 0));
}

// The device's own settings, by id.
using WriteSetting = Messages (*)(const DeviceModel& m, const usb::StatusLayout& l, const Setting& s);
template <std::uint32_t Id>
Messages writeVolume(const DeviceModel&, const usb::StatusLayout&, const Setting& s) {
  return globalFloat(Id, volumeToDb(s.v));
}
template <std::uint32_t Id>
Messages writeMixSource(const DeviceModel&, const usb::StatusLayout& l, const Setting& s) {
  if (!s.index || *s.index >= l.mixNumbers.size()) return std::unexpected(std::string("not a mix"));
  return globalInt(Id, l.mixNumbers[*s.index]);
}
const std::map<std::string_view, WriteSetting>& deviceSettings() {
  static const std::map<std::string_view, WriteSetting> table{
      {"device.mute", [](const DeviceModel& m, const usb::StatusLayout&, const Setting& s) -> Messages {
         return globalInt(global::kDimMute, (on(s.v) ? 2 : 0) | (on(current(m, "device.dim")) ? 1 : 0));
       }},
      {"device.dim", [](const DeviceModel& m, const usb::StatusLayout&, const Setting& s) -> Messages {
         return globalInt(global::kDimMute, (on(current(m, "device.mute")) ? 2 : 0) | (on(s.v) ? 1 : 0));
       }},
      {"device.muteButtonMode", [](const DeviceModel&, const usb::StatusLayout&, const Setting& s) -> Messages {
         return globalInt(global::kMuteButton, static_cast<std::int32_t>(s.index.value_or(0)));
       }},
      {"device.mainOutVolume", writeVolume<global::kMainOut>},
      {"device.phones1_volume", writeVolume<global::kPhones1>},
      {"device.phones2_volume", writeVolume<global::kPhones2>},
      {"device.dimLevel", [](const DeviceModel&, const usb::StatusLayout&, const Setting& s) -> Messages {
         return globalFloat(global::kDimAmount, s.scaled);
       }},
      {"device.mainOutVolumeLink", [](const DeviceModel&, const usb::StatusLayout& l, const Setting& s) -> Messages {
         return globalInt(global::kMainEncoder, l.mainEncoder[std::min(s.index.value_or(0), l.mainEncoder.size() - 1)].value);
       }},
      {"device.speakerSelectMode", [](const DeviceModel&, const usb::StatusLayout&, const Setting& s) -> Messages {
         // As Universal Control: the mode, then the speakers it starts with (A; none when off).
         const auto& modes = usb::kSpeakerModes;
         auto out = globalInt(global::kSpeakerMode, modes[std::min<std::size_t>(s.index.value_or(0), modes.size() - 1)]);
         out.push_back(usb::makeSetInt(0, usb::kSectionGlobal, 0, global::kSpeakers, s.index.value_or(0) == 0 ? 0 : 1));
         return out;
       }},
      {"device.speakerA", [](const DeviceModel& m, const usb::StatusLayout&, const Setting& s) { return writeSpeaker(m, true, s.v); }},
      {"device.speakerB", [](const DeviceModel& m, const usb::StatusLayout&, const Setting& s) { return writeSpeaker(m, false, s.v); }},
      {"device.phones1_src", writeMixSource<global::kPhones1Source>},
      {"device.phones2_src", writeMixSource<global::kPhones2Source>},
      {"device.spdifSource", [](const DeviceModel& m, const usb::StatusLayout& l, const Setting& s) -> Messages {
         // The last choice is the S/PDIF output's own channels; the others are mixes by number.
         if (s.index && *s.index == l.mixNumbers.size()) return globalInt(global::kSpdifSource, usb::kSpdifOwnSource);
         return writeMixSource<global::kSpdifSource>(m, l, s);
       }},
      {"device.mixerMode", [](const DeviceModel&, const usb::StatusLayout& l, const Setting& s) -> Messages {
         if (!s.index || *s.index >= l.mixerModes.size()) return std::unexpected(std::string("not a mixer mode"));
         return globalInt(global::kMixerMode, l.mixerModes[*s.index].value);
       }},
      {"device.ledBrightness", [](const DeviceModel&, const usb::StatusLayout&, const Setting& s) -> Messages {
         return globalInt(global::kLedBrightness, static_cast<std::int32_t>(std::lround(s.scaled)));
       }},
  };
  return table;
}

// An input's setting ("gain", "pad", ...); no messages: one that isn't written.
Messages writeInput(std::uint32_t ch, std::string_view what, const Setting& s) {
  const auto setInt = [](std::uint32_t c, std::uint32_t id, std::int32_t x) {
    return usb::makeSetInt(0, usb::kSectionInput, c, id, x);
  };
  const auto setFloat = [&](std::uint32_t id) {
    return usb::makeSetFloat(0, usb::kSectionInput, ch, id, static_cast<float>(s.scaled));
  };
  if (what == "gain") return one(setFloat(input::kGain));
  if (what == "trim") return one(setFloat(input::kTrim));
  if (what == "hpf") return one(setInt(ch, input::kHpf, on(s.v)));
  if (what == "pad") return one(setInt(ch, input::kPad, on(s.v)));
  if (what == "phantom") return one(setInt(ch, input::kPhantom, on(s.v)));
  if (what == "autogain") {
    if (!on(s.v)) return std::unexpected(std::string("Auto gain ends by itself"));
    return one(setInt(ch, input::kAutoGain, 1));
  }
  if (what == "link") {  // sent for both channels of the pair, as Universal Control does
    const auto first = ch - ch % 2;
    auto out = one(setInt(first, input::kLink, on(s.v)));
    out.push_back(setInt(first + 1, input::kLink, on(s.v)));
    return out;
  }
  return std::vector<usb::Message>{};
}

}  // namespace

std::expected<std::vector<usb::Message>, std::string> usbWrite(const DeviceModel& m, const usb::StatusLayout& l,
                                                              std::string_view paramId, const ParamValue& value) {
  const auto* p = m.find(paramId);
  if (!p) return std::unexpected(std::format("unknown parameter '{}'", paramId));
  if (p->info.readOnly || !usbWritable(paramId))
    return std::unexpected(std::format("'{}' is read-only: Tormix doesn't write it to the Quantum", paramId));
  if (const auto* b = m.find(std::format("{}.blocked", paramId)))
    if (const auto* why = std::get_if<std::string>(&b->value); why && !why->empty()) return std::unexpected(*why);
  if (const auto* f = std::get_if<float>(&value); f && p->info.kind == ParamKind::Enum)
    if (const auto i = enumIndex(*f, p->info.enumLabels.size()); i && *i < p->info.enumBlocked.size() && !p->info.enumBlocked[*i].empty())
      return std::unexpected(p->info.enumBlocked[*i]);
  const auto in = inputSetting(paramId);
  if (in && in->second == "name") {
    // "" is the name Universal Control gives the input.
    const auto* name = std::get_if<std::string>(&value);
    const auto i = static_cast<std::size_t>(in->first - 1);
    if (!name) return std::unexpected(std::format("'{}' takes text", paramId));
    if (i >= l.inputs.size()) return std::unexpected(std::format("unknown parameter '{}'", paramId));
    return one(usb::makeSetName(0, usb::kSectionInput, static_cast<std::uint32_t>(i), 0,
                                name->empty() ? l.inputs[i].defaultName : *name));
  }
  const auto* f = std::get_if<float>(&value);
  if (!f || !std::isfinite(*f)) return std::unexpected(std::format("'{}' takes a number from 0 to 1", paramId));
  const float v = std::clamp(*f, 0.0f, 1.0f);
  const Setting s{v, p->info.kind == ParamKind::Enum ? enumIndex(v, p->info.enumLabels.size()) : std::nullopt,
                  p->info.min + v * (p->info.max - p->info.min)};
  Messages out;
  if (const auto it = deviceSettings().find(paramId); it != deviceSettings().end()) out = it->second(m, l, s);
  else if (in) out = writeInput(static_cast<std::uint32_t>(in->first - 1), in->second, s);
  if (out && out->empty())
    return std::unexpected(std::format("'{}' is read-only: Tormix doesn't write it to the Quantum", paramId));
  return out;
}

DeviceModel usbDeviceModel(const usb::Device& d, const usb::StatusLayout& l, const usb::Status& s,
                           const std::optional<usb::AudioState>& audio, const std::vector<std::string>& names,
                           const UsbMix& copy) {
  DeviceModel m;
  m.info = DeviceInfo{.id = deviceIdFor(d), .name = d.product.empty() ? "Quantum" : d.product, .serial = d.serial,
                      .firmware = s.firmware, .backend = "quantum", .audioCard = d.audioId,
                      .audioInputs = d.captureChannels, .audioOutputs = d.playbackChannels};
  m.caps = Capabilities{.preamps = true, .sends = true, .routing = false, .stereoLink = true, .meters = true,
                        .scenes = false};
  for (std::size_t i = 0; i < l.inputs.size(); ++i) {
    const auto& in = l.inputs[i];
    auto name = usb::channelName(in.channel, d.captureChannels, d.playbackChannels);
    if (in.kind == usb::StatusLayout::Source::Computer && !name.empty()) name = "USB " + name;  // what the computer plays there
    const int n = static_cast<int>(i) + 1;
    m.inputs.push_back(Channel{.number = n, .id = std::format("input.{}", n),
                               .hardwareLabel = name.empty() ? std::format("In {}", n) : name, .kind = channelKind(in.kind)});
  }
  const auto mixes = usb::mixNames(l, d.captureChannels, d.playbackChannels);
  for (std::size_t k = 0; k < mixes.size(); ++k)
    m.mixes.push_back(Mix{.id = mixId(k), .label = mixes[k],
                          .hardwareLabel = mixes[k]});
  for (auto& p : statusParams(d, l, s)) m.params.insert_or_assign(p.info.id, std::move(p));
  if (audio)
    for (auto& p : audioParams(d, l, *audio)) m.params.insert_or_assign(p.info.id, std::move(p));
  // The inputs' names: the device can't tell them, so they are Tormix's copy ("" = the name
  // Universal Control gives it, which the model shows as no name of the user's).
  for (std::size_t i = 0; i < l.inputs.size(); ++i) {
    Param p = text(std::format("input.{}.name", i + 1), i < names.size() ? names[i] : std::string{});
    p.info.readOnly = false;
    m.params.insert_or_assign(p.info.id, std::move(p));
    m.refreshLabel(std::format("input.{}.name", i + 1));
  }
  if (const auto fits = usb::mixerModesFromMeters(l, s); !fits.empty()) {
    std::vector<std::string> labels;
    for (const auto& x : l.mixerModes) labels.push_back(x.label);
    auto p = choice("device.mixerMode", std::move(labels), static_cast<std::int32_t>(fits.front()));
    p->info.readOnly = false;
    m.params.insert_or_assign(p->info.id, std::move(*p));
    for (auto& [id, why] : usbMixBlocked(l, fits.front())) m.params.insert_or_assign(id, text(id, std::move(why)));
  }
  // Inputs that are always a pair (S/PDIF, the computer's): linked, and it can't be changed.
  for (std::size_t i = 0; i < l.inputs.size(); ++i)
    if (l.inputs[i].fixedPair) {
      auto id = std::format("input.{}.link", i + 1);
      m.params.insert_or_assign(id, makeParam(id, ParamKind::Toggle, 1.0f));
    }
  m.refreshStereoPairs();
  for (const auto& [id, p] : m.params) m.refreshBlockedChoices(id);
  // The mix: Tormix's copy, or Universal Control's default where it has none.
  for (const auto& [id, v] : usbFullMix(m, l, copy)) {
    Param p = isLevel(id) ? level(id, kFaderFloorDb, kFaderTopDb, "gain", Curve::Fader, usbMixToModel(id, v))
                          : makeParam(id, id.ends_with(".pan") ? ParamKind::Continuous : ParamKind::Toggle, v);
    p.info.readOnly = false;
    m.params.insert_or_assign(id, std::move(p));
  }
  return m;
}

std::vector<std::pair<std::string, std::string>> usbMixBlocked(const usb::StatusLayout& l, std::optional<std::size_t> mode) {
  std::vector<std::pair<std::string, std::string>> out;
  const auto* now = mode && *mode < l.mixerModes.size() ? &l.mixerModes[*mode] : nullptr;
  for (std::size_t k = 0; k < l.mixes.size(); ++k) {
    std::string why;
    if (now && !now->bypass && std::ranges::contains(now->silentMixes, static_cast<std::uint8_t>(k))) {
      // A mode that feeds it, to say where to look.
      const auto feeds = std::ranges::find_if(l.mixerModes, [&](const usb::StatusLayout::MixerMode& x) {
        return !x.bypass && !std::ranges::contains(x.silentMixes, static_cast<std::uint8_t>(k));
      });
      why = feeds == l.mixerModes.end()
                ? std::format("The mixer doesn't feed it in {}", now->label)
                : std::format("The mixer doesn't feed it in {}: Mixer mode {} does (its sends are kept)", now->label,
                              feeds->label);
    }
    out.emplace_back(std::format("mix.{}.blocked", mixId(k)), std::move(why));
  }
  return out;
}

std::vector<std::pair<std::string, ParamValue>> usbValues(const usb::Device& d, const usb::StatusLayout& l,
                                                          const usb::Status& s, const std::optional<usb::AudioState>& audio) {
  std::vector<std::pair<std::string, ParamValue>> out;
  for (auto& p : statusParams(d, l, s)) out.emplace_back(std::move(p.info.id), std::move(p.value));
  if (audio)
    for (auto& p : audioParams(d, l, *audio)) out.emplace_back(std::move(p.info.id), std::move(p.value));
  return out;
}

std::vector<MeterLevel> usbMeters(const usb::StatusLayout& l, const usb::Status& s) {
  std::vector<MeterLevel> out;
  out.reserve(s.inputMeters.size() + s.outputMeters.size());
  for (std::size_t i = 0; i < s.inputMeters.size(); ++i)
    out.push_back({std::format("input.{}", i + 1), std::clamp(s.inputMeters[i], 0.0f, 1.0f)});
  for (std::size_t i = 0; i < s.outputMeters.size(); ++i) {
    const auto pair = i / 2;
    std::string base;
    if (pair < l.outputMeterPairs.size()) {
      const auto& p = l.outputMeterPairs[pair];
      if (p.spdif) base = "output.spdif";
      else if (p.mix < l.mixes.size()) base = "mix." + mixId(p.mix);
    }
    out.push_back({base.empty() ? std::format("x.meter.{}", s.inputMeters.size() + i) : base + (i % 2 ? ".r" : ".l"),
                   std::clamp(s.outputMeters[i], 0.0f, 1.0f)});
  }
  return out;
}

namespace {

class QuantumUsbBackend final : public IMixerBackend {
 public:
  QuantumUsbBackend(BackendOptions options, UsbOpener open, UsbTimings timings)
      : options_(std::move(options)), open_(open ? std::move(open) : UsbOpener(usb::openUsb)), timings_(timings) {}
  ~QuantumUsbBackend() override { stop(); }
  QuantumUsbBackend(const QuantumUsbBackend&) = delete;
  QuantumUsbBackend& operator=(const QuantumUsbBackend&) = delete;

  [[nodiscard]] std::string_view name() const override { return "quantum"; }

  std::expected<void, Error> start() override {
    std::lock_guard lock(m_);
    if (thread_.joinable()) return {};
    thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
    return {};
  }

  void stop() override {
    std::jthread t;
    {
      std::lock_guard lock(m_);
      t = std::move(thread_);
    }
    if (!t.joinable()) return;
    t.request_stop();  // wakes sleepFor
    t.join();
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    std::lock_guard lock(m_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "the Quantum isn't connected"});
    if (!deviceId.empty() && deviceId != deviceId_)
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
    auto* p = model_.find(paramId);
    if (!p) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    if (usbMixParam(paramId)) {
      const auto* f = std::get_if<float>(&value);
      if (!f || !std::isfinite(*f))
        return std::unexpected(Error{Error::Code::InvalidArgument, std::format("'{}' takes a number from 0 to 1", paramId)});
      // A linked pair's other channel follows (but for pan), as in Universal Control.
      auto changes = pairedChanges(model_, paramId, std::clamp(*f, 0.0f, 1.0f)).writes;
      changes.insert(changes.begin(), {std::string(paramId), std::clamp(*f, 0.0f, 1.0f)});
      for (auto& [id, v] : changes) setMix(id, std::get<float>(v));
      return {};
    }
    auto messages = layout_ ? usbWrite(model_, *layout_, paramId, value)
                            : std::unexpected(std::string("the Quantum isn't connected"));
    if (!messages) return std::unexpected(Error{Error::Code::InvalidArgument, std::move(messages.error())});
    // In order; a newer value replaces one not sent yet. The model takes the value now, so a
    // change that depends on it (dim after mute: one value with both bits) builds on it.
    auto it = std::ranges::find(pending_, paramId, &Pending::first);
    if (it != pending_.end()) it->second = std::move(*messages);
    else pending_.emplace_back(std::string(paramId), std::move(*messages));
    p->value = std::move(value);
    // Linking pans the pair apart, unlinking centres it (pairedChanges), as Universal Control.
    if (isLinkParam(paramId)) model_.refreshStereoPairs();
    if (const auto in = inputSetting(paramId); in && in->second == "link")
      for (auto& [id, v] : pairedChanges(model_, paramId, p->value).writes)
        if (id.ends_with(".pan") && model_.find(id)) setMix(id, std::get<float>(v));
    // Turning the mixer on sends the whole matrix after it, as Universal Control does.
    if (paramId == "device.mixerMode") mixWhole_ = true;
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  void log(LogEvent::Level level, std::string msg) { events_.push(LogEvent{level, std::move(msg)}); }

  bool sleepFor(std::stop_token stop, std::chrono::milliseconds d) {
    std::unique_lock lock(m_);
    cv_.wait_for(lock, stop, d, [] { return false; });
    return !stop.stop_requested();
  }

  // One connection to the device: what the I/O thread keeps between rounds (run()'s alone).
  struct Session {
    usb::Device dev;
    std::unique_ptr<usb::Client> client;  // on dev.link
    const usb::StatusLayout* layout = nullptr;
    std::string id;
    std::map<std::string, ParamValue, std::less<>> values;  // last values sent out
    std::optional<usb::AudioState> audio;  // the clock and rate, when the audio side could be read
    unsigned lastRate = 0;                 // the device keeps its rate while no audio runs
    std::chrono::steady_clock::time_point lastAudioRead{};
    // Another mixer mode the meters show, and since when (it must hold timings_.mixerModeHold).
    std::optional<std::size_t> otherMode;
    std::chrono::steady_clock::time_point otherModeSince{};
    // The gains Tormix last wrote, while it knows the device holds them: nullopt before the
    // first write, while the mixer is bypassed, after a write failed or another program turned
    // the mixer on. Then the next write is the whole matrix.
    std::optional<std::vector<usb::Gain>> sent;
    // When the mix changed and its copy is due to be saved (timings_.mixSave after the last change).
    std::optional<std::chrono::steady_clock::time_point> mixSaveAt;
  };
  // The parameters a round of writes touched, to be confirmed by the status read after them.
  struct Written {
    std::set<std::string, std::less<>> confirm, failed;
  };

  void run(std::stop_token stop);
  [[nodiscard]] std::expected<Session, std::string> connect();
  void disconnect(std::optional<Session>& s, std::string reason);
  void readAudio(Session& s);
  [[nodiscard]] Written sendPending(Session& s);
  void sendMix(Session& s);
  void mergeStatus(Session& s, const usb::Status& status, const Written& written);
  void followMixerMode(Session& s, const usb::Status& status);
  void refreshBlockedMixes(Session& s);
  void saveMixIfDue(Session& s, bool now);

  // A problem, logged once (not every retry) until another comes or the device connects.
  void problem(std::string text) {
    if (text != lastProblem_) log(LogEvent::Level::Warn, text);
    lastProblem_ = std::move(text);
  }

  // A value of the mix (normalised, as the model holds it), sent with the next round. m_ held.
  void setMix(const std::string& id, float v) {
    auto* p = model_.find(id);
    if (!p) return;
    p->value = v;
    mix_[id] = usbMixFromModel(id, v);
    if (std::ranges::find(mixConfirm_, id) == mixConfirm_.end()) mixConfirm_.push_back(id);
  }

  // Whether the status holds a parameter's value (the mixer mode only shows in the meters; the
  // names are Tormix's copy).
  static bool statusHolds(std::string_view pid) { return pid != "device.mixerMode" && !pid.ends_with(".name"); }

  // Tormix's copy of what the device can't tell (the inputs' names, the mix), as the computer
  // that drives it keeps it (Universal Control does the same): <stateDir>/<device id>.json.
  // Empty without a stateDir: then nothing is kept.
  [[nodiscard]] std::filesystem::path stateFile(const std::string& deviceId) const {
    return options_.stateDir.empty() ? std::filesystem::path{} : options_.stateDir / (deviceId + ".json");
  }
  struct Copy {
    std::optional<std::vector<std::string>> names;  // by input, "" = Universal Control's; nullopt: no copy
    std::optional<UsbMix> mix;
    std::optional<std::int64_t> mixerMode;  // the mode last chosen in Tormix, as the device numbers it
  };
  [[nodiscard]] nlohmann::ordered_json loadJson(const std::string& deviceId) {
    std::string unreadable;
    auto root = platform::readJsonObject<nlohmann::ordered_json>(stateFile(deviceId), unreadable);
    if (!unreadable.empty()) log(LogEvent::Level::Warn, "Quantum: " + unreadable);
    return root;
  }
  [[nodiscard]] Copy loadCopy(const std::string& deviceId, std::size_t inputs) {
    const auto root = loadJson(deviceId);
    Copy copy;
    if (const auto it = root.find("inputNames"); it != root.end() && it->is_object()) {
      copy.names.emplace(inputs);
      for (const auto& [key, v] : it->items()) {
        std::size_t n = 0;
        if (std::from_chars(key.data(), key.data() + key.size(), n).ec == std::errc{} && n >= 1 && n <= inputs && v.is_string())
          (*copy.names)[n - 1] = v.get<std::string>();
      }
    }
    if (const auto it = root.find("mix"); it != root.end() && it->is_object()) {
      copy.mix.emplace();
      for (const auto& [key, v] : it->items())
        if (v.is_number() || v.is_boolean()) (*copy.mix)[key] = v.is_boolean() ? (v.get<bool>() ? 1.0f : 0.0f) : v.get<float>();
    }
    if (const auto it = root.find("mixerMode"); it != root.end() && it->is_number_integer()) copy.mixerMode = it->get<std::int64_t>();
    return copy;
  }
  void saveCopy(const std::string& deviceId, std::string_view key, nlohmann::ordered_json value) {
    const auto file = stateFile(deviceId);
    if (file.empty()) return;
    auto root = loadJson(deviceId);
    root[key] = std::move(value);
    if (auto r = platform::writeFileAtomic(file, platform::jsonText(root) + "\n"); !r)
      log(LogEvent::Level::Warn, std::format("Quantum: keeping the {} in {}: {}", key, file.string(), r.error()));
  }
  void saveNames(const std::string& deviceId, const DeviceModel& m, std::size_t count) {
    nlohmann::ordered_json names = nlohmann::ordered_json::object();
    for (std::size_t i = 1; i <= count; ++i)
      if (const auto* p = m.find(std::format("input.{}.name", i)))
        if (const auto* s = std::get_if<std::string>(&p->value); s && !s->empty()) names[std::to_string(i)] = *s;
    saveCopy(deviceId, "inputNames", std::move(names));
  }
  void saveMix(const std::string& deviceId, const UsbMix& mix) {
    nlohmann::ordered_json out = nlohmann::ordered_json::object();
    for (const auto& [id, v] : mix) {
      if (id.ends_with(".mute") || id.ends_with(".solo")) out[id] = on(v);
      else out[id] = v;
    }
    saveCopy(deviceId, "mix", std::move(out));
  }
  // Only a mode chosen in Tormix is kept, not one the meters show: the device can come up
  // bypassed, and that must not replace the choice. m_ held.
  void saveMixerMode(const Session& s) {
    const auto* p = model_.find("device.mixerMode");
    if (const auto i = p ? enumIndex(*p) : std::nullopt; i && *i < s.layout->mixerModes.size())
      saveCopy(s.id, "mixerMode", s.layout->mixerModes[*i].value);
  }
  [[nodiscard]] static bool bypassed(const DeviceModel& m, const usb::StatusLayout& l) {
    const auto* p = m.find("device.mixerMode");
    const auto i = p ? enumIndex(*p) : std::nullopt;
    return i && *i < l.mixerModes.size() && l.mixerModes[*i].bypass;
  }
  // Turns the mixer back on in the mode Tormix last set, when the device came up bypassed (as it
  // can after a boot). True if it did; the whole matrix must follow.
  bool restoreMixerMode(usb::Client& client, DeviceModel& model, const usb::StatusLayout& l, std::int64_t mode) {
    const auto it = std::ranges::find_if(l.mixerModes, [&](const auto& x) { return x.value == mode; });
    auto* p = model.find("device.mixerMode");
    if (!p || it == l.mixerModes.end() || it->bypass || !bypassed(model, l)) return false;
    const auto value = enumValue(static_cast<std::size_t>(it - l.mixerModes.begin()), l.mixerModes.size());
    auto messages = usbWrite(model, l, "device.mixerMode", value);
    if (!messages) return false;
    for (auto& message : *messages)
      if (auto r = client.write(std::move(message)); !r) {
        log(LogEvent::Level::Warn, std::format("Quantum: turning the mixer back on: {}", r.error()));
        return false;
      }
    p->value = value;
    log(LogEvent::Level::Info, std::format("Quantum: the mixer was off; turned back on ({})", it->label));
    return true;
  }
  // Sends gains, each message a write of its own; false if one wasn't taken.
  bool sendGains(usb::Client& client, std::span<const usb::Gain> gains) {
    bool ok = true;
    for (auto& message : usb::makeSetGains(0, gains)) {
      if (auto r = client.write(std::move(message)); !r) {
        log(LogEvent::Level::Warn, std::format("Quantum: the mix: {}", r.error()));
        ok = false;
      }
    }
    return ok;
  }

  BackendOptions options_;
  UsbOpener open_;
  UsbTimings timings_;
  EventQueue<BackendEvent> events_;
  std::mutex m_;
  std::condition_variable_any cv_;
  std::jthread thread_;
  std::string lastProblem_;  // the I/O thread's: problem()
  // Shared with set(): the connected device's id, its model with the values last read, and the
  // changes to send, in the order asked for.
  using Pending = std::pair<std::string, std::vector<usb::Message>>;
  std::string deviceId_;
  DeviceModel model_;
  const usb::StatusLayout* layout_ = nullptr;
  std::vector<Pending> pending_;
  // The mix as Tormix keeps it (usbFullMix), the values of it set since the last round, and
  // whether the whole matrix goes next (the mixer mode was set).
  UsbMix mix_;
  std::vector<std::string> mixConfirm_;
  bool mixWhole_ = false;
};

void QuantumUsbBackend::run(std::stop_token stop) {
  std::optional<Session> s;
  while (!stop.stop_requested()) {
    if (!s) {
      auto opened = connect();
      if (!opened) {
        problem(std::move(opened.error()));
        if (!sleepFor(stop, timings_.retry)) break;
        continue;
      }
      s = std::move(*opened);
      if (!sleepFor(stop, timings_.poll)) break;
      continue;
    }
    const auto written = sendPending(*s);
    sendMix(*s);
    auto status = s->client->readStatus(*s->layout);
    if (!status) {
      // Unplugged, or someone else took it: start over.
      log(LogEvent::Level::Warn, "Quantum lost: " + status.error());
      disconnect(s, status.error());
      if (!sleepFor(stop, timings_.retry)) break;
      continue;
    }
    if (std::chrono::steady_clock::now() - s->lastAudioRead >= timings_.audio) {
      const bool cardMissing = !s->dev.audio;
      readAudio(*s);
      if (cardMissing && s->audio) {  // the model has no clock and rate: made anew, with them
        disconnect(s, "its sound card is there now");
        continue;
      }
    }
    mergeStatus(*s, *status, written);
    followMixerMode(*s, *status);
    refreshBlockedMixes(*s);
    saveMixIfDue(*s, false);
    events_.push(MetersEvent{s->id, usbMeters(*s->layout, *status)});
    if (!sleepFor(stop, timings_.poll)) break;
  }
  if (s) disconnect(s, "stopped");
}

// Opens the device, reads it, writes Tormix's copy of what it can't tell, and publishes the
// model; why not, when it can't.
std::expected<QuantumUsbBackend::Session, std::string> QuantumUsbBackend::connect() {
  auto opened = open_();
  if (!opened) return std::unexpected(std::move(opened.error()));
  Session s;
  s.layout = usb::findLayout(opened->productId);
  if (!s.layout)
    return std::unexpected(std::format("{} (USB {:04x}:{:04x}): Tormix doesn't know this model's status yet",
                                       opened->product, opened->vendorId, opened->productId));
  s.dev = std::move(*opened);
  s.client = std::make_unique<usb::Client>(*s.dev.link);  // writes stay off
  const auto& layout = *s.layout;
  auto ok = s.client->open();
  std::expected<usb::Status, std::string> status = std::unexpected(std::string());
  if (ok) status = s.client->readStatus(layout);
  if (!ok || !status) return std::unexpected(std::format("{}: {}", s.dev.product, ok ? status.error() : ok.error()));
  readAudio(s);
  // Tormix's copy of the names and the mix, written at connect as Universal Control writes its
  // own: the computer that drives the device holds what the device can't tell.
  const auto copy = loadCopy(deviceIdFor(s.dev), layout.inputs.size());
  if (copy.names) {
    int failed = 0;
    for (std::size_t i = 0; i < layout.inputs.size(); ++i) {
      const auto& name = (*copy.names)[i].empty() ? layout.inputs[i].defaultName : (*copy.names)[i];
      if (!s.client->write(usb::makeSetName(0, usb::kSectionInput, static_cast<std::uint32_t>(i), 0, name))) ++failed;
    }
    if (failed) log(LogEvent::Level::Warn, std::format("Quantum: {} of the input names weren't taken", failed));
  }
  const auto copiedMix = copy.mix.value_or(UsbMix{});
  auto model = usbDeviceModel(s.dev, layout, *status, s.audio, copy.names.value_or(std::vector<std::string>{}), copiedMix);
  auto mix = usbFullMix(model, layout, copiedMix);
  const bool turnedOn = copy.mixerMode && restoreMixerMode(*s.client, model, layout, *copy.mixerMode);
  if (turnedOn || (copy.mix && !bypassed(model, layout))) {
    auto gains = usbMixGains(model, layout, mix);
    if (sendGains(*s.client, gains)) s.sent = std::move(gains);
  }
  s.id = model.info.id;
  for (const auto& [pid, p] : model.params) s.values[pid] = p.value;
  {
    std::lock_guard lock(m_);
    deviceId_ = s.id;
    model_ = model;
    layout_ = &layout;
    mix_ = std::move(mix);
  }
  lastProblem_.clear();
  log(LogEvent::Level::Info, std::format("connected to {} over USB (firmware {})", model.info.name, model.info.firmware));
  events_.push(ConnectedEvent{std::move(model)});
  events_.push(MetersEvent{s.id, usbMeters(layout, *status)});
  return s;
}

void QuantumUsbBackend::disconnect(std::optional<Session>& s, std::string reason) {
  saveMixIfDue(*s, true);  // a change not saved yet isn't lost with the connection
  {
    std::lock_guard lock(m_);
    deviceId_.clear();
    model_ = {};
    layout_ = nullptr;
    pending_.clear();
    mix_.clear();
    mixConfirm_.clear();
    mixWhole_ = false;
  }
  events_.push(DisconnectedEvent{s->id, std::move(reason)});
  s.reset();
}

// Reads the audio side into s.audio; a failed read keeps what was read before.
void QuantumUsbBackend::readAudio(Session& s) {
  s.lastAudioRead = std::chrono::steady_clock::now();
  if (!s.dev.audio && s.dev.findAudio) s.dev.audio = s.dev.findAudio();
  if (!s.dev.audio) return;
  auto a = s.dev.audio->read();
  if (!a) {
    problem("Quantum's audio side: " + a.error());
    return;
  }
  if (a->rate) s.lastRate = a->rate;
  else a->rate = s.lastRate;
  s.audio = std::move(*a);
}

// The changes asked for since the last round, each a write of its own; the status read after
// them confirms the values (sent even when unchanged).
QuantumUsbBackend::Written QuantumUsbBackend::sendPending(Session& s) {
  std::vector<Pending> writes;
  {
    std::lock_guard lock(m_);
    writes.swap(pending_);
  }
  Written w;
  for (auto& [pid, messages] : writes) {
    for (auto& message : messages)
      if (auto r = s.client->write(std::move(message)); !r) {
        log(LogEvent::Level::Warn, std::format("Quantum: setting {}: {}", pid, r.error()));
        w.failed.insert(pid);
      }
    w.confirm.insert(pid);
  }
  return w;
}

// The mix: the gains that changed (the whole matrix when the device's aren't known), none while
// the mixer is bypassed. Tormix holds the mix from its first change: its copy is saved a moment
// after the last change.
void QuantumUsbBackend::sendMix(Session& s) {
  std::vector<std::string> mixed;
  std::optional<std::vector<usb::Gain>> gains;
  bool whole = false;
  {
    std::lock_guard lock(m_);
    mixed.swap(mixConfirm_);
    whole = std::exchange(mixWhole_, false);
    if (mixed.empty() && !whole) return;
    if (bypassed(model_, *s.layout)) s.sent.reset();
    else gains = usbMixGains(model_, *s.layout, mix_);
  }
  if (gains) {
    std::vector<usb::Gain> changed;
    if (!s.sent || whole || s.sent->size() != gains->size()) changed = *gains;
    else
      for (std::size_t i = 0; i < gains->size(); ++i)
        if ((*gains)[i] != (*s.sent)[i]) changed.push_back((*gains)[i]);
    if (changed.empty() || sendGains(*s.client, changed)) s.sent = std::move(gains);
    else s.sent.reset();
  }
  if (!mixed.empty() || (whole && gains)) s.mixSaveAt = std::chrono::steady_clock::now() + timings_.mixSave;
  if (mixed.empty()) return;
  std::lock_guard lock(m_);
  for (const auto& pid : mixed)
    if (const auto* p = model_.find(pid)) {
      s.values[pid] = p->value;
      events_.push(ValueChangedEvent{s.id, pid, p->value});
    }
}

void QuantumUsbBackend::saveMixIfDue(Session& s, bool now) {
  if (!s.mixSaveAt || (!now && std::chrono::steady_clock::now() < *s.mixSaveAt)) return;
  s.mixSaveAt.reset();
  UsbMix mix;
  {
    std::lock_guard lock(m_);
    mix = mix_;
  }
  saveMix(s.id, mix);
}

// The status read into the model: what changed on the device, and the values the last writes
// asked for, confirmed or put back.
void QuantumUsbBackend::mergeStatus(Session& s, const usb::Status& status, const Written& written) {
  std::lock_guard lock(m_);
  bool linksChanged = std::ranges::any_of(written.confirm, isLinkParam);
  for (auto& [pid, v] : usbValues(s.dev, *s.layout, status, s.audio)) {
    auto it = s.values.find(pid);
    if (it == s.values.end() || (it->second == v && !written.confirm.contains(pid))) continue;  // only parameters in the snapshot
    it->second = v;
    if (auto* p = model_.find(pid)) p->value = v;
    model_.refreshBlockedChoices(pid);
    linksChanged = linksChanged || isLinkParam(pid);
    events_.push(ValueChangedEvent{s.id, pid, std::move(v)});
  }
  for (const auto& pid : written.confirm) {
    auto* p = model_.find(pid);
    auto it = s.values.find(pid);
    if (!p || it == s.values.end()) continue;
    if (statusHolds(pid) || written.failed.contains(pid)) {
      p->value = it->second;  // a value set() took that the device didn't (yet) report back, or didn't take
      if (!statusHolds(pid)) events_.push(ValueChangedEvent{s.id, pid, it->second});
    } else {
      // Not in the status (the mixer mode, the names): what was written; the meters correct
      // the mixer mode if the device didn't take it.
      it->second = p->value;
      events_.push(ValueChangedEvent{s.id, pid, p->value});
    }
  }
  if (linksChanged) model_.refreshStereoPairs();
  if (std::ranges::any_of(written.confirm,
                          [&](const std::string& pid) { return pid.ends_with(".name") && !written.failed.contains(pid); }))
    saveNames(s.id, model_, s.layout->inputs.size());
  if (written.confirm.contains("device.mixerMode") && !written.failed.contains("device.mixerMode")) saveMixerMode(s);
}

// The mixer mode, from the meters: another one is followed once it has held.
void QuantumUsbBackend::followMixerMode(Session& s, const usb::Status& status) {
  const auto fits = usb::mixerModesFromMeters(*s.layout, status);
  if (fits.empty()) return;
  std::lock_guard lock(m_);
  auto* p = model_.find("device.mixerMode");
  const auto current = p ? enumIndex(*p) : std::nullopt;
  const auto now = std::chrono::steady_clock::now();
  if (!p || (current && std::ranges::find(fits, *current) != fits.end())) {
    s.otherMode.reset();
  } else if (s.otherMode != fits.front()) {
    s.otherMode = fits.front();
    s.otherModeSince = now;
  } else if (now - s.otherModeSince >= timings_.mixerModeHold) {
    p->value = enumValue(*s.otherMode, s.layout->mixerModes.size());
    s.values[p->info.id] = p->value;
    s.sent.reset();  // turned on or changed elsewhere: whoever did may have written its own mix
    events_.push(ValueChangedEvent{s.id, p->info.id, p->value});
    s.otherMode.reset();
  }
}

// The mixes the mixer mode doesn't feed, after it changed (set, or followed).
void QuantumUsbBackend::refreshBlockedMixes(Session& s) {
  std::lock_guard lock(m_);
  const auto* mode = model_.find("device.mixerMode");
  for (auto& [pid, why] : usbMixBlocked(*s.layout, mode ? enumIndex(*mode) : std::nullopt)) {
    auto it = s.values.find(pid);
    if (it == s.values.end() || it->second == ParamValue{why}) continue;
    it->second = why;
    if (auto* p = model_.find(pid)) p->value = why;
    events_.push(ValueChangedEvent{s.id, pid, std::move(why)});
  }
}

}  // namespace

std::unique_ptr<IMixerBackend> createQuantumUsbBackend(BackendOptions options, UsbOpener open, UsbTimings timings) {
  return std::make_unique<QuantumUsbBackend>(std::move(options), std::move(open), timings);
}

}  // namespace tormix::quantum
