#include "tormix/mixer/soft_model.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace tormix {

void addParam(DeviceModel& m, const std::string& id, ParamKind kind, ParamValue value, double min, double max,
              std::string units, Curve curve, std::string label, std::string group, bool readOnly) {
  Param p;
  p.info = ParamInfo{.id = id, .nativeId = id, .kind = kind, .min = min, .max = max, .units = std::move(units), .curve = curve,
                     .enumLabels = {}, .enumBlocked = {}, .readOnly = readOnly, .label = std::move(label), .group = std::move(group),
                     .transient = false};
  p.value = std::move(value);
  m.params.insert_or_assign(id, std::move(p));
}

std::optional<InputParam> splitInputParam(std::string_view id) {
  const auto pos = id.find("input.");
  if (pos == std::string_view::npos) return std::nullopt;
  auto tail = id.substr(pos + 6);
  const auto dot = tail.find('.');
  if (dot == std::string_view::npos) return std::nullopt;
  int n = 0;
  if (std::from_chars(tail.data(), tail.data() + dot, n).ec != std::errc{}) return std::nullopt;
  return InputParam{std::string(id.substr(0, pos)), n, std::string(tail.substr(dot + 1))};
}

std::expected<ParamValue, Error> checkSet(const DeviceModel& m, std::string_view deviceId, std::string_view paramId,
                                          ParamValue value) {
  if (!deviceId.empty() && deviceId != m.info.id)
    return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
  const auto* p = m.find(paramId);
  if (!p) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
  if (p->info.readOnly) return std::unexpected(Error{Error::Code::InvalidArgument, "parameter is read-only"});
  if (!valueFits(p->info, value)) return std::unexpected(Error{Error::Code::InvalidArgument, "a value of another kind"});
  if (const auto* f = std::get_if<float>(&value)) {
    if (!std::isfinite(*f)) return std::unexpected(Error{Error::Code::InvalidArgument, "not a number"});
    value = std::clamp(*f, 0.0f, 1.0f);
  }
  return value;
}

PairedChanges pairedChanges(const DeviceModel& m, std::string_view paramId, const ParamValue& value) {
  PairedChanges out;
  const auto ip = splitInputParam(paramId);
  if (!ip) return out;
  if (ip->prefix.empty() && ip->rest == "link") {
    out.linked = true;
    const int other = pairNeighbour(ip->channel);
    const auto* a = m.input(ip->channel);
    const auto* b = m.input(other);
    if (!a || !b || a->kind != b->kind) {
      out.writes.emplace_back(std::string(paramId), 0.0f);  // no neighbour of the same kind to pair with
      return out;
    }
    const bool linked = std::get<float>(value) >= 0.5f;
    const int first = std::min(ip->channel, other);
    out.writes.emplace_back(std::format("input.{}.link", other), linked ? 1.0f : 0.0f);
    out.writes.emplace_back(std::format("mix.main.input.{}.pan", first), linked ? 0.0f : 0.5f);
    out.writes.emplace_back(std::format("mix.main.input.{}.pan", first + 1), linked ? 1.0f : 0.5f);
    return out;
  }
  if (ip->rest == "pan" || ip->rest == "name" || ip->rest == "link" || ip->rest == "color") return out;
  if (const auto* ch = m.input(ip->channel); ch && ch->stereoPartner) {
    auto partnerId = std::format("{}input.{}.{}", ip->prefix, *ch->stereoPartner, ip->rest);
    if (m.find(partnerId)) out.writes.emplace_back(std::move(partnerId), value);
  }
  return out;
}

void setWithPair(DeviceModel& m, std::string_view paramId, const ParamValue& value, const PutParam& put) {
  put(std::string(paramId), value);
  const auto paired = pairedChanges(m, paramId, value);
  for (const auto& [id, v] : paired.writes) put(id, v);
  if (paired.linked) m.refreshStereoPairs();
  m.refreshLabel(paramId);
}

ScenesEvent scenesEvent(const std::string& deviceId, const Scenes& scenes) {
  ScenesEvent ev{deviceId, {}};
  for (const auto& [name, snap] : scenes) ev.scenes.push_back(name);
  return ev;
}

namespace scenes {

void store(Scenes& all, std::string_view name, const DeviceModel& m, const std::function<bool(const Param&)>& keeps,
           EventQueue<BackendEvent>& events) {
  auto& snap = all[std::string(name)];
  snap.clear();
  for (const auto& [id, p] : m.params)
    if (keeps(p)) snap[id] = p.value;
  events.push(SceneEvent{m.info.id, SceneEvent::Kind::Stored, std::string(name)});
  events.push(scenesEvent(m.info.id, all));
}

std::expected<void, Error> recall(const Scenes& all, std::string_view name, DeviceModel& m, const PutParam& put,
                                  EventQueue<BackendEvent>& events) {
  const auto it = all.find(std::string(name));
  if (it == all.end()) return std::unexpected(Error{Error::Code::NotFound, "no such scene"});
  for (const auto& [id, v] : it->second)
    if (m.find(id)) put(id, v);
  m.refreshStereoPairs();
  for (const auto& [id, v] : it->second) m.refreshLabel(id);
  events.push(SceneEvent{m.info.id, SceneEvent::Kind::Recalled, std::string(name)});
  return {};
}

std::expected<void, Error> remove(Scenes& all, std::string_view name, const DeviceModel& m,
                                  EventQueue<BackendEvent>& events) {
  if (!all.erase(std::string(name))) return std::unexpected(Error{Error::Code::NotFound, "no such scene"});
  events.push(SceneEvent{m.info.id, SceneEvent::Kind::Deleted, std::string(name)});
  events.push(scenesEvent(m.info.id, all));
  return {};
}

}  // namespace scenes

}  // namespace tormix
