#include "tormix/surface/layout.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace tormix::surface {

namespace {
using json = nlohmann::json;
constexpr int kVersion = 1;
}  // namespace

bool DeviceLayout::isVisible(int channel) const {
  auto it = channels.find(channel);
  return it == channels.end() || it->second.visible;
}

void DeviceLayout::setVisible(int channel, bool visible) {
  auto& c = channels[channel];
  if (c.visible != visible) {
    c.visible = visible;
    presetModified = true;
  }
}

std::optional<int> DeviceLayout::softPartner(const DeviceModel& model, int channel) const {
  const int first = channel % 2 == 1 ? channel : channel - 1;
  if (!softLinks.contains(first)) return std::nullopt;
  const int other = pairNeighbour(channel);
  const auto* a = model.input(channel);
  const auto* b = model.input(other);
  if (!a || !b || a->stereoPartner || b->stereoPartner) return std::nullopt;  // hardware link wins
  return other;
}

void DeviceLayout::setSoftLink(int channel, bool linked) {
  const int first = channel % 2 == 1 ? channel : channel - 1;
  if (linked) softLinks.insert(first);
  else softLinks.erase(first);
}

std::vector<std::string> linkedTargets(const DeviceLayout& layout, const DeviceModel& model, std::string_view paramId) {
  std::vector<std::string> out{std::string(paramId)};
  // Linked: "mix.<mix>.input.<n>.{level,mute,solo}". Not linked: pan, preamp.
  if (!paramId.starts_with("mix.")) return out;
  const auto inputPos = paramId.find(".input.");
  if (inputPos == std::string_view::npos) return out;
  const auto numStart = inputPos + 7;
  const auto numEnd = paramId.find('.', numStart);
  if (numEnd == std::string_view::npos) return out;
  const auto field = paramId.substr(numEnd + 1);
  if (field != "level" && field != "mute" && field != "solo") return out;
  int n = 0;
  if (std::from_chars(paramId.data() + numStart, paramId.data() + numEnd, n).ec != std::errc{}) return out;
  if (auto partner = layout.softPartner(model, n))
    out.push_back(std::format("{}{}.{}", paramId.substr(0, numStart), *partner, field));
  return out;
}

std::string DeviceLayout::labelFor(const Channel& ch) const {
  if (auto it = channels.find(ch.number); it != channels.end() && !it->second.label.empty()) return it->second.label;
  if (!ch.userLabel.empty()) return ch.userLabel;
  return ch.hardwareLabel;
}

const OtherGear* LayoutStore::gearFor(std::string_view linkFrom) const {
  if (!linkFrom.starts_with(kGearPrefix)) return nullptr;
  const auto id = linkFrom.substr(kGearPrefix.size());
  for (const auto& g : gear)
    if (g.id == id) return &g;
  return nullptr;
}

std::string presetTitle(std::string_view name) {
  if (name == kPresetMixing) return "All channels";
  if (name == kPresetTracking) return "Inputs only";
  return std::string(name);
}

bool isBuiltinPreset(std::string_view name) { return name == kPresetMixing || name == kPresetTracking; }

bool DeviceLayout::renamePreset(const std::string& from, const std::string& to) {
  if (to.empty() || isBuiltinPreset(from) || isBuiltinPreset(to) || presets.contains(to)) return false;
  auto node = presets.extract(from);
  if (node.empty()) return false;
  node.key() = to;
  presets.insert(std::move(node));
  if (activePreset == from) activePreset = to;
  return true;
}

void DeviceLayout::deletePreset(const std::string& name) {
  if (isBuiltinPreset(name)) return;
  presets.erase(name);
  if (activePreset == name) {
    activePreset.clear();
    presetModified = false;
  }
}

std::string DeviceLayout::mixLabelFor(const Mix& m) const {
  if (auto it = mixLabels.find(m.id); it != mixLabels.end() && !it->second.empty()) return it->second;
  return m.label;
}

