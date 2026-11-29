#include "tormix/scarlett2/device_model.hpp"

#include <algorithm>
#include <charconv>
#include <format>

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

bool isInputType(PortType t) { return t == PortType::Analogue || t == PortType::Spdif || t == PortType::Adat; }

std::string inputLabel(Port p) {
  switch (p.type) {
    case PortType::Analogue: return std::format("In {}", p.index + 1);
    case PortType::Spdif: return std::format("S/PDIF {}", p.index + 1);
    case PortType::Adat: return std::format("ADAT {}", p.index + 1);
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
    labels.push_back(isInputType(p.type) ? inputLabel(p) : sourceName(m, p));  // inputs: as their channel is named
  }
  return labels;
}

// Why `source` can't feed `destination` ("" = it can). A mix into the mixer would feed back
// into itself; Focusrite Control doesn't offer it either. Fan-out is free: a source may feed
// any number of destinations, each destination takes one source.
std::string blockedReason(const Model& m, int destination, int source) {
  const auto d = destinationAt(m, destination);
  const auto s = sourceAt(m, source);
  if (d && s && d->type == PortType::Mix && s->type == PortType::Mix)
    return "A mix can't feed the mixer: it would feed back into itself";
  return {};
}

float level(std::uint32_t meter) { return std::min(1.0f, static_cast<float>(meter) / 4095.0f); }

constexpr std::string_view kStandalone = "device.standalone";
constexpr std::string_view kLocked = "device.clock.locked";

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
  if (!p || !isInputType(p->type)) return std::nullopt;
  int n = 0;
  for (int i = 0; i <= source; ++i)
    if (auto q = sourceAt(m, i); q && isInputType(q->type)) ++n;
  return n;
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
  return out;
}

DeviceModel makeDeviceModel(const Model& m, std::string_view serial, std::uint32_t firmware, const DeviceState& state) {
  DeviceModel dm;
  dm.info = DeviceInfo{.id = deviceIdFor(serial), .name = std::string(m.name), .serial = std::string(serial),
                       .firmware = std::to_string(firmware), .backend = "scarlett2"};
  dm.caps = Capabilities{.preamps = false, .sends = false, .routing = true, .stereoLink = false, .meters = true,
                         .scenes = false};
  for (int i = 0; i < sourceCount(m); ++i) {
    const auto p = *sourceAt(m, i);
    const auto n = inputNumber(m, i);
    if (!n) continue;
    dm.inputs.push_back(Channel{.number = *n, .id = std::format("input.{}", *n), .hardwareLabel = inputLabel(p),
                                .userLabel = {},
                                .kind = p.type == PortType::Analogue ? ChannelKind::Analog : ChannelKind::Digital,
                                .stereoPartner = std::nullopt});
  }

  const auto labels = sourceLabels(m);
  for (int d = 0; d < destinationCount(m); ++d) {
    const auto dst = *destinationAt(m, d);
    std::vector<std::string> blocked(labels.size());
    bool any = false;
    for (int src = 0; src < sourceCount(m); ++src) {
      blocked[static_cast<std::size_t>(src)] = blockedReason(m, d, src);
      any = any || !blocked[static_cast<std::size_t>(src)].empty();
    }
    if (!any) blocked.clear();
    Param p;
    p.info = ParamInfo{.id = routeParamId(m, d), .nativeId = std::format("mux/{:#05x}", portId(dst)),
                       .kind = ParamKind::Enum, .min = 0, .max = static_cast<double>(labels.size() - 1),
                       .units = {}, .curve = Curve::Linear, .enumLabels = labels, .enumBlocked = std::move(blocked),
                       .readOnly = false,
                       .label = destinationName(m, dst), .group = groupName(dst.type)};
    p.value = 0.0f;
    dm.params.insert_or_assign(p.info.id, std::move(p));
  }
  auto toggle = [&](std::string_view id, std::string nativeId, bool readOnly, std::string label) {
    Param p;
    p.info = ParamInfo{.id = std::string(id), .nativeId = std::move(nativeId), .kind = ParamKind::Toggle,
                       .min = 0, .max = 1, .units = {}, .curve = Curve::Linear, .enumLabels = {}, .enumBlocked = {}, .readOnly = readOnly,
                       .label = std::move(label), .group = "Device"};
    p.value = 0.0f;
    dm.params.insert_or_assign(p.info.id, std::move(p));
  };
  toggle(kStandalone, std::format("data/{:#x}", m.config.standalone), false,
         "Standalone (keeps routing without a computer)");
  toggle(kLocked, "sync", true, "Clock locked");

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
  if (auto d = routeDestination(m, paramId)) {
    const auto src = enumIndex(*f, static_cast<std::size_t>(sourceCount(m)));
    if (!src) return std::unexpected("no sources");
    if (auto why = blockedReason(m, *d, static_cast<int>(*src)); !why.empty()) return std::unexpected(why);
    return Change{.route = std::pair{*d, static_cast<int>(*src)}, .standalone = std::nullopt};
  }
  if (paramId == kStandalone) return Change{.route = std::nullopt, .standalone = *f >= 0.5f};
  if (paramId == kLocked) return std::unexpected(std::format("{} is read-only", paramId));
  return std::unexpected(std::format("unknown parameter '{}'", paramId));
}

}  // namespace tormix::scarlett2
