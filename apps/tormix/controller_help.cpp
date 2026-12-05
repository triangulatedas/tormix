#include "controller_help.hpp"

#include <algorithm>
#include <cfloat>
#include <format>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>  // SetKeyOwner

#include "midi_view.hpp"
#include "ui_common.hpp"

namespace tormix::desktop {

void ControllerHelp::open() {
  if (open_) return;
  open_ = openNow_ = true;
  shown_ = -1;
  midi_.setInspecting(true);
}

void ControllerHelp::close() {
  if (!open_) return;
  open_ = false;
  midi_.setInspecting(false);
}

void ControllerHelp::add(Card card) {
  // A fader or knob moving: one card that follows it.
  if (!cards_.empty() && cards_.back().device == card.device && cards_.back().control == card.control)
    cards_.pop_back();
  cards_.push_back(std::move(card));
  if (cards_.size() > 9) cards_.erase(cards_.begin());
  shown_ = -1;
}

void ControllerHelp::readInputs(const KeyMap& keys, const std::function<bool(const std::string& port)>& surfacePort) {
  // The keys are the help's while it is open: each says what it does, and nothing else sees it.
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    ImGui::SetKeyOwner(ImGuiKey_Escape, ImGuiKeyOwner_Any, ImGuiInputFlags_LockUntilRelease);
    close();
    return;
  }
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
    const auto key = static_cast<ImGuiKey>(k);
    if (!bindable(key) || !ImGui::IsKeyPressed(key, false)) continue;
    ImGui::SetKeyOwner(key, ImGuiKeyOwner_Any, ImGuiInputFlags_LockUntilRelease);
    const std::string chord = chordName(key);
    Card c{ui::Icon::Keyboard, "Computer keyboard", keyText(chord), {}, {}, {}, {}, {}, "key"};
    const auto it = std::ranges::find_if(surface::kCommands, [&](const surface::CommandInfo& i) { return keyFor(keys, i) == chord; });
    // Keys that are no command: fixed ones of the app and the recorder (recorder_lanes.cpp).
    static constexpr std::pair<const char*, std::pair<const char*, const char*>> kFixed[] = {
        {"Cmd+Comma", {"Settings", "Opens Settings."}},
        {"Cmd+Z", {"Recorder: undo", "Takes back the last recording or edit in the recorder."}},
        {"Cmd+Shift+Z", {"Recorder: redo", "Does the last undone recording or edit again."}},
        {"Cmd+E", {"Recorder: export", "Opens the reel's export (not while recording)."}},
        {"C", {"Recorder: cut at the playhead", "Cuts the selected take in two at the playhead; with none selected, every take there."}},
        {"Delete", {"Recorder: delete", "Deletes what is selected: takes, the notes in segments, or a range on a control lane."}},
        {"Backspace", {"Recorder: delete", "Deletes what is selected: takes, the notes in segments, or a range on a control lane."}},
        {"Cmd+C", {"Recorder: copy", "Copies the notes in the selected segments, or the selected clip."}},
        {"Cmd+X", {"Recorder: cut", "Copies the notes in the selected segments (or the clip) and takes them out."}},
        {"Cmd+V", {"Recorder: paste", "Pastes what was copied at the playhead, from the selected MIDI track down."}},
    };
    const auto fixed = std::ranges::find_if(kFixed, [&](const auto& f) { return chord == f.first; });
    if (it != surface::kCommands.end()) {
      c.title = std::string(it->label);
      c.text = std::string(it->description);
    } else if (fixed != std::end(kFixed)) {
      c.title = fixed->second.first;
      c.text = fixed->second.second;
    } else {
      c.title = "No command";
      c.text = "No command has this key here. Settings > Commands gives keys to commands.";
      c.source = "free";
    }
    add(std::move(c));
  }
  // The MIDI inputs (a surface's own port: the surface explains it).
  for (auto& h : midi_.takeInspected()) {
    if (surfacePort(h.port)) continue;
    Card c;
    c.icon = h.port == midi::kScreenKeyboard ? ui::Icon::Keyboard : ui::Icon::Midi;
    c.device = h.device;
    c.control = h.control;
    using K = midi::InputHelp::Kind;
    switch (h.kind) {
      case K::Command: {
        const auto* now = surface::commandInfo(h.heldFirst ? h.heldCommand : h.command);
        const auto* other = surface::commandInfo(h.heldFirst ? h.command : h.heldCommand);
        if (now) {
          c.title = std::string(now->label);
          c.text = std::string(now->description);
          c.keys = keyText(keyFor(keys, *now));
        }
        if (other) c.other = std::format("{} {}: {}", h.heldFirst ? "Without" : "With", h.heldWith, other->label);
        c.source = "learned";
        break;
      }
      case K::Plays: {
        std::string names;
        for (const auto& t : h.tracks) names += (names.empty() ? "" : ", ") + midi_.trackName(t);
        const std::string what = h.note >= 0 ? std::format("Note {}", midi::noteName(h.note)) : std::string("It");
        c.title = names.empty() ? std::string("Plays nothing now") : std::format("Plays {}", names);
        c.text = names.empty() ? std::format("{} reaches no track: none takes it from this input (its key range, channel or input).", what)
                               : std::format("{} goes to {}, as the tracks take this input now (key ranges, layers, transpose).", what, names);
        c.source = "plays";
        break;
      }
      case K::Own:
      case K::Performance:
        c.title = h.title;
        c.text = h.text;
        c.source = h.kind == K::Own ? "the controller's" : "performance switch";
        break;
      case K::Free:
        c.title = h.title;
        c.text = h.text;
        c.source = "free";
        break;
    }
    add(std::move(c));
  }
}

