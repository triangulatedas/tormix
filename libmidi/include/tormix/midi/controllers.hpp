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
#include <map>
#include <set>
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
  int lightIndex = 0; // "rgb": the pad's number in the colour message (0-based)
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
  // How lights are set: a "cc" light's values, and the "rgb" colour message with {pad} {r} {g}
  // {b} for hex bytes (0-127 each), e.g. "F0 47 47 4A 65 00 04 {pad} {r} {g} {b} F7".
  int ccOff = 0, ccDim = 1, ccOn = 2;
  std::string rgbSysex;
  // Its screen, if Tormix can draw on it: "mpc" (the MPC Studio Mk2's 160 x 80, see screen.hpp).
  std::string screen;
  // Pad banks, if it has them (the MPC's Pad Bank A/E..D/H): its pads, the bank buttons, the
  // button that reaches the second half of the banks (Shift: E-H), and per bank the note each
  // pad plays (bank A: what the pads send).
  struct PadBanks {
    std::vector<std::string> pads, buttons;
    std::string shift;
    std::vector<std::vector<int>> notes;
    bool operator==(const PadBanks&) const = default;
  };
  std::optional<PadBanks> padBanks;
  // A knob that browses the selected track's sounds (relative: 1-63 up, 65-127 down) and its
  // push that loads the one turned to, like a keyboard's jog wheel. Control names; "" none.
  std::string soundTurn, soundPush;
  // Commands it suggests for its controls: control name -> command id, optionally held with
  // another control ("Shift").
  struct Suggestion {
    std::string control, command, with;
    bool operator==(const Suggestion&) const = default;
  };
  std::vector<Suggestion> suggest;
  bool operator==(const ControllerProfile&) const = default;
};

// Pad banks at work on one input (see ControllerProfile::PadBanks): the bank buttons choose a
// bank, the pads then play that bank's notes. A pad held while the bank changes lets go of the
// note it started. Pure: the engine owns one per controller.
struct PadBankInput {
  PortRef port;
  std::vector<MidiTrigger> pads, buttons;  // as messages
  std::optional<MidiTrigger> shift;
  std::vector<std::vector<int>> notes;     // [bank][pad]
  bool operator==(const PadBankInput&) const = default;
};
// From a profile, for an input that profile is for (nullopt without pad banks).
std::optional<PadBankInput> padBankInput(const ControllerProfile& p, const PortRef& in);

class PadBanker {
 public:
  void set(std::vector<PadBankInput> inputs);
  // What to do with a message: Pass (not ours), Swallow (a bank button), or Play `out` (a pad,
  // its note set to the bank's).
  enum class Result : std::uint8_t { Pass, Swallow, Play };
  Result process(const PortRef& from, const Message& m, Message& out);
  [[nodiscard]] int bank(const PortRef& port) const;  // 0 = A .. 7 = H
  [[nodiscard]] const std::vector<PadBankInput>& inputs() const { return inputs_; }

 private:
  std::vector<PadBankInput> inputs_;
  // By port (two identical controllers bank on their own).
  std::map<PortRef, int> bank_;
  std::set<PortRef> shift_;                       // ports whose Shift is held
  std::map<std::pair<PortRef, int>, int> playing_;  // (port, pad) -> the note it started
};

// How lit a control is: off, dim (it does something), on (its command is on).
enum class Light : std::uint8_t { Off, Dim, On };
// The message that sets a control's light (rgb: `rgb` 0xRRGGBB at that level; dim = a third);
// nullopt when it has none.
std::optional<Message> lightMessage(const ControllerProfile& p, const ControllerControl& c, Light level, std::uint32_t rgb);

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
