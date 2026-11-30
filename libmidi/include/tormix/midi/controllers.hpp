#pragma once
// Controller profiles: what a MIDI controller's buttons, pads, knobs and wheels are called and
// what they send, so a learned trigger reads "MPC: Track Select" instead of "C#0 · ch 1".
// Built-in ones (libmidi/controllers/*.json) and the user's own (made with the naming
// assistant, files in the settings folder's Controllers/). Pure data, tested.
//
// A profile may also say how to light a control (a button's LED as a CC, a pad's colour as a
// SysEx template); used later for feedback.

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/rig.hpp"

namespace tormix::midi {

struct ControllerControl {
  std::string name;   // "Track Select", "Pad 1"
  std::string group;  // "Transport", "Pads" ...
  enum class Kind : std::uint8_t { Button, Pad, Knob, Encoder, Fader, Strip } kind = Kind::Button;
  MidiTrigger::Kind message = MidiTrigger::Kind::Note;
  int channel = 1;  // 1..16
  int number = 0;
  std::string light;  // "" none; "cc" (its LED: CC with the same number); "rgb" (a pad colour)
  bool operator==(const ControllerControl&) const = default;
};

struct ControllerProfile {
  std::string id;     // "akai-mpc-studio-mk2"
  std::string name;   // "MPC Studio Mk2"
  std::string shortName;  // "MPC": in front of control names
  std::string maker;
  std::vector<std::string> ports;  // port names it sends on ("MPC Studio MPC Public"); matched exactly
  std::string source;              // where the map comes from
  bool verified = false;           // checked on a unit
  bool builtIn = false;
  std::vector<ControllerControl> controls;
  bool operator==(const ControllerProfile&) const = default;
};

std::vector<ControllerProfile> builtinControllers();
std::string controllerToJson(const ControllerProfile& p);
std::expected<ControllerProfile, std::string> controllerFromJson(std::string_view text);
// The user's own profiles in `dir` (*.json), sorted by name.
std::vector<ControllerProfile> loadControllers(const std::filesystem::path& dir);
std::expected<void, std::string> saveController(const std::filesystem::path& dir, const ControllerProfile& p);

// The profile for a port: the user's own first, then the built-in ones; nullptr if none.
const ControllerProfile* controllerFor(const std::vector<ControllerProfile>& profiles, std::string_view portName);
// The control a trigger is, in the port's profile; nullptr if not named.
const ControllerControl* controlFor(const std::vector<ControllerProfile>& profiles, const MidiTrigger& t);
// "MPC: Track Select", or "" when the trigger's control has no name.
std::string controlText(const std::vector<ControllerProfile>& profiles, const MidiTrigger& t);

}  // namespace tormix::midi
