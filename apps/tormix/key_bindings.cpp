#include "key_bindings.hpp"

#include <cctype>
#include <map>
#include <string_view>
#include <utility>

namespace tormix::desktop {

namespace {

ImGuiKey keyFromName(std::string_view name) {
  if (name.empty()) return ImGuiKey_None;
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
    if (name == ImGui::GetKeyName(static_cast<ImGuiKey>(k))) return static_cast<ImGuiKey>(k);
  return ImGuiKey_None;
}

}  // namespace

std::string keyFor(const KeyMap& keys, const surface::CommandInfo& info) {
  if (auto it = keys.find(std::string(info.id)); it != keys.end()) return it->second;
  return std::string(info.defaultKey);
}

namespace {

// A stored modifier ("Cmd") as this system's keyboard names it.
std::string_view modifierText(std::string_view stored) {
#ifdef __APPLE__
  return stored;
#else
  if (stored == "Cmd") return "Ctrl";
  if (stored == "Opt") return "Alt";
  if (stored == "Ctrl") return "Mac Ctrl";  // not mapped here: such a key doesn't fire
  return stored;
#endif
}

}  // namespace

std::string menuKey(std::string_view stored) {
  std::string out;
  for (bool again = true; again;) {
    again = false;
    for (std::string_view p : {"Cmd+", "Ctrl+", "Opt+", "Shift+"})
      if (stored.starts_with(p)) {
        out += std::string(modifierText(p.substr(0, p.size() - 1))) + "+";
        stored.remove_prefix(p.size());
        again = true;
      }
  }
  return out + std::string(stored);
}

std::string forKeyboard(std::string_view text) {
  std::string out(text);
#ifndef __APPLE__
  for (auto at = out.find("Cmd"); at != std::string::npos; at = out.find("Cmd", at + 4)) {
    // A word of its own: not part of a longer one.
    const bool wordStart = at == 0 || !std::isalpha(static_cast<unsigned char>(out[at - 1]));
    const bool wordEnd = at + 3 == out.size() || !std::isalpha(static_cast<unsigned char>(out[at + 3]));
    if (wordStart && wordEnd) out.replace(at, 3, "Ctrl");
  }
#endif
  return out;
}

std::string keyText(std::string name) {
  std::string out;
  for (bool again = true; again;) {
    again = false;
    for (const char* prefix : {"Cmd+", "Ctrl+", "Opt+", "Shift+"})
      if (name.starts_with(prefix)) {
        const std::string_view p(prefix);
        out += std::string(modifierText(p.substr(0, p.size() - 1))) + " + ";
        name.erase(0, p.size());
        again = true;
      }
  }
  static const std::map<std::string, std::string, std::less<>> kNice{
      {"PageUp", "Page Up"}, {"PageDown", "Page Down"}, {"LeftArrow", "Left"}, {"RightArrow", "Right"}, {"UpArrow", "Up"},
      {"DownArrow", "Down"}, {"Minus", "-"},       {"Equal", "="},        {"Period", "."},     {"Comma", ","},
      {"Slash", "/"},       {"Space", "Space"},      {"LeftBracket", "["},  {"RightBracket", "]"}};
  const auto it = kNice.find(name);
  return out + (it != kNice.end() ? it->second : name);
}

std::string keyTextFor(const KeyMap& keys, std::optional<surface::Command> c) {
  if (!c) return {};
  const auto* info = surface::commandInfo(*c);
  if (!info) return {};
  const auto key = keyFor(keys, *info);
  return key.empty() ? std::string() : keyText(key);
}

std::string keyboardText(const std::string& shown) {
  if (shown.empty()) return {};
  std::string out = "computer keyboard " + shown;
#ifdef __APPLE__
  // The last part is the key itself: F1 to F12 are the Mac's own keys unless fn is held.
  const auto last = shown.rfind(' ');
  const std::string key = last == std::string::npos ? shown : shown.substr(last + 1);
  if (key.size() >= 2 && key.size() <= 3 && key[0] == 'F' && std::isdigit(static_cast<unsigned char>(key[1]))) out += " (hold fn)";
#endif
  return out;
}

bool bindable(ImGuiKey k) {
  if (k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY) return false;
  if (k >= ImGuiKey_GamepadStart && k <= ImGuiKey_GamepadRStickDown) return false;
  if (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper) return false;
  if (k >= ImGuiKey_ReservedForModCtrl && k <= ImGuiKey_ReservedForModSuper) return false;
  return k != ImGuiKey_Escape;
}

// On the Mac ImGui swaps them: io.KeyCtrl is the Cmd key there. Elsewhere Cmd is the Ctrl key,
// and the Mac's Ctrl has none (the Windows key is the system's own).
bool cmdHeld() { return ImGui::GetIO().KeyCtrl; }

bool ctrlHeld() {
#ifdef __APPLE__
  return ImGui::GetIO().KeySuper;
#else
  return false;
#endif
}

std::string chordName(ImGuiKey key) {
  const auto& io = ImGui::GetIO();
  return std::string(cmdHeld() ? "Cmd+" : "") + (ctrlHeld() ? "Ctrl+" : "") + (io.KeyAlt ? "Opt+" : "") +
         (io.KeyShift ? "Shift+" : "") + ImGui::GetKeyName(key);
}

std::vector<surface::Command> KeyBindings::pressed(const KeyMap& keys) {
  if (chordsFrom_ != keys) {
    chordsFrom_ = keys;
    chords_.clear();
    for (const auto& info : surface::kCommands) {
      // "Cmd+Opt+L": exactly those modifiers held; a plain key: none.
      std::string name = keyFor(keys, info);
      Chord c{.command = info.command};
      for (bool again = true; again;) {
        again = false;
        for (auto [prefix, flag] : {std::pair{"Cmd+", &c.cmd}, {"Ctrl+", &c.ctrl}, {"Opt+", &c.opt}, {"Shift+", &c.shift}})
          if (name.starts_with(prefix)) {
            name.erase(0, std::string_view(prefix).size());
            *flag = again = true;
          }
      }
      c.key = keyFromName(name);
      if (c.key != ImGuiKey_None) chords_.push_back(c);
    }
  }
  const auto& io = ImGui::GetIO();
  std::vector<surface::Command> out;
  for (const auto& c : chords_)
    if (c.cmd == cmdHeld() && c.ctrl == ctrlHeld() && c.opt == io.KeyAlt && c.shift == io.KeyShift &&
        ImGui::IsKeyPressed(c.key, false))
      out.push_back(c.command);
  return out;
}

}  // namespace tormix::desktop
