#pragma once
// The controller help (docs/CONTROLLERS.md, "What does a button do?"): press a control, see what it does. While
// it is open, controllers and keys only explain: the MIDI inputs are inspected, not played, and
// the computer keys are its own.

#include <functional>
#include <string>
#include <vector>

#include "tormix/surface/help.hpp"
#include "key_bindings.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

class MidiView;

class ControllerHelp {
 public:
  // What a control does, as one card shows it.
  struct Card {
    ui::Icon icon = ui::Icon::Controller;
    std::string device, control;  // "X-Touch", "RECORD"
    std::string title, text;      // what it does
    std::string other;            // with Shift
    std::vector<surface::SurfaceHelp::InView> views;  // where it differs by view: each, the open one first
    std::string keys;             // the computer key for the same ("Shift + R")
    std::string source;           // "built-in", "learned", "plays", "free" ...
  };

  explicit ControllerHelp(MidiView& midi) : midi_(midi) {}

  [[nodiscard]] bool isOpen() const { return open_; }
  void open();
  void close();
  void add(Card card);  // newest last; a fader or knob moving keeps one card that follows it
  // First thing in a frame while it is open: the keys pressed and the MIDI inputs' controls,
  // each a card. Inputs `surfacePort` claims are left out (their surface explains them).
  void readInputs(const KeyMap& keys, const std::function<bool(const std::string& port)>& surfacePort);
  void draw();

 private:
  MidiView& midi_;
  bool open_ = false, openNow_ = false;
  std::vector<Card> cards_;
  int shown_ = -1;  // the card shown (-1: the newest)
};

}  // namespace tormix::desktop
