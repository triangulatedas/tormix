#pragma once
// The computer's sound through Tormix's mixer (Linux): an output named "Tormix" in PipeWire that
// Tormix makes the system's default while it mixes for an interface, so a browser, a player
// and every other program play into Tormix, on the interface's Play 1/2 strip (its fader sets
// their level), instead of past it straight to the interface. When Tormix lets go (it quits,
// the interface goes) the default goes back to what it was, and those programs move back with it.
//
// Elsewhere other programs' sound joins Tormix's in the driver: open() says no.

#include <optional>
#include <string>

namespace tormix::audio::computer {

// The output for the device of that name (as systemDevices() names it). One at a time: false
// while it is there for another device, or where it can't be made.
bool open(const std::string& device);
// Takes it away (if it is there for that device), the default back as it was.
void close(const std::string& device);
// The device it is there for; empty when it isn't.
[[nodiscard]] std::string device();
// It was there for that device until PipeWire went away (it restarted): open() makes it again.
[[nodiscard]] bool lost(const std::string& device);
// The default output the user had before Tormix's took its place (a PipeWire node name);
// empty when Tormix's isn't the default.
[[nodiscard]] std::string replacedDefault();
// Its volume in the system's sound settings (the volume keys) is the Play 1/2 fader's: the
// two move together (the system backend keeps them so), and only Tormix applies it.
struct Volume {
  float linear = 1.0f;  // 1 = 100 % (0 dB)
  bool mute = false;
};
void setVolume(Volume v);
// A volume the desktop set on Tormix's output since the last call (the user moved its slider).
[[nodiscard]] std::optional<Volume> takeVolumeChange();
// The interface's own volume in the system (its output's), when known: below 100 % everything
// comes out quieter than Tormix's meters say.
[[nodiscard]] std::optional<Volume> interfaceVolume();
// Its node name in PipeWire.
inline constexpr const char* kNodeName = "tormix";

}  // namespace tormix::audio::computer
