#pragma once
// Notices a DAW running on this computer (Cubase, Logic, Live ...), so the app can let go
// of the controller and pause its MIDI routing while the DAW uses the same devices.

#include <chrono>
#include <string>
#include <string_view>

namespace tormix::desktop {

class DawWatch {
 public:
  // Call every frame; it looks at the running programs every 2 seconds.
  void poll();
  // The DAW's name ("Cubase 15"), or "" when none runs.
  [[nodiscard]] const std::string& running() const { return running_; }

 private:
  std::string running_;
  std::chrono::steady_clock::time_point next_{};
};

// The DAW among the running programs, or "" (macOS, Windows, Linux; elsewhere always "").
std::string findRunningDaw();
// Whether a program name is a DAW we know ("Cubase 15", "Logic Pro X", "Live" ...).
bool isDawName(const std::string& programName);
// Linux: the DAW a program file or process name is ("ardour-8.12.0" -> "Ardour 8", "reaper" ->
// "REAPER", "BitwigStudio" -> "Bitwig Studio"), or "" when it is none.
std::string linuxDawName(std::string_view program);

}  // namespace tormix::desktop
