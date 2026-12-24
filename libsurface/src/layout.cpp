#include "tormix/surface/layout.hpp"

#include <algorithm>
#include <charconv>
#include <format>

#include <nlohmann/json.hpp>

#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"

namespace tormix::surface {

const char* appViewName(AppView v) {
  switch (v) {
    case AppView::Midi: return "midi";
    case AppView::Recorder: return "recorder";
    case AppView::Mixer: break;
  }
  return "mixer";
}

std::optional<AppView> appViewFrom(std::string_view name) {
  for (const auto v : {AppView::Mixer, AppView::Midi, AppView::Recorder})
    if (name == appViewName(v)) return v;
  return std::nullopt;
}

const char* devicePageName(DevicePage p) {
  switch (p) {
    case DevicePage::Mixer: return "mixer";
    case DevicePage::Routing: return "routing";
    case DevicePage::Default: break;
  }
  return "";
}

std::optional<DevicePage> devicePageFrom(std::string_view name) {
  for (const auto p : {DevicePage::Default, DevicePage::Mixer, DevicePage::Routing})
    if (name == devicePageName(p)) return p;
  return std::nullopt;
}

namespace {
using json = nlohmann::ordered_json;  // the file keeps its fields in order
constexpr int kVersion = 1;
}  // namespace

bool DeviceLayout::isChosen(int channel) const {
  auto it = channels.find(channel);
  return it == channels.end() || it->second.visible;
}

void DeviceLayout::setVisible(int channel, bool visible) {
  auto& c = channels[channel];
  if (c.visible != visible) {
    c.visible = visible;
    // Changed while it differs from the scene: ticking a channel back undoes the change.
    const auto it = sceneChannels.find(activeScene);
    sceneModified = !activeScene.empty() && std::ranges::any_of(channels, [&](const auto& kv) {
                      return kv.second.visible != (it == sceneChannels.end() || it->second.contains(kv.first));
                    });
  }
}

std::set<int> DeviceLayout::chosenChannels(const DeviceModel& model) const {
  std::set<int> out;
  for (const auto& ch : model.inputs)
    if (isChosen(ch.number)) out.insert(ch.number);
  return out;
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

std::string DeviceLayout::mixLabelFor(const Mix& m) const {
  if (auto it = mixLabels.find(m.id); it != mixLabels.end() && !it->second.empty()) return it->second;
  return m.label;
}

void DeviceLayout::ensureDefaults(const DeviceModel& model) {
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

void DeviceLayout::sceneRecalled(const std::string& name, const DeviceModel& model) {
  const auto it = sceneChannels.find(name);
  for (const auto& ch : model.inputs) channels[ch.number].visible = it == sceneChannels.end() || it->second.contains(ch.number);
  activeScene = name;
  sceneModified = false;
}

void DeviceLayout::sceneStored(const std::string& name, const DeviceModel& model) {
  sceneChannels[name] = chosenChannels(model);
  activeScene = name;
  sceneModified = false;
}

void DeviceLayout::sceneDeleted(const std::string& name) {
  sceneChannels.erase(name);
  if (activeScene == name) {
    activeScene.clear();
    sceneModified = false;
  }
}

std::string LayoutStore::toJson() const {
  json root{{"version", kVersion}, {"devices", json::object()}};
  for (const auto& [id, d] : devices_) {
    json dev{{"mix", d.mix}, {"page", devicePageName(d.page)}, {"mergeStereo", d.mergeStereo}, {"colorStrips", d.colorStrips}, {"lastAux", d.lastAux}, {"activeRoutes", d.activeRoutes}, {"showSends", d.showSends},
             {"showReturns", d.showReturns}, {"activeScene", d.activeScene}, {"sceneModified", d.sceneModified},
             {"channels", json::object()}, {"sceneChannels", json::object()}, {"softLinks", d.softLinks}};
    for (const auto& [n, c] : d.channels) {
      json ch{{"visible", c.visible}};
      if (!c.label.empty()) ch["label"] = c.label;
      dev["channels"][std::to_string(n)] = std::move(ch);
    }
    for (const auto& [name, set] : d.sceneChannels) dev["sceneChannels"][name] = set;
    if (!d.mixLabels.empty()) dev["mixLabels"] = d.mixLabels;
    root["devices"][id] = std::move(dev);
  }
  if (!shortcuts.empty()) root["shortcuts"] = shortcuts;
  root["view"] = appViewName(view);
  root["showFps"] = showFps;
  root["keepRunning"] = keepRunning;
  if (!projectsFolder.empty()) root["projectsFolder"] = projectsFolder;
  if (!loopbackSends.empty()) {
    auto& list = root["loopbackSends"] = json::array();
    for (const auto& [device, send] : loopbackSends) list.push_back({{"device", device}, {"send", send}});
  }
  json surfaces = json::array();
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
  return platform::jsonText(root) + "\n";
}

std::expected<LayoutStore, Error> LayoutStore::fromJson(std::string_view text) {
  auto root = json::parse(text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::unexpected(Error{Error::Code::InvalidArgument, "layout is not valid JSON"});
  using platform::jsonValue;
  LayoutStore store;
  try {
    for (const auto& [id, dev] : jsonValue(root, "devices", json::object()).items()) {
      DeviceLayout d;
      d.mix = jsonValue(dev, "mix", std::string{"main"});
      d.page = devicePageFrom(jsonValue(dev, "page", std::string{})).value_or(DevicePage::Default);
      d.mergeStereo = jsonValue(dev, "mergeStereo", true);
      d.colorStrips = jsonValue(dev, "colorStrips", false);
      d.lastAux = jsonValue(dev, "lastAux", jsonValue(dev, "chosenAux", std::string{}));  // "chosenAux": older layouts
      d.activeRoutes = jsonValue(dev, "activeRoutes", std::set<std::string>{});
      d.showSends = jsonValue(dev, "showSends", false);
      d.showReturns = jsonValue(dev, "showReturns", false);
      d.activeScene = jsonValue(dev, "activeScene", std::string{});  // older layouts' views ("presets") are dropped
      d.sceneModified = jsonValue(dev, "sceneModified", false);
      d.softLinks = jsonValue(dev, "softLinks", std::set<int>{});
      for (const auto& [n, ch] : jsonValue(dev, "channels", json::object()).items()) {
        ChannelLayout c;
        c.visible = jsonValue(ch, "visible", true);
        c.label = jsonValue(ch, "label", std::string{});
        if (int number = 0; std::from_chars(n.data(), n.data() + n.size(), number).ec == std::errc{}) d.channels[number] = std::move(c);
      }
      d.mixLabels = jsonValue(dev, "mixLabels", std::map<std::string, std::string>{});
      const auto scenes = jsonValue(dev, "sceneChannels", json::object());
      for (const auto& [name, list] : scenes.items()) d.sceneChannels[name] = jsonValue(scenes, name, std::set<int>{});
      store.devices_[id] = std::move(d);
    }
    store.shortcuts = jsonValue(root, "shortcuts", std::map<std::string, std::string>{});
    store.view = appViewFrom(jsonValue(root, "view", std::string{"mixer"})).value_or(AppView::Mixer);
    store.showFps = jsonValue(root, "showFps", true);
    store.keepRunning = jsonValue(root, "keepRunning", true);
    store.projectsFolder = jsonValue(root, "projectsFolder", std::string{});
    if (auto l = root.find("loopbackSends"); l != root.end() && l->is_array())
      for (const auto& s : *l)
        if (const auto device = jsonValue(s, "device", std::string{}), send = jsonValue(s, "send", std::string{}); !device.empty() && !send.empty())
          store.loopbackSends.insert({device, send});
    if (auto c = root.find("controller"); c != root.end() && c->is_object()) {
      const ControllerSettings d;
      if (auto list = c->find("surfaces"); list != c->end() && list->is_array()) {
        for (const auto& s : *list)
          if (s.is_object() && !jsonValue(s, "unit", std::string{}).empty())
            store.controller.surfaces.push_back({jsonValue(s, "unit", std::string{}), jsonValue(s, "port", SurfaceSettings{}.port), jsonValue(s, "enabled", true)});
      } else if (const auto unit = jsonValue(*c, "unit", std::string{}); !unit.empty()) {  // before: one controller
        store.controller.surfaces.push_back({unit, jsonValue(*c, "port", SurfaceSettings{}.port), jsonValue(*c, "enabled", false)});
      }
      store.controller.releaseForDaw = jsonValue(*c, "releaseForDaw", d.releaseForDaw);
      store.controller.pauseMidiForDaw = jsonValue(*c, "pauseMidiForDaw", d.pauseMidiForDaw);
    }
    if (auto d = root.find("inUse"); d != root.end() && d->is_array())
      store.devices = jsonValue(root, "inUse", std::vector<std::string>{});
    store.focus = jsonValue(root, "focus", std::string{});
    if (auto gs = root.find("gear"); gs != root.end() && gs->is_array())
      for (const auto& g : *gs) {
        OtherGear og{jsonValue(g, "id", std::string{}), jsonValue(g, "name", std::string{}), {}};
        for (const auto& o : jsonValue(g, "outputs", json::array()))
          if (o.is_object() && jsonValue(o, "count", 0) > 0) og.outputs.push_back({jsonValue(o, "name", std::string{}), jsonValue(o, "count", 8)});
        if (!og.id.empty()) store.gear.push_back(std::move(og));
      }
    if (auto cs = root.find("calibrations"); cs != root.end() && cs->is_array())
      for (const auto& c : *cs) {
        if (!c.is_object()) continue;
        Calibration cal{.name = jsonValue(c, "name", std::string{}), .device = jsonValue(c, "device", std::string{"quantum"}),
                        .stored = jsonValue(c, "stored", std::string{})};
        for (const auto& in : jsonValue(c, "inputs", json::array()))
          if (in.is_object() && jsonValue(in, "number", 0) > 0)
            cal.inputs.push_back({jsonValue(in, "number", 0), jsonValue(in, "name", std::string{}),
                                  jsonValue(in, "values", std::map<std::string, float>{}), jsonValue(in, "target", kDefaultTargetDb)});
        for (const auto& k : jsonValue(c, "knobs", json::array()))
          if (k.is_object())
            cal.knobs.push_back({jsonValue(k, "device", std::string{}), jsonValue(k, "knob", std::string{}),
                                 std::clamp(jsonValue(k, "position", 0.5f), 0.0f, 1.0f), jsonValue(k, "input", 0)});
        for (const auto& l : jsonValue(c, "levels", json::array()))
          if (l.is_object() && !jsonValue(l, "port", std::string{}).empty())
            cal.levels.push_back({jsonValue(l, "port", std::string{}), jsonValue(l, "name", std::string{"Master Level"}),
                                  jsonValue(l, "value", 0), jsonValue(l, "max", 127), jsonValue(l, "input", 0)});
        if (!cal.name.empty()) store.calibrations.push_back(std::move(cal));
      }
    if (auto ls = root.find("links"); ls != root.end() && ls->is_array()) {
      for (const auto& l : *ls) {
        DeviceLink link;
        link.from = jsonValue(l, "from", std::string{});
        link.fromPrefix = jsonValue(l, "fromPrefix", link.fromPrefix);
        link.count = jsonValue(l, "count", link.count);
        link.to = jsonValue(l, "to", std::string{});
        link.toFirst = jsonValue(l, "toFirst", link.toFirst);
        if (!link.from.empty() && !link.to.empty() && link.count > 0) store.links.push_back(std::move(link));
      }
    } else if (auto e = root.find("expander"); e != root.end() && e->is_object() && jsonValue(*e, "enabled", true)) {
      // Older layouts: "the Scarlett is the mixer's ADAT expander" (its ADAT out 1 on the mixer's ADAT n).
      DeviceLink link{.from = "scarlett2", .fromPrefix = "route.adat.", .count = 8, .to = "quantum",
                      .toFirst = std::format("ADAT {}", jsonValue(*e, "mixerAdatFirst", 1))};
      store.links.push_back(std::move(link));
    }
  } catch (const std::exception& e) {
    return std::unexpected(Error{Error::Code::InvalidArgument, std::format("layout: {}", e.what())});
  }
  return store;
}

std::expected<void, Error> LayoutStore::save(const std::filesystem::path& file) const {
  if (auto r = platform::writeFileAtomic(file, toJson()); !r) return std::unexpected(Error{Error::Code::Io, r.error()});
  return {};
}

std::expected<LayoutStore, Error> LayoutStore::load(const std::filesystem::path& file) {
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) return LayoutStore{};
  auto text = platform::readFile(file);
  if (!text) return std::unexpected(Error{Error::Code::Io, text.error()});
  return fromJson(*text);
}

}  // namespace tormix::surface
