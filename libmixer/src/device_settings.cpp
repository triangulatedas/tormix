#include "tormix/mixer/device_settings.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <set>

#include <nlohmann/json.hpp>

#include "tormix/mixer/soft_model.hpp"
#include "tormix/platform/json.hpp"

namespace tormix {

namespace {

constexpr std::string_view kFormat = "Tormix device settings";
constexpr int kVersion = 1;

bool kept(const Param& p) { return !p.info.readOnly && !p.info.transient; }

std::optional<StoredValue> stored(const Param& p) {
  if (const auto* text = std::get_if<std::string>(&p.value)) return StoredValue{*text};
  const float v = std::get<float>(p.value);
  switch (p.info.kind) {
    case ParamKind::Toggle: return StoredValue{v >= 0.5f};
    case ParamKind::Enum: {
      const auto i = enumIndex(v, p.info.enumLabels.size());
      if (!i) return std::nullopt;
      return StoredValue{p.info.enumLabels[*i]};
    }
    case ParamKind::Continuous: return StoredValue{static_cast<double>(v)};
    case ParamKind::Text:
    case ParamKind::Color: break;
  }
  return std::nullopt;
}

// The file's value as the device's parameter takes it, or why it can't.
std::expected<ParamValue, std::string> valueFor(const ParamInfo& info, const StoredValue& v) {
  switch (info.kind) {
    case ParamKind::Toggle:
      if (const auto* b = std::get_if<bool>(&v)) return ParamValue{*b ? 1.0f : 0.0f};
      return std::unexpected("not on/off here");
    case ParamKind::Enum: {
      const auto* name = std::get_if<std::string>(&v);
      if (!name) return std::unexpected("not a choice here");
      const auto it = std::ranges::find(info.enumLabels, *name);
      if (it == info.enumLabels.end()) return std::unexpected(std::format("no choice \"{}\" here", *name));
      const auto i = static_cast<std::size_t>(it - info.enumLabels.begin());
      if (i < info.enumBlocked.size() && !info.enumBlocked[i].empty()) return std::unexpected(info.enumBlocked[i]);
      return ParamValue{enumValue(i, info.enumLabels.size())};
    }
    case ParamKind::Continuous:
      if (const auto* d = std::get_if<double>(&v); d && std::isfinite(*d))
        return ParamValue{static_cast<float>(std::clamp(*d, 0.0, 1.0))};
      return std::unexpected("not a level here");
    case ParamKind::Text:
    case ParamKind::Color:
      if (const auto* s = std::get_if<std::string>(&v)) return ParamValue{*s};
      return std::unexpected("not text here");
  }
  return std::unexpected("unknown kind");
}

bool sameValue(const Param& p, const ParamValue& v) {
  const auto* a = std::get_if<float>(&p.value);
  const auto* b = std::get_if<float>(&v);
  if (!a || !b) return p.value == v;
  switch (p.info.kind) {
    case ParamKind::Toggle: return (*a >= 0.5f) == (*b >= 0.5f);
    case ParamKind::Enum: return enumIndex(*a, p.info.enumLabels.size()) == enumIndex(*b, p.info.enumLabels.size());
    default: return std::abs(*a - *b) <= 1e-6f;
  }
}

constexpr std::string_view kSpeakerMode = "device.speakerSelectMode";
bool speaker(std::string_view id) { return id == "device.speakerA" || id == "device.speakerB"; }

// Device settings first (they decide what else the device takes), then links (a link pans
// its pair), then the rest. Speaker switching is turned off before the other device settings and
// on after them (some can't be set while it is on), then the speakers (the mode chooses them anew).
int writeRank(const SettingChange& c) {
  if (c.id == kSpeakerMode) {
    const auto* f = std::get_if<float>(&c.value);
    return f && *f <= 0.0f ? 0 : 2;
  }
  if (speaker(c.id)) return 3;
  if (c.id.starts_with("device.")) return 1;
  if (c.id.ends_with(".link")) return 4;
  return 5;
}

std::string shown(const Param& p, const ParamValue& v) {
  Param copy = p;
  copy.value = v;
  return formatValue(copy);
}

}  // namespace

DeviceSettings captureSettings(const DeviceModel& m) {
  DeviceSettings s;
  s.device = m.info;
  s.exported = std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  for (const auto& [id, p] : m.params)
    if (kept(p))
      if (auto v = stored(p)) s.values.emplace(id, std::move(*v));
  return s;
}

std::string settingsJson(const DeviceSettings& s) {
  nlohmann::ordered_json j;
  j["format"] = kFormat;
  j["version"] = kVersion;
  j["device"] = {{"name", s.device.name},         {"id", s.device.id},
                 {"serial", s.device.serial},     {"firmware", s.device.firmware},
                 {"backend", s.device.backend}};
  if (!s.exported.empty()) j["exported"] = s.exported;
  auto& values = j["values"] = nlohmann::ordered_json::object();
  for (const auto& [id, v] : s.values) std::visit([&](const auto& x) { values[id] = x; }, v);
  return platform::jsonText(j) + "\n";
}

std::expected<DeviceSettings, std::string> parseSettings(std::string_view text) {
  const auto j = nlohmann::json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::unexpected("not a JSON file");
  if (platform::jsonValue(j, "format", std::string{}) != kFormat) return std::unexpected("not a Tormix device settings file");
  if (platform::jsonValue(j, "version", 0) > kVersion)
    return std::unexpected("made by a newer Tormix: this one reads version 1 of the format");
  DeviceSettings s;
  if (const auto d = j.find("device"); d != j.end() && d->is_object()) {
    s.device.name = platform::jsonValue(*d, "name", std::string{});
    s.device.id = platform::jsonValue(*d, "id", std::string{});
    s.device.serial = platform::jsonValue(*d, "serial", std::string{});
    s.device.firmware = platform::jsonValue(*d, "firmware", std::string{});
    s.device.backend = platform::jsonValue(*d, "backend", std::string{});
  }
  s.exported = platform::jsonValue(j, "exported", std::string{});
  const auto values = j.find("values");
  if (values == j.end() || !values->is_object()) return std::unexpected("the file has no values");
  for (const auto& [id, v] : values->items()) {
    if (v.is_boolean()) s.values.emplace(id, v.get<bool>());
    else if (v.is_number()) s.values.emplace(id, v.get<double>());
    else if (v.is_string()) s.values.emplace(id, v.get<std::string>());
    else return std::unexpected(std::format("{}: not a value", id));
  }
  return s;
}

ImportPlan planImport(const DeviceModel& m, const DeviceSettings& s, std::string_view filter) {
  ImportPlan plan;
  std::vector<SettingChange> same;  // what the device has already, but a change may take away
  for (const auto& [id, v] : s.values) {
    if (!filter.empty() && id.find(filter) == std::string::npos) continue;
    const auto* p = m.find(id);
    if (!p) {
      plan.skipped.push_back({id, std::format("the {} has no such setting", m.info.name)});
      continue;
    }
    if (!kept(*p)) {
      plan.skipped.push_back({id, p->info.readOnly ? "read-only here" : "the moment's state, not a setting"});
      continue;
    }
    auto value = valueFor(p->info, v);
    if (!value) {
      plan.skipped.push_back({id, value.error()});
      continue;
    }
    if (sameValue(*p, *value)) {
      ++plan.same;
      if (id.ends_with(".pan") || speaker(id)) same.push_back({id, *value, formatValue(*p), shown(*p, *value)});
      continue;
    }
    plan.changes.push_back({id, *value, formatValue(*p), shown(*p, *value)});
  }
  // Linking or unlinking pans the pair, and a speaker mode starts with its own speakers: what the file
  // has there is written after it, also where the device has it now.
  std::set<int> panned;
  bool modeChanges = false;
  const auto* mode = m.find(kSpeakerMode);
  const auto* modeNow = mode ? std::get_if<float>(&mode->value) : nullptr;
  bool switching = modeNow && *modeNow > 0.0f;
  for (const auto& c : plan.changes) {
    if (const auto in = splitInputParam(c.id); in && in->prefix.empty() && in->rest == "link") {
      panned.insert(in->channel);
      panned.insert(pairNeighbour(in->channel));
    } else if (const auto* f = std::get_if<float>(&c.value); f && c.id == kSpeakerMode) {
      modeChanges = true;
      switching = *f > 0.0f;
    }
  }
  for (auto& c : same) {
    const auto in = splitInputParam(c.id);
    if (speaker(c.id) ? !modeChanges : !in || !panned.contains(in->channel)) continue;
    plan.changes.push_back(std::move(c));
    --plan.same;
  }
  if (mode && !switching) std::erase_if(plan.changes, [](const SettingChange& c) { return speaker(c.id); });
  std::ranges::stable_sort(plan.changes, {}, writeRank);
  return plan;
}

}  // namespace tormix
