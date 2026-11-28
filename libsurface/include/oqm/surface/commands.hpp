#pragma once
// Surface commands that can be bound to a keyboard key (desktop) or a
// controller button (X-Touch, later).

#include <array>
#include <string_view>

namespace oqm::surface {

enum class Command {
  ToggleMainAux,  // faders switch between Main L/R and the last aux mix shown
};

struct CommandInfo {
  Command command;
  std::string_view id;          // stable id used in layout.json "shortcuts"
  std::string_view label;       // shown in the shortcuts window
  std::string_view defaultKey;  // key name; empty = unbound
};

inline constexpr std::array kCommands{
    CommandInfo{Command::ToggleMainAux, "faders.toggle", "Switch faders between Main L/R and the last aux mix", "G"},
};

}  // namespace oqm::surface
