#pragma once
// Surface commands that can be bound to a keyboard key (desktop) or a
// controller button (X-Touch, later).

#include <array>
#include <string_view>

namespace tormix::surface {

enum class Command {
  ToggleMainAux,  // faders switch between Main L/R and the last aux mix shown
  ToggleView,     // desktop: switch between the mixer and the MIDI view
  MidiPanic,      // all notes and sound off on the MIDI tracks' outputs
  PerformancePrev,  // MIDI: previous performance in the setlist
  PerformanceNext,  // MIDI: next performance
  PerformanceSave,  // MIDI: update the current performance with the changes made
};

struct CommandInfo {
  Command command;
  std::string_view id;          // stable id used in layout.json "shortcuts"
  std::string_view label;       // shown in the shortcuts window
  std::string_view defaultKey;  // key name; empty = unbound
};

inline constexpr std::array kCommands{
    CommandInfo{Command::ToggleMainAux, "faders.toggle", "Switch faders between Main L/R and the last aux mix", "G"},
    CommandInfo{Command::ToggleView, "view.toggle", "Switch between the Mixer and the MIDI view", "V"},
    CommandInfo{Command::MidiPanic, "midi.panic", "MIDI panic: all notes and sound off on the MIDI tracks' outputs", ""},
    CommandInfo{Command::PerformancePrev, "performance.prev", "Previous performance", ""},
    CommandInfo{Command::PerformanceNext, "performance.next", "Next performance", ""},
    CommandInfo{Command::PerformanceSave, "performance.save", "Save the changes to the current performance", ""},
};

}  // namespace tormix::surface