std::set<int> builtinPreset(std::string_view name, const DeviceModel& model) {
  std::set<int> out;
  for (const auto& ch : model.inputs) {
    const bool hardware = ch.kind == ChannelKind::Analog || ch.kind == ChannelKind::Digital;
    if (name == kPresetTracking && hardware) out.insert(ch.number);
    else if (name == kPresetMixing) out.insert(ch.number);
    else if (name == kPresetMinimal && !ch.userLabel.empty()) out.insert(ch.number);
  }
  if (name == kPresetMinimal && out.empty()) {  // nothing labelled yet: fall back to analog inputs
    for (const auto& ch : model.inputs)
      if (ch.kind == ChannelKind::Analog) out.insert(ch.number);
  }
  return out;
}

void DeviceLayout::ensureDefaults(const DeviceModel& model) {
  const bool fresh = presets.empty() && channels.empty();
  for (auto name : {kPresetTracking, kPresetMixing})
    if (!presets.contains(std::string(name))) presets[std::string(name)] = builtinPreset(name, model);
  if (fresh) applyPreset(kPresetMixing);
  // A mix that no longer exists (other device firmware, etc.) falls back to main.
  bool mixExists = false;
  for (const auto& m : model.mixes) mixExists |= m.id == mix;
  if (!mixExists && !model.mixes.empty()) mix = model.mixes.front().id;
  bool lastExists = false;
  for (const auto& m : model.mixes) lastExists |= m.id == lastAux && m.id != "main";
  if (!lastExists) lastAux.clear();
  std::erase_if(activeRoutes, [&](const std::string& id) {
    return id == "main" || std::ranges::none_of(model.mixes, [&](const Mix& m) { return m.id == id; });
  });
}

bool DeviceLayout::applyPreset(std::string_view name) {
  auto it = presets.find(std::string(name));
  if (it == presets.end()) return false;
  for (auto& [n, c] : channels) c.visible = it->second.contains(n);
  for (int n : it->second) channels[n].visible = true;
  activePreset = name;
  presetModified = false;
  return true;
}

void DeviceLayout::saveActivePreset() {
  if (activePreset.empty()) return;
  auto& set = presets[activePreset];
  set.clear();
  for (const auto& [n, c] : channels)
    if (c.visible) set.insert(n);
  presetModified = false;
}

std::string LayoutStore::toJson() const {
  json root{{"version", kVersion}, {"devices", json::object()}};
  for (const auto& [id, d] : devices_) {
    json dev{{"mix", d.mix}, {"page", d.page}, {"mergeStereo", d.mergeStereo}, {"colorStrips", d.colorStrips}, {"lastAux", d.lastAux}, {"activeRoutes", d.activeRoutes}, {"showSends", d.showSends},
             {"showReturns", d.showReturns}, {"activePreset", d.activePreset},
             {"channels", json::object()}, {"presets", json::object()}, {"softLinks", d.softLinks}};
    for (const auto& [n, c] : d.channels) {
      json ch{{"visible", c.visible}};
      if (!c.label.empty()) ch["label"] = c.label;
      dev["channels"][std::to_string(n)] = std::move(ch);
    }
    for (const auto& [name, set] : d.presets) dev["presets"][name] = set;
    if (!d.mixLabels.empty()) dev["mixLabels"] = d.mixLabels;
    root["devices"][id] = std::move(dev);
  }
  if (!shortcuts.empty()) root["shortcuts"] = shortcuts;
  root["view"] = view;
  root["showFps"] = showFps;
  root["keepRunning"] = keepRunning;
  if (!projectsFolder.empty()) root["projectsFolder"] = projectsFolder;
  nlohmann::json surfaces = nlohmann::json::array();
  for (const auto& s : controller.surfaces) surfaces.push_back({{"unit", s.unit}, {"port", s.port}, {"enabled", s.enabled}});
  root["controller"] = {{"surfaces", std::move(surfaces)},
                        {"releaseForDaw", controller.releaseForDaw},
                        {"pauseMidiForDaw", controller.pauseMidiForDaw}};
  root["inUse"] = devices;
  root["focus"] = focus;
  root["links"] = json::array();
  for (const auto& l : links)
    root["links"].push_back({{"from", l.from}, {"fromPrefix", l.fromPrefix}, {"count", l.count}, {"to", l.to},
                             {"toFirst", l.toFirst}});
  if (!gear.empty()) {
    root["gear"] = json::array();
    for (const auto& g : gear) {
      json outs = json::array();
      for (const auto& o : g.outputs) outs.push_back({{"name", o.name}, {"count", o.count}});
      root["gear"].push_back({{"id", g.id}, {"name", g.name}, {"outputs", std::move(outs)}});
    }
  }
  if (!calibrations.empty()) {
    root["calibrations"] = json::array();
    for (const auto& c : calibrations) {
      json ins = json::array(), knobs = json::array();
      for (const auto& in : c.inputs) {
        json j{{"number", in.number}, {"name", in.name}, {"target", in.targetDb}};
        if (!in.values.empty()) j["values"] = in.values;
        ins.push_back(std::move(j));
      }
      for (const auto& k : c.knobs)
        knobs.push_back({{"device", k.device}, {"knob", k.knob}, {"position", k.position}, {"input", k.input}});
      json levels = json::array();
      for (const auto& l : c.levels)
        levels.push_back({{"port", l.port}, {"name", l.name}, {"value", l.value}, {"max", l.max}, {"input", l.input}});
      root["calibrations"].push_back({{"name", c.name}, {"device", c.device}, {"stored", c.stored}, {"inputs", std::move(ins)},
                                      {"knobs", std::move(knobs)}, {"levels", std::move(levels)}});
    }
  }
  return root.dump(2);
}

