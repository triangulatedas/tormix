#pragma once
// Surface commands that can be bound to a keyboard key (desktop) or a
// controller button (X-Touch, later). Each surface decides what "the strip"
// means: the strip under the mouse on the desktop, the selected strip on a
// controller.

#include <array>
#include <string_view>

namespace oqm::surface {

enum class Command {
  FlipStripToChosen,  // one strip's fader controls its send to the chosen aux (toggle)
  FlipAllToChosen,    // all strips and the mix fader show the chosen aux (toggle)
};

struct CommandInfo {
  Command command;
  std::string_view id;          // stable id used in layout.json "shortcuts"
  std::string_view label;       // shown in the shortcuts window
  std::string_view defaultKey;  // key name; empty = unbound
};

inline constexpr std::array kCommands{
    CommandInfo{Command::FlipStripToChosen, "flip.strip", "Flip strip under mouse to chosen aux", "F"},
    CommandInfo{Command::FlipAllToChosen, "flip.all", "Flip all strips to chosen aux", "G"},
};

}  // namespace oqm::surface
