#pragma once
// The controller help (docs/CONTROLLERS.md, "What does a button do?"): what a control on a Mackie surface does
// now, worked out by letting a copy of the surface handle the press, so the help says what
// the surface would do, and nothing happens. Pure, tested.

#include <optional>
#include <string>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/surface/commands.hpp"
#include "tormix/surface/xtouch.hpp"

namespace tormix::surface {

// A button's name as printed on an X-Touch: "RECORD", "F3", "MUTE 2", "ENCODER 5 (push)".
std::string mackieButtonName(int note);

struct SurfaceHelp {
  std::string control;  // the control's name on the unit ("RECORD", "Fader 3", "Jog wheel")
  std::string title;    // what it does, short ("Record", "Volume: Strings")
  std::string text;     // a sentence or two
  // Its other meaning with Shift ("With Shift: ARMED"; "Without Shift: ..." while Shift is
  // held), and where the meaning depends on the view, what it does in the others.
  std::string other;
  std::optional<Command> command, otherCommand;  // for the computer key that does the same
  bool free = false;  // the surface leaves it alone (a command can be learned onto it)
  // Where it does something else in another view (F1-F8, the jog wheel, ZOOM; the faders with
  // GLOBAL VIEW on): what it does in each, the view that's open first (the same as above).
  struct InView {
    std::string view;  // "Mixer", "MIDI", "Recorder"
    std::string title, text, other;
    bool current = false;
  };
  std::vector<InView> views;
};

// What message `m` from the unit would do, as `unit` stands now (its page, bank, encoder mode,
// Shift held, and the app's last snapshot). nullopt for what isn't explained on its own: a
// button let go, a fader let go.
std::optional<SurfaceHelp> explainSurface(const XTouch& unit, const midi::Message& m);

}  // namespace tormix::surface
