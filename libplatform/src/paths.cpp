#include "tormix/platform/paths.hpp"

#include <cstdlib>
#include <system_error>

namespace tormix::platform {

namespace {

std::filesystem::path env(const char* name) {
  const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read once at startup
  return v && *v ? std::filesystem::path(v) : std::filesystem::path();
}

}  // namespace

std::filesystem::path appDataDir() {
  std::filesystem::path base;
#if defined(_WIN32)
  base = env("APPDATA");
#elif defined(__APPLE__)
  if (auto home = homeDir(); !home.empty()) base = home / "Library" / "Application Support";
#else
  base = env("XDG_DATA_HOME");
  if (base.empty())
    if (auto home = homeDir(); !home.empty()) base = home / ".local" / "share";
#endif
  return base;
}

std::filesystem::path configHome() {
#if defined(__linux__)
  if (auto c = env("XDG_CONFIG_HOME"); c.is_absolute()) return c;
  if (auto home = homeDir(); !home.empty()) return home / ".config";
#endif
  return {};
}

std::filesystem::path runtimeDir() {
#if defined(__linux__)
  if (auto r = env("XDG_RUNTIME_DIR"); r.is_absolute()) return r;
#endif
  return {};
}

std::filesystem::path homeDir() {
#if defined(_WIN32)
  return env("USERPROFILE");
#else
  return env("HOME");
#endif
}

std::string tildePath(const std::filesystem::path& path) {
  const auto text = path.string();
  const auto home = homeDir().string();
  if (home.empty() || !text.starts_with(home)) return text;
  if (text.size() > home.size() && text[home.size()] != '/' && text[home.size()] != '\\') return text;
  return "~" + text.substr(home.size());
}

std::filesystem::path prefDir() {
  const auto base = appDataDir();
  return base.empty() ? std::filesystem::current_path() : base / "Tormix";
}

std::filesystem::path legacyPrefDir() {
  const auto base = appDataDir();
  return base.empty() ? std::filesystem::path{} : base / "OpenQuantumMixer" / "oqm";
}

int migratePrefs(const std::filesystem::path& from, const std::filesystem::path& to, std::string* error) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (from.empty() || fs::exists(to, ec) || !fs::is_directory(from, ec)) return 0;
  fs::create_directories(to, ec);
  if (ec) {
    if (error) *error = "cannot create " + to.string() + ": " + ec.message();
    return 0;
  }
  int copied = 0;
  for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    const auto rel = fs::relative(it->path(), from, ec);
    if (ec) break;
    if (it->is_directory(ec)) {
      fs::create_directories(to / rel, ec);
    } else if (it->is_regular_file(ec) && fs::copy_file(it->path(), to / rel, fs::copy_options::skip_existing, ec)) {
      ++copied;
    }
    if (ec) break;
  }
  if (ec && error) *error = "copying settings from " + from.string() + ": " + ec.message();
  return copied;
}

}  // namespace tormix::platform
