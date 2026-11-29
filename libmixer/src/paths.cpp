#include "oqm/platform/paths.hpp"

#include <cstdlib>

namespace oqm::platform {

namespace {
std::filesystem::path env(const char* name) {
  const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read once at startup
  return v && *v ? std::filesystem::path(v) : std::filesystem::path();
}
}  // namespace

std::filesystem::path prefDir() {
  std::filesystem::path base;
#if defined(_WIN32)
  base = env("APPDATA");
#elif defined(__APPLE__)
  if (auto home = env("HOME"); !home.empty()) base = home / "Library" / "Application Support";
#else
  base = env("XDG_DATA_HOME");
  if (base.empty())
    if (auto home = env("HOME"); !home.empty()) base = home / ".local" / "share";
#endif
  if (base.empty()) return std::filesystem::current_path();
  return base / "OpenQuantumMixer" / "oqm";
}

}  // namespace oqm::platform
