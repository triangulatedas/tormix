#include "tormix/audio/plugins.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"

#include <format>
#include <algorithm>
#include <cctype>
#include <tuple>

#include <nlohmann/json.hpp>

namespace tormix::audio::plugins {

using json = nlohmann::ordered_json;  // the file keeps its fields in order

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
  json j{{"id", p.id}, {"name", p.name}, {"vendor", p.vendor}, {"version", p.version}, {"categories", p.categories},
          {"file", p.file.string()}};
  if (p.windows) j["windows"] = true;
  return j;
}

std::vector<Plugin> pluginList(const json& list) {
  std::vector<Plugin> out;
  if (!list.is_array()) return out;
  for (const auto& j : list) {
    Plugin p;
    p.id = platform::jsonValue(j, "id", "");
    p.name = platform::jsonValue(j, "name", "");
    p.vendor = platform::jsonValue(j, "vendor", "");
    p.version = platform::jsonValue(j, "version", "");
    p.categories = platform::jsonValue(j, "categories", "");
    p.file = platform::jsonValue(j, "file", "");
    p.windows = platform::jsonValue(j, "windows", false);
    if (!p.id.empty()) out.push_back(std::move(p));
  }
  return out;
}

}  // namespace

std::string toJson(const std::vector<Plugin>& plugins) {
  json list = json::array();
  for (const auto& p : plugins) list.push_back(pluginJson(p));
  return platform::jsonText(list, -1);
}

namespace {
constexpr std::string_view kAnswerBegin = "<tormix-probe>", kAnswerEnd = "</tormix-probe>";
}  // namespace

std::string probeOutput(std::string_view answer) { return std::format("\n{}{}{}", kAnswerBegin, answer, kAnswerEnd); }

std::string probeAnswer(std::string_view printed) {
  const auto a = printed.rfind(kAnswerBegin);
  if (a == std::string_view::npos) return std::string(printed);
  const auto from = a + kAnswerBegin.size();
  const auto b = printed.find(kAnswerEnd, from);
  return std::string(printed.substr(from, b == std::string_view::npos ? b : b - from));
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
  return platform::jsonText(json{{"version", 1}, {"files", std::move(files)}}) + "\n";
}

std::expected<Cache, std::string> cacheFromJson(std::string_view text) {
  const auto j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::unexpected("not a plug-in cache");
  Cache cache;
  for (const auto& e : platform::jsonValue(j, "files", json::array())) {
    ScannedFile f;
    f.file = platform::jsonValue(e, "file", "");
    f.modified = platform::jsonValue(e, "modified", std::int64_t{0});
    f.plugins = pluginList(platform::jsonValue(e, "plugins", json::array()));
    f.error = platform::jsonValue(e, "error", "");
    if (!f.file.empty()) cache.files.push_back(std::move(f));
  }
  return cache;
}

bool windowsBridge(const std::filesystem::path& file) {
#if defined(__linux__)
  std::error_code ec;
  return std::filesystem::exists(file / "Contents" / "x86_64-win", ec) &&
         std::filesystem::is_directory(file / "Contents" / "x86_64-linux", ec);
#else
  (void)file;
  return false;
#endif
}

std::filesystem::path snapshot(const std::filesystem::path& file, std::string_view classId) {
  const auto id = platform::lower(std::string(classId));
  std::filesystem::path best;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(file / "Contents" / "Resources" / "Snapshots", ec)) {
    const auto name = platform::lower(e.path().filename().string());
    if (id.empty() || !name.starts_with(id) || e.path().extension() != ".png") continue;
    // The 2x one is sharper on Retina screens; otherwise the first found.
    const bool sharp = name.contains("_2.0");
    if (best.empty() || (sharp && !platform::lower(best.filename().string()).contains("_2.0"))) best = e.path();
  }
  return best;
}

std::vector<Plugin> all(const Cache& cache) {
  std::vector<Plugin> out;
  for (const auto& f : cache.files) out.insert(out.end(), f.plugins.begin(), f.plugins.end());
  std::ranges::sort(out, [](const Plugin& a, const Plugin& b) {
    return std::tie(a.vendor, a.name, a.id) < std::tie(b.vendor, b.name, b.id);
  });
  return out;
}

std::filesystem::path cacheFile() { return platform::prefDir() / "plugins.json"; }

Cache loadCache(const std::filesystem::path& file) {
  const auto text = platform::readFile(file);
  if (!text) return {};
  auto cache = cacheFromJson(*text);
  return cache ? std::move(*cache) : Cache{};
}

std::expected<void, std::string> saveCache(const Cache& cache, const std::filesystem::path& file) {
  return platform::writeFileAtomic(file, toJson(cache));
}

std::optional<Plugin> findInstrument(const Cache& cache, std::string_view name) {
  const auto list = all(cache);
  for (const auto& p : list)
    if (p.instrument() && platform::equalsNoCase(p.name, name)) return p;
  for (const auto& p : list)
    if (p.instrument() && platform::containsNoCase(p.name, name)) return p;
  return std::nullopt;
}

}  // namespace tormix::audio::plugins