std::expected<LayoutStore, Error> LayoutStore::fromJson(std::string_view text) {
  auto root = json::parse(text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::unexpected(Error{Error::Code::InvalidArgument, "layout is not valid JSON"});
  LayoutStore store;
  try {
    for (const auto& [id, dev] : root.value("devices", json::object()).items()) {
      DeviceLayout d;
      d.mix = dev.value("mix", std::string{"main"});
      d.page = dev.value("page", std::string{});
      d.mergeStereo = dev.value("mergeStereo", true);
      d.colorStrips = dev.value("colorStrips", false);
      d.lastAux = dev.value("lastAux", dev.value("chosenAux", std::string{}));  // "chosenAux": older layouts
      d.activeRoutes = dev.value("activeRoutes", std::set<std::string>{});
      d.showSends = dev.value("showSends", false);
      d.showReturns = dev.value("showReturns", false);
      d.activePreset = dev.value("activePreset", std::string{});
      d.softLinks = dev.value("softLinks", std::set<int>{});
      for (const auto& [n, ch] : dev.value("channels", json::object()).items()) {
        ChannelLayout c;
        c.visible = ch.value("visible", true);
        c.label = ch.value("label", std::string{});
        d.channels[std::stoi(n)] = std::move(c);
      }
      d.mixLabels = dev.value("mixLabels", std::map<std::string, std::string>{});
      for (const auto& [name, list] : dev.value("presets", json::object()).items())
        d.presets[name] = list.get<std::set<int>>();
      store.devices_[id] = std::move(d);
    }
    store.shortcuts = root.value("shortcuts", std::map<std::string, std::string>{});
    store.view = root.value("view", std::string{"mixer"});
    store.showFps = root.value("showFps", true);
    store.keepRunning = root.value("keepRunning", true);
    store.projectsFolder = root.value("projectsFolder", std::string{});
    if (auto c = root.find("controller"); c != root.end() && c->is_object()) {
      const ControllerSettings d;
      if (auto list = c->find("surfaces"); list != c->end() && list->is_array()) {
        for (const auto& s : *list)
          if (s.is_object() && !s.value("unit", std::string{}).empty())
            store.controller.surfaces.push_back({s.value("unit", std::string{}), s.value("port", SurfaceSettings{}.port), s.value("enabled", true)});
      } else if (const auto unit = c->value("unit", std::string{}); !unit.empty()) {  // before: one controller
        store.controller.surfaces.push_back({unit, c->value("port", SurfaceSettings{}.port), c->value("enabled", false)});
      }
      store.controller.releaseForDaw = c->value("releaseForDaw", d.releaseForDaw);
      store.controller.pauseMidiForDaw = c->value("pauseMidiForDaw", d.pauseMidiForDaw);
    }
    if (auto d = root.find("inUse"); d != root.end() && d->is_array())
      store.devices = d->get<std::vector<std::string>>();
    store.focus = root.value("focus", std::string{});
    if (auto gs = root.find("gear"); gs != root.end() && gs->is_array())
      for (const auto& g : *gs) {
        OtherGear og{g.value("id", std::string{}), g.value("name", std::string{}), {}};
        for (const auto& o : g.value("outputs", json::array()))
          if (o.is_object() && o.value("count", 0) > 0) og.outputs.push_back({o.value("name", std::string{}), o.value("count", 8)});
        if (!og.id.empty()) store.gear.push_back(std::move(og));
      }
    if (auto cs = root.find("calibrations"); cs != root.end() && cs->is_array())
      for (const auto& c : *cs) {
        if (!c.is_object()) continue;
        Calibration cal{.name = c.value("name", std::string{}), .device = c.value("device", std::string{"quantum"}),
                        .stored = c.value("stored", std::string{})};
        for (const auto& in : c.value("inputs", json::array()))
          if (in.is_object() && in.value("number", 0) > 0)
            cal.inputs.push_back({in.value("number", 0), in.value("name", std::string{}),
                                  in.value("values", std::map<std::string, float>{}), in.value("target", kDefaultTargetDb)});
        for (const auto& k : c.value("knobs", json::array()))
          if (k.is_object())
            cal.knobs.push_back({k.value("device", std::string{}), k.value("knob", std::string{}),
                                 std::clamp(k.value("position", 0.5f), 0.0f, 1.0f), k.value("input", 0)});
        for (const auto& l : c.value("levels", json::array()))
          if (l.is_object() && !l.value("port", std::string{}).empty())
            cal.levels.push_back({l.value("port", std::string{}), l.value("name", std::string{"Master Level"}),
                                  l.value("value", 0), l.value("max", 127), l.value("input", 0)});
        if (!cal.name.empty()) store.calibrations.push_back(std::move(cal));
      }
    if (auto ls = root.find("links"); ls != root.end() && ls->is_array()) {
      for (const auto& l : *ls) {
        DeviceLink link;
        link.from = l.value("from", std::string{});
        link.fromPrefix = l.value("fromPrefix", link.fromPrefix);
        link.count = l.value("count", link.count);
        link.to = l.value("to", std::string{});
        link.toFirst = l.value("toFirst", link.toFirst);
        if (!link.from.empty() && !link.to.empty() && link.count > 0) store.links.push_back(std::move(link));
      }
    } else if (auto e = root.find("expander"); e != root.end() && e->is_object() && e->value("enabled", true)) {
      // Older layouts: "the Scarlett is the mixer's ADAT expander" (its ADAT out 1 on the mixer's ADAT n).
      DeviceLink link{.from = "scarlett2", .fromPrefix = "route.adat.", .count = 8, .to = "quantum",
                      .toFirst = std::format("ADAT {}", e->value("mixerAdatFirst", 1))};
      store.links.push_back(std::move(link));
    }
  } catch (const std::exception& e) {
    return std::unexpected(Error{Error::Code::InvalidArgument, std::format("layout: {}", e.what())});
  }
  return store;
}

std::expected<void, Error> LayoutStore::save(const std::filesystem::path& file) const {
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  const auto tmp = std::filesystem::path(file).concat(".tmp");
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return std::unexpected(Error{Error::Code::Io, std::format("cannot write {}", tmp.string())});
    out << toJson();
  }
  std::filesystem::rename(tmp, file, ec);  // atomic replace
  if (ec) return std::unexpected(Error{Error::Code::Io, std::format("cannot replace {}: {}", file.string(), ec.message())});
  return {};
}

std::expected<LayoutStore, Error> LayoutStore::load(const std::filesystem::path& file) {
  std::ifstream in(file);
  if (!in) return LayoutStore{};
  std::stringstream ss;
  ss << in.rdbuf();
  return fromJson(ss.str());
}

}  // namespace tormix::surface
