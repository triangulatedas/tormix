#pragma once
// The computer keys bound to commands: their names as stored ("Cmd+Opt+L"), as shown
// ("Cmd + Opt + L"), and the commands whose keys are pressed in a frame.

#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "tormix/surface/commands.hpp"
#include "tormix/surface/layout.hpp"

namespace tormix::desktop {

using KeyMap = decltype(surface::LayoutStore::shortcuts);  // command id -> key name; missing = its default

// The key bound to a command: the user's, else its default; "" = none.
[[nodiscard]] std::string keyFor(const KeyMap& keys, const surface::CommandInfo& info);
// A key as the tables show it: "Page Up", "Up", "Cmd + Opt + L".
[[nodiscard]] std::string keyText(std::string name);
// The key bound to a command, as shown; "" = none bound, or no command.
[[nodiscard]] std::string keyTextFor(const KeyMap& keys, std::optional<surface::Command> c);
// A key as said to the user, so it can't be taken for a controller's button: "computer keyboard F3";
// on a Mac an F key adds "(hold fn)", since the Mac takes F1-F12 for itself unless fn is held.
[[nodiscard]] std::string keyboardText(const std::string& shown);
// Keys that can be bound: keyboard keys only (no mouse buttons, gamepad or bare modifiers), not Esc.
[[nodiscard]] bool bindable(ImGuiKey k);
// The keys marked Cmd and Ctrl, held now. On the Mac ImGui swaps them (io.KeyCtrl is the
// Cmd key, so its own Ctrl shortcuts are Cmd ones); these name the keys as printed on them.
[[nodiscard]] bool cmdHeld();
[[nodiscard]] bool ctrlHeld();
// `key` with the modifiers held now, named as stored ("Cmd+Shift+R").
[[nodiscard]] std::string chordName(ImGuiKey key);

// The commands whose keys were pressed this frame, with exactly their modifiers held.
class KeyBindings {
 public:
  [[nodiscard]] std::vector<surface::Command> pressed(const KeyMap& keys);

 private:
  // The bound keys parsed once: again when the bindings change, not every frame.
  struct Chord {
    surface::Command command;
    ImGuiKey key = ImGuiKey_None;
    bool cmd = false, ctrl = false, opt = false, shift = false;
  };
  std::vector<Chord> chords_;
  std::optional<KeyMap> chordsFrom_;  // the bindings chords_ was parsed from
};

}  // namespace tormix::desktop