void ControllerHelp::draw() {
  if (!open_ && !ImGui::IsPopupOpen("###ctlhelp")) return;
  if (std::exchange(openNow_, false)) ImGui::OpenPopup("###ctlhelp");
  constexpr float kWidth = 560.0f;
  ImGui::SetNextWindowSizeConstraints(ImVec2(kWidth, 0), ImVec2(kWidth, FLT_MAX));
  bool open = true;
  if (!ImGui::BeginPopupModal("What does it do?###ctlhelp", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
    close();
    return;
  }
  if (!open || !open_) {
    close();
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  auto* dl = ImGui::GetWindowDrawList();
  const float wrap = kWidth - 2 * ImGui::GetStyle().WindowPadding.x;
  auto colored = [](ImU32 c, const std::string& t) {
    ImGui::PushStyleColor(ImGuiCol_Text, c);
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
  };
  ImGui::Spacing();
  if (cards_.empty()) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(wrap, 56));
    ui::drawIcon(dl, ui::Icon::Controller, ImVec2(at.x + wrap * 0.5f, at.y + 26), 40, theme::kBrandElectric);
    colored(theme::kText, "Press a button, pad, key, fader or pedal on any controller, or a key on the computer keyboard.");
    colored(theme::kTextMuted, "It only shows what it does: nothing plays, records or changes while this is open.");
  } else {
    const auto shown = shown_ >= 0 && shown_ < static_cast<int>(cards_.size()) ? static_cast<std::size_t>(shown_)
                                                                                           : cards_.size() - 1;
    const auto& c = cards_[shown];
    // Where: the icon, the controller and the control; where the meaning comes from on the right.
    const float h = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(h, h));
    ui::drawIcon(dl, c.icon, ImVec2(at.x + h * 0.5f, at.y + h * 0.5f), h * 0.8f, theme::kBrandElectric);
    ImGui::SameLine(0, 6);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s  ·", c.device.c_str());
    ImGui::SameLine(0, 6);
    ImGui::TextUnformatted(c.control.c_str());
    if (!c.source.empty()) {
      const float tw = ImGui::CalcTextSize(c.source.c_str()).x;
      ImGui::SameLine(wrap - tw + ImGui::GetStyle().WindowPadding.x);
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(c.source == "free" ? theme::kStateWarning : theme::kTextCaption), "%s", c.source.c_str());
    }
    ImGui::Spacing();
    // What it does (in the open view, when the views differ).
    for (const auto& v : c.views)
      if (v.current) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "In the %s (open now):", v.view.c_str());
    ImGui::SetWindowFontScale(1.25f);
    colored(c.source == "free" ? theme::kTextMuted : theme::kText, c.title);
    ImGui::SetWindowFontScale(1.0f);
    if (!c.text.empty()) colored(theme::kTextMuted, c.text);
    if (!c.other.empty()) {
      ImGui::Spacing();
      colored(theme::kBrandElectric, c.other);
    }
    // It does something else in the other views: each of them below, smaller.
    if (c.views.size() > 1) {
      ImGui::Spacing();
      ImGui::Separator();
      for (const auto& v : c.views) {
        if (v.current) continue;
        ImGui::Spacing();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "In the %s:", v.view.c_str());
        ImGui::SameLine(0, 6);
        ImGui::PushTextWrapPos(wrap + ImGui::GetStyle().WindowPadding.x);
        ImGui::TextUnformatted(v.title.c_str());
        ImGui::PopTextWrapPos();
        if (!v.text.empty()) colored(theme::kTextMuted, v.text);
        if (!v.other.empty()) colored(theme::kBrandElectric, v.other);
      }
    }
    if (!c.keys.empty()) {
      ImGui::Spacing();
      const ImVec2 k = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(h, h));
      ui::drawIcon(dl, ui::Icon::Keyboard, ImVec2(k.x + h * 0.5f, k.y + h * 0.5f), h * 0.7f, theme::kTextMuted);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("The same on the computer keyboard");
      ImGui::SameLine(0, 6);
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s", keyboardText(c.keys).c_str());
    }
    // Earlier: the presses before, newest first; one clicked shows again.
    if (cards_.size() > 1) {
      ImGui::Spacing();
      ImGui::Separator();
      float x = 0;
      for (int i = static_cast<int>(cards_.size()) - 1; i >= 0; --i) {
        if (static_cast<std::size_t>(i) == shown) continue;
        const auto& e = cards_[static_cast<std::size_t>(i)];
        const std::string label = std::format("{} · {}", e.device, e.control);
        const float w = ImGui::CalcTextSize(label.c_str()).x + 2 * ImGui::GetStyle().FramePadding.x;
        if (x > 0 && x + w > wrap) x = 0;
        else if (x > 0) ImGui::SameLine(0, 6);
        ImGui::PushID(i);
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, ImVec2(ImGui::CalcTextSize(label.c_str()).x, 0)))
          shown_ = i;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.title.c_str());
        ImGui::PopID();
        x += w + 6;
      }
    }
  }
  ImGui::Spacing();
  ImGui::EndPopup();
}

}  // namespace tormix::desktop
