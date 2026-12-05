#pragma once
// The controller help (docs/CONTROLLERS.md, "What does a button do?") for MIDI inputs: what a message from a
// controller, a pedal or a keyboard would do now, by the rig and the controller profiles:
// a learned command, the pads' bank, a sound knob, the performance switch, or the tracks
// its notes reach. Nothing is played or run. Pure, tested.

#include <optional>
#include <string>
#include <vector>

#include "tormix/midi/controllers.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::midi {

struct InputHelp {
  std::string port;     // the input's port name
  std::string device;   // the controller's short name, else its port's
  std::string control;  // "Pad 3", "Play", "C4", "CC 64 · ch 1"
  enum class Kind : std::uint8_t {
    Command,      // a learned trigger: `command` (and `heldCommand` with `heldWith` held)
    Plays,        // notes or controllers that play: `tracks` (ids), `note` (-1: not a note)
    Own,          // what the controller does in Tormix by itself: `title`, `text`
    Performance,  // the performance switch: `title`, `text`
    Free,         // a named button that does nothing yet
  } kind = Kind::Plays;
  std::string command, heldCommand, heldWith;
  bool heldFirst = false;  // the held button is down: `heldCommand` is what it does now
  std::vector<std::string> tracks;
  int note = -1;
  std::string title, text;
};

// What `m` from `from` would do. `played` is what it would play (a pad's note in the current
// bank; else m), `held` whether a button triggers are held with is down there. nullopt for
// what isn't explained on its own: a key or button let go, aftertouch, clock.
std::optional<InputHelp> explainInput(const Rig& rig, const std::vector<ControllerProfile>& profiles, const PortRef& from,
                                      const Message& m, const Message& played, bool held);

}  // namespace tormix::midi
