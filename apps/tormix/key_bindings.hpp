#pragma once
// The computer keys bound to commands: their names as stored ("Cmd+Opt+L"), as shown
// ("Cmd + Opt + L"), and the commands whose keys are pressed in a frame.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "tormix/surface/commands.hpp"
#include "tormix/surface/layout.hpp"

namespace tormix::desktop {

using KeyMap = decltype(surface::LayoutStore::shortcuts);  // command id -> key name; missing = its default

// The key bound to a command: the user's, else its default; "" = none.
[[nodiscard]] std::string keyFor(const KeyMap& keys, const surface::CommandInfo& info);
// Stored names are the Mac's ("Cmd+S"); off the Mac Cmd is shown and pressed as Ctrl, Opt as
// Alt, and the Mac's own Ctrl ("Mac Ctrl") has no key, so a binding with it doesn't fire.
// A key as the tables show it: "Page Up", "Up", "Cmd + Opt + L" ("Ctrl + Alt + L" off the Mac).
[[nodiscard]] std::string keyText(std::string name);
// A fixed key as a menu shows it next to an item: "Cmd+C" ("Ctrl+C" off the Mac).
[[nodiscard]] std::string menuKey(std::string_view stored);
// A text that names keys the Mac's way ("Cmd-click", "Cmd+Z"), with this system's names:
// off the Mac every "Cmd" is "Ctrl".
[[nodiscard]] std::string forKeyboard(std::string_view text);
// The key bound to a command, as shown; "" = none bound, or no command.
[[nodiscard]] std::string keyTextFor(const KeyMap& keys, std::optional<surface::Command> c);
// A key as said to the user, so it can't be taken for a controller's button: "computer keyboard F3";
// on a Mac an F key adds "(hold fn)", since the Mac takes F1-F12 for itself unless fn is held.
[[nodiscard]] std::string keyboardText(const std::string& shown);
// Keys that can be bound: keyboard keys only (no mouse buttons, gamepad or bare modifiers), not Esc.
[[nodiscard]] bool bindable(ImGuiKey k);
// The keys stored as Cmd and Ctrl, held now: on the Mac the keys printed so; elsewhere Cmd is
// the Ctrl key and Ctrl is never held.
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
