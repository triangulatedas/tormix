#include "daw_watch.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>
#include <vector>

#ifdef __APPLE__
#include <libproc.h>
#endif

namespace tormix::desktop {

namespace {

std::string lower(std::string s) {
  std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

}  // namespace

bool isDawName(const std::string& programName) {
  const std::string n = lower(programName);
  // Names start with these (Cubase and Nuendo carry a version: "Cubase 15").
  static constexpr std::array<std::string_view, 10> kPrefixes{"cubase",      "nuendo",  "logic pro", "bitwig studio",
                                                              "studio one",  "reaper",  "pro tools", "fl studio",
                                                              "reason",      "digital performer"};
  if (std::ranges::any_of(kPrefixes, [&](std::string_view p) { return n.starts_with(p); })) return true;
  return n == "live";  // Ableton Live's program is just "Live"
}

std::string findRunningDaw() {
#ifdef __APPLE__
  std::vector<pid_t> pids(4096);
  const int bytes = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
  if (bytes <= 0) return {};
  pids.resize(static_cast<std::size_t>(bytes) / sizeof(pid_t));
  std::array<char, 256> name{};
  for (const pid_t pid : pids) {
    if (pid <= 0 || proc_name(pid, name.data(), static_cast<std::uint32_t>(name.size())) <= 0) continue;
    if (std::string n = name.data(); isDawName(n)) return n;
  }
#endif
  return {};
}

void DawWatch::poll() {
  const auto now = std::chrono::steady_clock::now();
  if (now < next_) return;
  next_ = now + std::chrono::seconds(2);
  running_ = findRunningDaw();
}

}  // namespace tormix::desktop
