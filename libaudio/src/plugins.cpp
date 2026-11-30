#include "tormix/audio/plugins.hpp"

#include <algorithm>
#include <tuple>

#include <nlohmann/json.hpp>

namespace tormix::audio::plugins {

using nlohmann::json;

bool Plugin::instrument() const {
  // Sub-categories are '|'-separated: "Instrument", "Instrument|Synth", "Fx|Instrument" ...
  std::string_view rest = categories;
  while (!rest.empty()) {
    const auto bar = rest.find('|');
    if (rest.substr(0, bar) == "Instrument") return true;
    if (bar == std::string_view::npos) break;
    rest.remove_prefix(bar + 1);
  }
  return false;
}

namespace {

json pluginJson(const Plugin& p) {
  return {{"id", p.id}, {"name", p.name}, {"vendor", p.vendor}, {"version", p.version}, {"categories", p.categories},
          {"file", p.file.string()}};
}

std::vector<Plugin> pluginList(const json& list) {
  std::vector<Plugin> out;
  for (const auto& j : list) {
    Plugin p;
    p.id = j.value("id", "");
    p.name = j.value("name", "");
    p.vendor = j.value("vendor", "");
    p.version = j.value("version", "");
    p.categories = j.value("categories", "");
    p.file = j.value("file", "");
    if (!p.id.empty()) out.push_back(std::move(p));
  }
  return out;
}

}  // namespace

std::string toJson(const std::vector<Plugin>& plugins) {
  json list = json::array();
  for (const auto& p : plugins) list.push_back(pluginJson(p));
  return list.dump();
}

std::expected<std::vector<Plugin>, std::string> pluginsFromJson(std::string_view text) {
  const auto j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_array()) return std::unexpected("not a plug-in list");
  return pluginList(j);
}

std::string toJson(const Cache& cache) {
  json files = json::array();
  for (const auto& f : cache.files) {
    json list = json::array();
    for (const auto& p : f.plugins) list.push_back(pluginJson(p));
    json e{{"file", f.file.string()}, {"modified", f.modified}, {"plugins", std::move(list)}};
    if (!f.error.empty()) e["error"] = f.error;
    files.push_back(std::move(e));
  }
  return json{{"version", 1}, {"files", std::move(files)}}.dump(1);
}

std::expected<Cache, std::string> cacheFromJson(std::string_view text) {
  const auto j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::unexpected("not a plug-in cache");
  Cache cache;
  for (const auto& e : j.value("files", json::array())) {
    ScannedFile f;
    f.file = e.value("file", "");
    f.modified = e.value("modified", std::int64_t{0});
    f.plugins = pluginList(e.value("plugins", json::array()));
    f.error = e.value("error", "");
    if (!f.file.empty()) cache.files.push_back(std::move(f));
  }
  return cache;
}

std::vector<Plugin> all(const Cache& cache) {
  std::vector<Plugin> out;
  for (const auto& f : cache.files) out.insert(out.end(), f.plugins.begin(), f.plugins.end());
  std::ranges::sort(out, [](const Plugin& a, const Plugin& b) {
    return std::tie(a.vendor, a.name, a.id) < std::tie(b.vendor, b.name, b.id);
  });
  return out;
}

}  // namespace tormix::audio::plugins
