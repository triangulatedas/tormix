#include "daw_watch.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <string_view>
#include <vector>

#include "tormix/platform/text.hpp"

#if defined(__APPLE__)
#include <libproc.h>
#elif defined(_WIN32) || defined(__linux__)
#include "tormix/platform/processes.hpp"
#endif
#include <cctype>

namespace tormix::desktop {

bool isDawName(const std::string& programName) {
  const std::string n = platform::lower(programName);
  // Names start with these (Cubase and Nuendo carry a version: "Cubase 15").
  // Windows program files: "Cubase15", "ProTools", "FL64", "Ableton Live 12 Suite".
  static constexpr std::array<std::string_view, 11> kPrefixes{
      "cubase",    "nuendo",   "logic pro", "bitwig studio",     "studio one",  "reaper",
      "pro tools", "protools", "fl studio", "digital performer", "ableton live"};
  if (std::ranges::any_of(kPrefixes, [&](std::string_view p) { return n.starts_with(p); })) return true;
  // Whole words only: Ableton Live's program on the Mac is just "Live"; "Reason" but not
  // ReasonLabs (an antivirus on Windows).
  return n == "live" || n == "fl64" || n == "reason" || n.starts_with("reason ");
}

std::string linuxDawName(std::string_view program) {
  const std::string n = platform::lower(program);
  // The program's name, then the major version where its file carries one: "ardour-8.12.0",
  // "ardour8" and "mixbus10" keep it ("Ardour 8"), Waveform's "Waveform13" too.
  struct Daw {
    std::string_view prefix, shown;
    bool version;  // a major version follows the prefix (digits, maybe after '-')
  };
  static constexpr std::array<Daw, 12> kDaws{{
      {"ardour", "Ardour", true},       {"mixbus", "Mixbus", true},         {"bitwigstudio", "Bitwig Studio", false},
      {"bitwig-studio", "Bitwig Studio", false}, {"reaper", "REAPER", false}, {"qtractor", "Qtractor", false},
      {"rosegarden", "Rosegarden", false}, {"lmms", "LMMS", false},        {"zrythm", "Zrythm", false},
      {"renoise", "Renoise", false},    {"waveform", "Waveform", true},     {"tracktion", "Tracktion", true},
  }};
  for (const auto& d : kDaws) {
    if (!n.starts_with(d.prefix)) continue;
    std::string_view rest = std::string_view(n).substr(d.prefix.size());
    if (!d.version) return std::string(d.shown);
    if (rest.starts_with('-')) rest.remove_prefix(1);
    std::size_t digits = 0;
    while (digits < rest.size() && std::isdigit(static_cast<unsigned char>(rest[digits]))) ++digits;
    return digits > 0 ? std::format("{} {}", d.shown, rest.substr(0, digits)) : std::string(d.shown);
  }
  // MusE, but not MuseScore: "muse" alone or with its version ("muse4").
  if (n.starts_with("muse") && std::ranges::all_of(n.substr(4), [](unsigned char c) { return std::isdigit(c); }))
    return "MusE";
  return {};
}

std::string findRunningDaw() {
#ifdef __APPLE__
  std::vector<pid_t> pids(4096);
  // Takes the buffer's size in bytes but returns how many pids it wrote.
  const int count = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
  if (count <= 0) return {};
  pids.resize(std::min(pids.size(), static_cast<std::size_t>(count)));
  std::array<char, 256> name{};
  for (const pid_t pid : pids) {
    if (pid <= 0 || proc_name(pid, name.data(), static_cast<std::uint32_t>(name.size())) <= 0) continue;
    if (std::string n = name.data(); isDawName(n)) return n;
  }
#elif defined(_WIN32)
  for (const auto& p : platform::listProcesses()) {
    std::string n = p.name;
    if (n.size() > 4 && platform::equalsNoCase(std::string_view(n).substr(n.size() - 4), ".exe")) n.resize(n.size() - 4);
    if (!isDawName(n)) continue;
    // "Cubase15.exe" -> "Cubase 15", as the Mac names it (but FL Studio's "FL64" stays).
    std::size_t digits = n.size();
    while (digits > 0 && std::isdigit(static_cast<unsigned char>(n[digits - 1]))) --digits;
    if (digits > 0 && digits < n.size() && std::isalpha(static_cast<unsigned char>(n[digits - 1])) &&
        !platform::equalsNoCase(n, "fl64"))
      n.insert(digits, " ");
    return n;
  }
#elif defined(__linux__)
  // Its process name (15 letters at most) or its program file: Ardour's script starts
  // "ardour-8.12.0", Bitwig's launcher "BitwigStudio".
  for (const auto& p : platform::listProcesses()) {
    if (auto shown = linuxDawName(p.name); !shown.empty()) return shown;
    if (const auto file = std::filesystem::path(p.path).filename().string(); !file.empty())
      if (auto shown = linuxDawName(file); !shown.empty()) return shown;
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
