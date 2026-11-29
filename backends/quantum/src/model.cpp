#include "tormix/quantum/model.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <ranges>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace tormix::quantum {

namespace {

using json = nlohmann::json;
using Pair = std::pair<std::string_view, std::string_view>;  // native key, canonical suffix

// line/chN/<native>  <->  input.N.<canonical>
constexpr std::array kInputKeys{
    Pair{"preampgain", "gain"}, Pair{"trim", "trim"}, Pair{"48v", "phantom"}, Pair{"pad", "pad"},
    Pair{"hpf", "hpf"},         Pair{"link", "link"}, Pair{"username", "name"}, Pair{"autogain", "autogain"},
    Pair{"select", "select"},   Pair{"clip", "clip"},     Pair{"color", "color"},
};
// line/chN/<native>  <->  mix.main.input.N.<canonical>
constexpr std::array kMainSendKeys{
    Pair{"volume", "level"}, Pair{"mute", "mute"}, Pair{"solo", "solo"}, Pair{"pan", "pan"},
};
// aux/chM/<native> or main/ch1/<native>  <->  mix.<id>.<canonical>
constexpr std::array kBusKeys{
    Pair{"volume", "level"}, Pair{"mute", "mute"}, Pair{"mono", "mono"}, Pair{"username", "name"}, Pair{"color", "color"},
};

constexpr auto kToggleKeys = std::to_array<std::string_view>({
    "mute", "solo", "48v", "pad", "hpf", "link", "linkmaster", "select", "disabled",
    "autogain", "preampactive", "clip", "mono", "dim", "speakerA", "speakerB", "adatEnable",
});
// global/<key>: output level knobs (no ranges in Synchronize; see PROTOCOL.md "Monitor section").
constexpr auto kVolumeKeys = std::to_array<std::string_view>({"mainOutVolume", "phones1_volume", "phones2_volume"});
// global/<key> settings whose labels/units Synchronize does not give; read from Universal Control's settings page.
struct GlobalOverride {
  std::string_view key;
  std::array<std::string_view, 3> labels;  // enum labels ("" = unused), or none for a continuous value
  double min = 0.0, max = 1.0;
  std::string_view units;
};
constexpr std::array kGlobalOverrides{
    GlobalOverride{"muteButtonMode", {"Mute", "Dim", ""}, 0.0, 1.0, ""},
    GlobalOverride{"speakerSelectMode", {"Off", "A - B", "A - A + B"}, 0.0, 1.0, ""},
    GlobalOverride{"dimLevel", {"", "", ""}, -30.0, 0.0, "gain"},
    GlobalOverride{"ledBrightness", {"", "", ""}, 0.0, 100.0, "%"},
};
constexpr auto kReadOnlyKeys = std::to_array<std::string_view>({"clip", "chnum", "autogainStatus", "buildNumber"});

template <std::size_t N>
std::optional<std::string_view> lookup(const std::array<Pair, N>& table, std::string_view key, bool forward) {
  for (const auto& [native, canonical] : table) {
    if ((forward ? native : canonical) == key) return forward ? canonical : native;
  }
  return std::nullopt;
}

template <std::size_t N>
bool contains(const std::array<std::string_view, N>& set, std::string_view key) {
  return std::ranges::find(set, key) != set.end();
}

std::optional<int> parseInt(std::string_view s) {
  int v = 0;
  auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (ec != std::errc{} || ptr != s.data() + s.size()) return std::nullopt;
  return v;
}

// "ch12" -> 12
std::optional<int> channelNumber(std::string_view s) {
  if (!s.starts_with("ch")) return std::nullopt;
  return parseInt(s.substr(2));
}

// "aux3" -> 3
std::optional<int> auxNumber(std::string_view s) {
  if (!s.starts_with("aux")) return std::nullopt;
  return parseInt(s.substr(3));
}

std::vector<std::string_view> split(std::string_view s, char sep, std::size_t maxParts) {
  std::vector<std::string_view> parts;
  while (parts.size() + 1 < maxParts) {
    auto pos = s.find(sep);
    if (pos == std::string_view::npos) break;
    parts.push_back(s.substr(0, pos));
    s.remove_prefix(pos + 1);
  }
  parts.push_back(s);
  return parts;
}

std::string collapseSpaces(std::string_view s) {
  std::string out;
  for (char c : s) {
    if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
    out.push_back(c);
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string busCanonical(std::string_view busId, std::string_view key) {
  if (auto s = lookup(kBusKeys, key, true)) return std::format("mix.{}.{}", busId, *s);
  return std::format("mix.{}.x.{}", busId, key);
}

std::optional<std::string> busNative(std::string_view section, int ch, std::string_view rest) {
  if (rest.starts_with("x.")) return std::format("{}/ch{}/{}", section, ch, rest.substr(2));
  if (auto n = lookup(kBusKeys, rest, false)) return std::format("{}/ch{}/{}", section, ch, *n);
  return std::nullopt;
}

Curve parseCurve(const std::string& c) {
  if (c == "linear") return Curve::Linear;
  if (c == "fader") return Curve::Fader;
  return Curve::Unknown;
}

void addParams(DeviceModel& model, std::string_view nativePrefix, const json& node) {
  const auto values = node.value("values", json::object());
  const auto ranges = node.value("ranges", json::object());
  const auto strings = node.value("strings", json::object());

  for (const auto& [key, raw] : values.items()) {
    const auto nativeId = std::format("{}/{}", nativePrefix, key);
    auto canonical = canonicalFromNative(nativeId);
    if (!canonical) continue;

    Param p;
    p.info.id = *canonical;
    p.info.nativeId = nativeId;
    p.info.readOnly = contains(kReadOnlyKeys, key);

    if (key == "color" && raw.is_number()) {
      // A u32 color. Kept as text: a float would drop its low (red) byte.
      p.info.kind = ParamKind::Color;
      p.value = colorFromDevice(static_cast<std::uint32_t>(raw.get<double>()));
    } else if (raw.is_string()) {
      p.info.kind = ParamKind::Text;
      p.value = raw.get<std::string>();
    } else if (raw.is_number() || raw.is_boolean()) {
      p.value = raw.is_boolean() ? (raw.get<bool>() ? 1.0f : 0.0f) : raw.get<float>();
      if (strings.contains(key) && strings[key].is_array()) {
        p.info.kind = ParamKind::Enum;
        for (const auto& label : strings[key]) p.info.enumLabels.push_back(collapseSpaces(label.get<std::string>()));
      } else if (contains(kToggleKeys, key)) {
        p.info.kind = ParamKind::Toggle;
      } else {
        p.info.kind = ParamKind::Continuous;
      }
      // Aux sends (auxN) come without a range; they are faders like `volume` (same 69 steps in Universal Control).
      const bool auxSend = auxNumber(key).has_value() && !ranges.contains(key) && ranges.contains("volume");
      if (nativePrefix == "global") {
        for (const auto& o : kGlobalOverrides) {
          if (o.key != key) continue;
          p.info.enumLabels.clear();
          for (auto l : o.labels)
            if (!l.empty()) p.info.enumLabels.emplace_back(l);
          if (!p.info.enumLabels.empty()) {
            p.info.kind = ParamKind::Enum;
          } else {
            p.info.kind = ParamKind::Continuous;
            p.info.min = o.min;
            p.info.max = o.max;
            p.info.units = o.units;
          }
        }
      }
      if (nativePrefix == "global" && contains(kVolumeKeys, key)) {
        p.info.min = -96.0;
        p.info.max = 0.0;
        p.info.units = "gain";
        p.info.curve = Curve::Volume;
      }
      if (ranges.contains(key) || auxSend) {
        const auto& r = ranges[auxSend ? std::string("volume") : key];
        p.info.min = r.value("min", 0.0);
        p.info.max = r.value("max", 1.0);
        p.info.units = r.value("units", std::string{});
        p.info.curve = parseCurve(r.value("curve", std::string{"linear"}));
      }
      if (nativePrefix.starts_with("line/") && key == "trim") {  // Synchronize gives no dB range; Universal Control shows -12..+12 dB
        p.info.min = -12.0;
        p.info.max = 12.0;
        p.info.units = "gain";
      }
    } else {
      continue;  // objects/arrays/null: not a parameter
    }
    model.params.insert_or_assign(p.info.id, std::move(p));
  }
}

// children of e.g. "line" sorted by channel number
std::vector<std::pair<int, const json*>> channelNodes(const json& children, std::string_view section) {
  std::vector<std::pair<int, const json*>> out;
  auto it = children.find(section);
  if (it == children.end()) return out;
  auto ch = it->find("children");
  if (ch == it->end()) return out;
  for (const auto& [name, node] : ch->items())
    if (auto n = channelNumber(name)) out.emplace_back(*n, &node);
  std::ranges::sort(out, {}, &std::pair<int, const json*>::first);
  return out;
}

ChannelKind kindFromLabel(std::string_view label) {
  if (label.starts_with("In")) return ChannelKind::Analog;
  if (label.starts_with("S/PDIF") || label.starts_with("ADAT")) return ChannelKind::Digital;
  if (label.starts_with("USB")) return ChannelKind::Playback;
  return ChannelKind::Other;
}

}  // namespace

std::string colorFromDevice(std::uint32_t abgr) {
  const std::uint32_t r = abgr & 0xFF, g = (abgr >> 8) & 0xFF, b = (abgr >> 16) & 0xFF, a = abgr >> 24;
  return colorText((a << 24) | (r << 16) | (g << 8) | b);
}

std::optional<std::uint32_t> colorToDevice(std::string_view text) {
  if (text.empty()) return 0u;
  const auto rgb = parseColor(text);
  if (!rgb) return std::nullopt;
  const std::uint32_t r = (*rgb >> 16) & 0xFF, g = (*rgb >> 8) & 0xFF, b = *rgb & 0xFF;
  return 0xFF000000u | (b << 16) | (g << 8) | r;
}

std::string meterId(std::size_t index, std::size_t inputCount, std::size_t auxCount) {
  if (index < inputCount) return std::format("input.{}", index + 1);
  const std::size_t out = index - inputCount;
  const char* side = out % 2 == 0 ? "l" : "r";
  if (out < auxCount * 2) return std::format("mix.aux{}.{}", out / 2 + 1, side);
  if (out < auxCount * 2 + 2) return std::format("mix.main.{}", side);
  return std::format("x.meter.{}", index);
}

std::optional<std::string> canonicalFromNative(std::string_view nativePath) {
  const auto parts = split(nativePath, '/', 3);
  if (parts.size() == 2 && parts[0] == "global") return std::format("device.{}", parts[1]);
  if (parts.size() != 3) return std::nullopt;
  const auto section = parts[0];
  const auto key = parts[2];
  const auto ch = channelNumber(parts[1]);
  if (!ch) return std::nullopt;

  if (section == "line") {
    if (auto s = lookup(kMainSendKeys, key, true)) return std::format("mix.main.input.{}.{}", *ch, *s);
    if (auto aux = auxNumber(key)) return std::format("mix.aux{}.input.{}.level", *aux, *ch);
    if (auto s = lookup(kInputKeys, key, true)) return std::format("input.{}.{}", *ch, *s);
    return std::format("input.{}.x.{}", *ch, key);
  }
  if (section == "aux") return busCanonical(std::format("aux{}", *ch), key);
  if (section == "main" && *ch == 1) return busCanonical("main", key);
  return std::nullopt;
}

std::optional<std::string> nativeFromCanonical(std::string_view id) {
  if (id.starts_with("device.")) return std::format("global/{}", id.substr(7));

  if (id.starts_with("input.")) {
    const auto parts = split(id.substr(6), '.', 2);  // N, rest
    if (parts.size() != 2) return std::nullopt;
    const auto ch = parseInt(parts[0]);
    if (!ch) return std::nullopt;
    if (parts[1].starts_with("x.")) return std::format("line/ch{}/{}", *ch, parts[1].substr(2));
    if (auto n = lookup(kInputKeys, parts[1], false)) return std::format("line/ch{}/{}", *ch, *n);
    return std::nullopt;
  }

  if (id.starts_with("mix.")) {
    const auto parts = split(id.substr(4), '.', 2);  // mixId, rest
    if (parts.size() != 2) return std::nullopt;
    const auto mixId = parts[0];
    const auto rest = parts[1];

    if (rest.starts_with("input.")) {
      const auto sub = split(rest.substr(6), '.', 2);  // N, field
      if (sub.size() != 2) return std::nullopt;
      const auto ch = parseInt(sub[0]);
      if (!ch) return std::nullopt;
      if (mixId == "main") {
        if (auto n = lookup(kMainSendKeys, sub[1], false)) return std::format("line/ch{}/{}", *ch, *n);
        return std::nullopt;
      }
      if (auto aux = auxNumber(mixId); aux && sub[1] == "level") return std::format("line/ch{}/aux{}", *ch, *aux);
      return std::nullopt;
    }
    if (mixId == "main") return busNative("main", 1, rest);
    if (auto aux = auxNumber(mixId)) return busNative("aux", *aux, rest);
  }
  return std::nullopt;
}

std::expected<DeviceModel, Error> buildModel(const json& sync, DeviceInfo info) {
  if (!sync.is_object() || sync.value("id", std::string{}) != "Synchronize")
    return std::unexpected(Error{Error::Code::Protocol, "not a Synchronize message"});
  auto childrenIt = sync.find("children");
  if (childrenIt == sync.end() || !childrenIt->is_object())
    return std::unexpected(Error{Error::Code::Protocol, "Synchronize without children"});
  const auto& children = *childrenIt;

  DeviceModel model;
  model.info = std::move(info);
  model.caps = Capabilities{.preamps = true, .sends = true, .routing = false, .stereoLink = true,
                            .meters = true, .scenes = true};  // store, recall, delete: PROTOCOL.md "Scenes"

  if (auto g = children.find("global"); g != children.end()) {
    addParams(model, "global", *g);
    if (model.info.firmware.empty())
      model.info.firmware = g->value("values", json::object()).value("buildNumber", std::string{});
  }

  for (const auto& [n, node] : channelNodes(children, "line")) {
    addParams(model, std::format("line/ch{}", n), *node);
    const auto values = node->value("values", json::object());
    Channel ch;
    ch.number = n;
    ch.id = std::format("input.{}", n);
    ch.hardwareLabel = collapseSpaces(values.value("chnum", std::string{}));
    ch.userLabel = collapseSpaces(values.value("username", std::string{}));
    if (ch.userLabel == ch.hardwareLabel) ch.userLabel.clear();
    ch.kind = kindFromLabel(ch.hardwareLabel);
    if (values.value("link", 0.0) >= 0.5) ch.stereoPartner = values.value("linkmaster", 0.0) >= 0.5 ? n + 1 : n - 1;
    model.inputs.push_back(std::move(ch));
  }

  auto busHardware = [](const json& node) {
    return collapseSpaces(node.value("values", json::object()).value("chnum", std::string{}));
  };
  auto busLabel = [&](const json& node) {
    auto label = collapseSpaces(node.value("values", json::object()).value("username", std::string{}));
    return label.empty() ? busHardware(node) : label;
  };

  for (const auto& [n, node] : channelNodes(children, "main")) {
    if (n != 1) continue;
    addParams(model, "main/ch1", *node);
    model.mixes.push_back(Mix{.id = "main", .label = busLabel(*node), .hardwareLabel = busHardware(*node)});
  }
  for (const auto& [n, node] : channelNodes(children, "aux")) {
    addParams(model, std::format("aux/ch{}", n), *node);
    model.mixes.push_back(Mix{.id = std::format("aux{}", n), .label = busLabel(*node), .hardwareLabel = busHardware(*node)});
  }

  if (model.inputs.empty()) return std::unexpected(Error{Error::Code::Protocol, "Synchronize has no input channels"});
  return model;
}

}  // namespace tormix::quantum
