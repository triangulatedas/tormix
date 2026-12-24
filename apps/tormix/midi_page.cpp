// The MIDI page: its toolbar (performances among it), the track strips and the shared
// keyboard with each track's key range. MidiView's drawing; its state is in midi_view.cpp.
#include "midi_view.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include <imgui.h>

#include "key_bindings.hpp"
#include "midi_view_ui.hpp"

namespace tormix::desktop {

using namespace midiui;

namespace {

constexpr float kTrackWidth = theme::kSizeStripTrack;
constexpr ImU32 kSurfaceMark = theme::kSurfaceMark;  // strips that are on the X-Touch
constexpr ImU32 kOnColor = theme::kStateOn;
constexpr ImU32 kPanicColor = theme::kStatePanic;

}  // namespace

void MidiView::drawToolbar(Toolbar& tb) {
  const float iw = ui::iconSegmentWidth();
  tb.beginGroup("", iw);
  if (ui::iconSegment("##add", ui::Icon::Plus, false, kNeutralOn, ui::Seg::Only)) addTrack();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add track\nA new MIDI track: from All MIDI In to a sound module");
  tb.endGroup();

  tb.beginGroup("", iw * 2 + 1);
  {
    using Mode = midi::Rig::PlayMode;
    if (ui::iconSegment("##all", ui::Icon::AllTracks, rig_.playMode == Mode::All, kNeutralOn, ui::Seg::First) &&
        rig_.playMode != Mode::All) {
      rig_.playMode = Mode::All;
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Play: all tracks\nEvery track that hears a note plays it: your splits and layers as set up");
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##sel", ui::Icon::OneTrack, rig_.playMode == Mode::Selected, kNeutralOn, ui::Seg::Last) &&
        rig_.playMode != Mode::Selected) {
      rig_.playMode = Mode::Selected;
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", forKeyboard("Play: selected track\nOnly the selected track plays (click a strip to switch).\nCmd-click strips to layer several; the lock keeps one playing.").c_str());
  }
  tb.endGroup();

  drawPerformances(tb);

  tb.beginGroup("", iw * 3 + 2);
  if (ui::iconSegment("##kbd", ui::Icon::Keyboard, showKeyboard_, kNeutralOn, ui::Seg::First)) toggleKeyboard();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keyboard\nShow or hide the keyboard with each track's key range");
  ImGui::SameLine(0, 1);
  if (ui::iconSegment("##rack", ui::Icon::Rack, showRack_, kNeutralOn, ui::Seg::Middle)) {
    showRack_ = !showRack_;
    saveUiPrefs();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Instruments rack\nShow or hide your software instruments (VST3), stacked on the right");
  ImGui::SameLine(0, 1);
  if (ui::iconSegment("##ports", ui::Icon::Gear, false, kNeutralOn, ui::Seg::Last) && openSettings) openSettings(SettingsPage::Midi);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("MIDI ports\nWhich inputs make up All MIDI In, and the names of your ports");
  tb.endGroup();

  tb.beginGroup("", iw);
  if (ui::iconSegment("##panic", ui::Icon::Panic, true, kPanicColor, ui::Seg::Only)) panic();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Panic: all notes off\nStuck notes? Sends All Notes Off and All Sound Off on every channel\nof the outputs your tracks use");
  tb.endGroup();

  tb.beginGroup("", 0);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", rigFile_.stem().string().c_str());
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rig, saved automatically to\n%s", rigFile_.string().c_str());
  tb.endGroup();
}

void MidiView::drawPerformances(Toolbar& tb) {
  auto& perfs = rig_.performances;
  const int cur = rig_.currentPerformance;
  const bool modified = rig_.performanceModified();
  const float iw = ui::iconSegmentWidth();
  const float nameW = std::round(ImGui::GetFrameHeight() * 7.0f);
  tb.beginGroup("", iw * 2 + nameW + 2);

  // Previous
  ImGui::BeginDisabled(cur <= 0);
  if (ui::iconSegment("##prevperf", ui::Icon::Prev, false, kNeutralOn, ui::Seg::First)) requestRecall(static_cast<std::size_t>(cur - 1));
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Previous performance");
  ImGui::SameLine(0, 1);

  // Name: opens the list and the actions.
  {
    const std::string name = cur < 0 ? (perfs.empty() ? std::string("Save performance...") : std::string("No performance"))
                                     : std::format("{}  {}{}", cur + 1, perfs[static_cast<std::size_t>(cur)].name, modified ? " *" : "");
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 size(nameW, ImGui::GetFrameHeight());
    if (ImGui::InvisibleButton("##perfname", size)) {
      if (perfs.empty()) {
        nameEditMode_ = NameEdit::SaveNew;
        perfName_.fill('\0');
      } else {
        ImGui::OpenPopup("##perfs");
      }
    }
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y),
                      ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
    const std::string shown = fitText(name, size.x - 12);
    const float ty = p.y + (size.y - ImGui::GetTextLineHeight()) * 0.5f;
    dl->AddText(ImVec2(p.x + 8, ty), ImGui::GetColorU32(cur < 0 ? ImGuiCol_TextDisabled : ImGuiCol_Text), shown.c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(perfs.empty() ? "Performances: save the whole MIDI setup (tracks, sounds, splits)\nunder a name, and recall it with one click"
                        : modified    ? "Performance (changed: * )\nClick for the list, Update, Save as new ..."
                                      : "Performance\nClick for the list, Save as new, Rename ...");
    Toolbar::popupBelowItem();
    if (ImGui::BeginPopup("##perfs")) {
      drawPerformanceMenu(cur, modified);
      ImGui::EndPopup();
    }
  }
  ImGui::SameLine(0, 1);

  // Next
  ImGui::BeginDisabled(cur + 1 >= static_cast<int>(perfs.size()));
  if (ui::iconSegment("##nextperf", ui::Icon::Next, false, kNeutralOn, ui::Seg::Last)) requestRecall(static_cast<std::size_t>(cur + 1));
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Next performance");
  tb.endGroup();

  drawPerformanceName();
}

// The performances' list and actions (`cur`, `modified`: as the toolbar shows them).
void MidiView::drawPerformanceMenu(int cur, bool modified) {
  auto& perfs = rig_.performances;
  for (std::size_t i = 0; i < perfs.size(); ++i)
    if (ImGui::Selectable(std::format("{}  {}##p{}", i + 1, perfs[i].name, i).c_str(), static_cast<int>(i) == cur)) requestRecall(i);
  ImGui::Separator();
  const std::string curName = cur >= 0 ? perfs[static_cast<std::size_t>(cur)].name : std::string{};
  if (ImGui::MenuItem(std::format("Update \"{}\"", curName).c_str(), nullptr, false, modified)) {
    rig_.updatePerformance();
    changed();
  }
  if (ImGui::MenuItem("Save as new performance...")) {
    nameEditMode_ = NameEdit::SaveNew;
    perfName_.fill('\0');
  }
  if (ImGui::MenuItem("Rename...", nullptr, false, cur >= 0)) {
    nameEditMode_ = NameEdit::Rename;
    copyToBuffer(perfName_, curName);
  }
  // The mixer scene it recalls too (links).
  const auto scenes = mixerScenes.names ? mixerScenes.names() : std::vector<std::string>{};
  if (cur >= 0) {
    auto& scene = perfs[static_cast<std::size_t>(cur)].scene;
    if (ImGui::BeginMenu(std::format("Mixer scene: {}", scene.empty() ? std::string("none") : scene).c_str(),
                         !scenes.empty() || !scene.empty())) {
      ImGui::TextDisabled("Loading \"%s\" recalls this scene too", curName.c_str());
      ImGui::Separator();
      if (ImGui::MenuItem("None: the mixer stays as it is", nullptr, scene.empty())) {
        scene.clear();
        changed();
      }
      for (const auto& sc : scenes)
        if (ImGui::MenuItem(sc.c_str(), nullptr, sc == scene)) {
          scene = sc;
          changed();
        }
      if (!scene.empty() && std::ranges::find(scenes, scene) == scenes.end())
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "\"%s\" is not on the mixer now", scene.c_str());
      ImGui::EndMenu();
    }
    if (ImGui::IsItemHovered() && scenes.empty() && scene.empty()) ImGui::SetTooltip("The mixer has no scenes (or hasn't answered yet)");
  }
  if (ImGui::MenuItem("Move earlier in the list", nullptr, false, cur > 0)) {
    std::swap(perfs[static_cast<std::size_t>(cur)], perfs[static_cast<std::size_t>(cur - 1)]);
    --rig_.currentPerformance;
    changed();
  }
  if (ImGui::MenuItem("Move later in the list", nullptr, false, cur >= 0 && cur + 1 < static_cast<int>(perfs.size()))) {
    std::swap(perfs[static_cast<std::size_t>(cur)], perfs[static_cast<std::size_t>(cur + 1)]);
    ++rig_.currentPerformance;
    changed();
  }
  if (ImGui::MenuItem(std::format("Delete \"{}\"", curName).c_str(), nullptr, false, cur >= 0)) {
    perfs.erase(perfs.begin() + cur);
    rig_.currentPerformance = -1;  // the tracks stay as they are
    changed();
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Switch with a pedal or controller...") && openSettings) openSettings(SettingsPage::Midi);
}

// The name dialog: save as new, rename.
void MidiView::drawPerformanceName() {
  auto& perfs = rig_.performances;
  if (nameEditMode_ != NameEdit::None && !ImGui::IsPopupOpen("Performance name")) ImGui::OpenPopup("Performance name");
  if (ImGui::BeginPopupModal("Performance name", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(260);
    const bool enter = ImGui::InputText("##pname", perfName_.data(), perfName_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string n = perfName_.data();
    ImGui::BeginDisabled(n.empty());
    if (ImGui::Button(nameEditMode_ == NameEdit::Rename ? "Rename" : "Save") || (enter && !n.empty())) {
      if (nameEditMode_ == NameEdit::Rename && rig_.currentPerformance >= 0) {
        perfs[static_cast<std::size_t>(rig_.currentPerformance)].name = n;
      } else {
        perfs.push_back(rig_.capture(n));
        rig_.currentPerformance = static_cast<int>(perfs.size()) - 1;
        status_ = std::format("Saved performance {}: {}", perfs.size(), n);
      }
      changed();
      nameEditMode_ = NameEdit::None;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      nameEditMode_ = NameEdit::None;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void MidiView::drawBody(float height) {
  // Keep a valid selection: the shown track is one of the selected ones.
  std::erase_if(rig_.selected, [&](const std::string& id) { return !rig_.track(id); });
  if (!rig_.tracks.empty() && !selectedTrack())
    selected_ = rig_.selected.empty() ? rig_.tracks.front().id : rig_.selected.front();
  if (!selected_.empty() && selectedTrack() && !std::ranges::contains(rig_.selected, selected_)) {
    rig_.selected = {selected_};
    changed();
  }
  if (showInspector_) {
    drawInspector(height);
    ImGui::SameLine();
  }
  const float kbH = showKeyboard_ ? keyboardHeight() : 0.0f;
  // The rack takes the right edge; strips and keyboard the rest.
  const float rackW = showRack_ ? std::round(ImGui::GetFrameHeight() * 13.0f) : 0.0f;
  const float mainW = ImGui::GetContentRegionAvail().x - (showRack_ ? rackW + ImGui::GetStyle().ItemSpacing.x : 0.0f);
  ImGui::BeginChild("##midimain", ImVec2(mainW, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::BeginGroup();
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::BeginChild("##midistrips", ImVec2(0, height - kbH), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_HorizontalScrollbar);
  ImGui::PopStyleColor();
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  const std::size_t count = rig_.tracks.size();
  for (std::size_t i = 0; i < count; ++i) {
    drawTrack(rig_.tracks[i], i, count, stripH);
    ImGui::SameLine();
  }
  drawAddStrip(stripH);
  ui::frameWindow();
  ImGui::EndChild();
  if (showKeyboard_) drawKeyboard(kbH - ImGui::GetStyle().ItemSpacing.y);
  ImGui::EndGroup();
  ImGui::EndChild();
  if (showRack_) {
    ImGui::SameLine();
    const auto r = soft_.drawRack(rig_, audioTarget_, rackW, height);
    if (r.remove) removeSoftInstrument(*r.remove);
    if (r.add) showAddSoft_ = true;
    if (r.changed) changed();
  }
  applyPendingOp();  // now that no strip holds a reference
  commit();
}

void MidiView::drawTrack(midi::Track& t, std::size_t index, std::size_t count, float height) {
  ImGui::PushID(t.id.c_str());
  ImGui::BeginChild("##track", ImVec2(kTrackWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;
  drawStripHeader(t, index, count, w);
  drawStripButtons(t, w);
  drawStripMix(t, w);
  drawStripOverlays(t, index);
  ImGui::EndChild();
  ImGui::PopID();
}

// Name and output, in the track colour, with the output activity light; right-click for its menu.
void MidiView::drawStripHeader(midi::Track& t, std::size_t index, std::size_t count, float w) {
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  const bool outLit = lit("track:" + t.id, engine_.trackActivity(t.id));
  dl->AddCircleFilled(ImVec2(hp.x + w - 7, hp.y + 7), 3.5f, outLit ? kLightOn : theme::kLightHeaderOff);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(t.name.empty() ? t.id : t.name, w, colors.text);
  {
    // "INTEGRA-7 ch 1", or "INTEGRA-7 · 1" when that doesn't fit the strip.
    std::string out = t.out.none() ? "no output" : rig_.sinkName(t.out);
    if (!t.out.none() && t.outChannel) {
      const std::string full = std::format("{} ch {}", out, t.outChannel);
      out = ImGui::CalcTextSize(full.c_str()).x <= w - 4 ? full : std::format("{} · {}", out, t.outChannel);
    }
    centeredText(out, w, colors.subText);
  }
  drawHeaderMenu(t, index, count);
  ImGui::Dummy(ImVec2(0, 4));

}

// On / Mute / Solo, the Record mark, and in play mode Selected the pin: small icon buttons.
void MidiView::drawStripButtons(midi::Track& t, float w) {
  const bool pinRow = rig_.playMode == midi::Rig::PlayMode::Selected;
  const bool recRow = recordMarked && toggleRecordMark;
  const int n = 3 + (pinRow ? 1 : 0) + (recRow ? 1 : 0);
  const float gap = 3.0f;
  const ImVec2 size((w - gap * static_cast<float>(n - 1)) / static_cast<float>(n), ImGui::GetFrameHeight());
  if (ui::iconToggle("##on", ui::Icon::Power, t.enabled, size, kOnColor)) {
    t.enabled = !t.enabled;
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip(t.enabled ? "Track on: click to switch it off" : "Track off: click to switch it on");
  ImGui::SameLine(0, gap);
  if (ui::iconToggle("##mute", ui::Icon::Mute, t.mute, size, kMuteColor)) {
    t.mute = !t.mute;
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip(t.mute ? "Muted: click to hear it again" : "Mute");
  ImGui::SameLine(0, gap);
  if (ui::iconToggle("##solo", ui::Icon::Solo, t.solo, size, kSoloColor)) {
    t.solo = !t.solo;
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Solo: only soloed tracks play");
  if (recRow) {
    ImGui::SameLine(0, gap);
    const bool marked = recordMarked(t.id);
    if (ui::iconToggle("##rec", ui::Icon::Record, marked, size, theme::kStateRecord)) toggleRecordMark(t.id);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(marked ? "Records when you press Record (the recorder).\nClick: no longer"
                               : "Record: click to record this track when you press Record (the recorder)");
  }
  if (pinRow) {
    ImGui::SameLine(0, gap);
    if (ui::iconToggle("##pin", t.pinned ? ui::Icon::Lock : ui::Icon::LockOpen, t.pinned, size, kOnColor)) {
      t.pinned = !t.pinned;
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(t.pinned ? "Pinned: keeps playing when you select another track.\nClick to unpin."
                                 : "Pin: keep this track playing when you select another track\n(e.g. a pad or drums under whatever you switch to)");
  }
}

// Pan and volume (only when the instrument responds to them).
void MidiView::drawStripMix(midi::Track& t, float w) {
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  const auto* profile = rig_.profile(t.profile);
  ImGui::Dummy(ImVec2(0, 4));
  Inset panel(w);
  const bool panOk = !profile || profile->panCc;
  const bool volOk = !profile || profile->volumeCc;
  {
    const float d = ImGui::GetFrameHeight() * 1.6f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    if (panOk) {
      float v = t.pan < 0 ? 0.5f : static_cast<float>(t.pan) / 127.0f;
      const std::string text = t.pan < 0 ? "Pan" : midiPanText(t.pan);
      if (ui::knob("pan", &v, d, text.c_str(), t.pan < 0 ? theme::kUnset : 0, true, 64.0f / 127.0f)) {
        t.pan = std::clamp(static_cast<int>(v * 127.0f + 0.5f), 0, 127);
        changed();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(t.pan < 0 ? "Pan (CC10): not sent yet; turn it to send" : "Pan (CC10)");
    } else {
      ImGui::Dummy(ImVec2(d, d));
    }
  }
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (volOk) {
    float v = (t.volume < 0 ? 100.0f : static_cast<float>(t.volume)) / 127.0f;
    if (ui::fader("vol", &v, ImVec2(w, faderH), t.volume < 0 ? theme::kUnset : colors.header, {},
                  100.0f / 127.0f)) {
      t.volume = std::clamp(static_cast<int>(v * 127.0f + 0.5f), 0, 127);
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(t.volume < 0 ? "Volume (CC7): not sent yet; move the fader to send it\nRight-click: options"
                                     : "Volume (CC7)\nRight-click: options");
    if (ImGui::BeginPopupContextItem("##volmenu")) {
      if (ImGui::MenuItem("Don't send volume or pan", nullptr, false, t.volume >= 0 || t.pan >= 0)) {
        t.volume = t.pan = -1;
        changed();
      }
      ImGui::EndPopup();
    }
    centeredText(t.volume < 0 ? "not sent" : std::to_string(t.volume), w);
  } else {
    ImGui::Dummy(ImVec2(w, faderH));
    centeredText("No volume", w, ImGui::GetColorU32(ImGuiCol_TextDisabled));
    if (ImGui::IsItemHovered() && profile)
      ImGui::SetTooltip("The %s doesn't respond to MIDI volume or pan (CC7/CC10).\nSet its level on the device or on its mixer channel.",
                        profile->name.c_str());
  }
  panel.end();
}

// Selecting by a click anywhere on the strip, and what is drawn over it: dimmed when it
// doesn't play, the X-Touch bar, the selection outline.
void MidiView::drawStripOverlays(const midi::Track& t, std::size_t index) {
  // Any click inside the strip (its controls too, like a DAW) selects it; Cmd-click adds it
  // to the selection. Its settings show in the left panel.
  const auto& io = ImGui::GetIO();
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const bool additive = io.KeyCtrl || io.KeySuper;
      // A plain click on a strip that is already part of a layer keeps the layer.
      if (additive || !std::ranges::contains(rig_.selected, t.id)) selectTrack(t.id, additive);
      else selected_ = t.id;
    }
    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !std::ranges::contains(rig_.selected, t.id)) selectTrack(t.id, false);
  }
  // Play mode Selected: a track that doesn't play now is dimmed.
  if (rig_.playMode == midi::Rig::PlayMode::Selected && !rig_.plays(t) && rig_.playsIgnoringSelection(t)) {
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    ImGui::GetWindowDrawList()->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), theme::kDimOverlay);
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::IsAnyItemHovered())
      ImGui::SetTooltip("%s", forKeyboard("Not playing: click to play this track, Cmd-click to add it to a layer").c_str());
  }
  // On the X-Touch: a bar across the top of the strip.
  if (std::ranges::any_of(surfaceRanges_, [&](const auto& r) {
        return static_cast<int>(index) >= r.first && static_cast<int>(index) < r.first + r.second;
      })) {
    const ImVec2 wp = ImGui::GetWindowPos();
    auto* wdl = ImGui::GetWindowDrawList();
    wdl->PushClipRect(wp, ImVec2(wp.x + ImGui::GetWindowWidth(), wp.y + 4), false);
    wdl->AddRectFilled(wp, ImVec2(wp.x + ImGui::GetWindowWidth(), wp.y + 4), kSurfaceMark);
    wdl->PopClipRect();
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + ImGui::GetWindowWidth(), wp.y + 6))) ImGui::SetTooltip("On the X-Touch");
  }
  // Selection outline, just inside the strip's edge (outside it, the strip area clips it).
  if (std::ranges::contains(rig_.selected, t.id)) {
    const bool primary = selected_ == t.id;
    const float th = primary ? 2.5f : 1.5f;
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    auto* wdl = ImGui::GetWindowDrawList();
    wdl->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), false);
    wdl->AddRect(ImVec2(wp.x + th * 0.5f, wp.y + th * 0.5f), ImVec2(wp.x + ws.x - th * 0.5f, wp.y + ws.y - th * 0.5f),
                 primary ? theme::kSelectPrimary : theme::kSelectSecondary, ImGui::GetStyle().ChildRounding, 0, th);
    wdl->PopClipRect();
  }
}

void MidiView::drawHeaderMenu(midi::Track& t, std::size_t index, std::size_t count) {
  if (ImGui::IsWindowHovered() && ImGui::GetMousePos().y < ImGui::GetWindowPos().y + headerHeight() + 4 &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    copyToBuffer(menuName_, t.name);
    ImGui::OpenPopup("##trackmenu");
  }
  if (ImGui::IsWindowHovered() && ImGui::GetMousePos().y < ImGui::GetWindowPos().y + headerHeight() + 4)
    ImGui::SetTooltip("Right-click: name, color, duplicate, move, delete");
  if (!ImGui::BeginPopup("##trackmenu")) return;
  ImGui::SetNextItemWidth(200);
  if (ImGui::InputText("Name", menuName_.data(), menuName_.size())) {
    t.name = menuName_.data();
    changed();
  }
  ImGui::Separator();
  ImGui::TextUnformatted("Color");
  std::uint32_t rgb = 0;
  if (colorPalette(parseRgb(t.color), &rgb)) {
    t.color = std::format("#{:06X}", rgb);
    changed();
  }
  ImGui::Separator();
  auto op = [&](const char* label, Op o, bool enabled) {
    if (ImGui::MenuItem(label, nullptr, false, enabled)) {
      pendingOp_ = o;
      pendingIndex_ = index;
    }
  };
  op("Duplicate", Op::Duplicate, true);
  op("Move left", Op::MoveLeft, index > 0);
  op("Move right", Op::MoveRight, index + 1 < count);
  ImGui::Separator();
  op("Delete track", Op::Delete, true);
  ImGui::EndPopup();
}

void MidiView::drawAddStrip(float height) {
  // A quiet tile with a plus, the size of a narrow strip; with no tracks yet, a line on what
  // a track is beside it.
  const ImVec2 size(64.0f, std::min(height, 160.0f));
  const ImVec2 p = ImGui::GetCursorScreenPos();
  if (ImGui::InvisibleButton("##addstrip", size)) addTrack();
  const bool hot = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), held ? theme::kControlOn : hot ? theme::kSurfaceCardHover : theme::kControlQuiet,
                    theme::kRadiusPanel);
  ui::drawIcon(dl, ui::Icon::Plus, ImVec2(p.x + size.x * 0.5f, p.y + size.y * 0.5f), 22.0f,
               hot ? theme::kText : ImGui::GetColorU32(ImGuiCol_Text, 0.7f));
  if (hot) ImGui::SetTooltip("Add a MIDI track\nFrom All MIDI In to a sound module");
  if (rig_.tracks.empty()) {
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, size.y * 0.5f - ImGui::GetTextLineHeight()));
    ImGui::TextDisabled("Play a keyboard\nthrough a sound module");
    ImGui::EndGroup();
  }
}

// ---- Shared keyboard ---------------------------------------------------------------
// 88 keys (A0..C8) with one bar per track above it showing the keys the track plays.
// Drag a bar's ends to set the key range; drag past the keyboard's end for "all keys".

namespace {

constexpr int kFirstKey = 21;   // A0
constexpr int kLastKey = 108;   // C8
constexpr float kBarRow = 15.0f;
constexpr float kKeysH = 46.0f;
constexpr int kMaxBarRows = 6;  // more tracks scroll

bool isBlack(int n) {
  const int k = n % 12;
  return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
}

int whiteIndex(int n) {  // white keys below n, from A0
  int i = 0;
  for (int k = kFirstKey; k < n; ++k)
    if (!isBlack(k)) ++i;
  return i;
}

struct KeyGeom {
  float x0, w;  // keyboard left, width
  float ww() const { return w / 52.0f; }  // 52 white keys
  // Left and right edge of a key.
  float left(int n) const {
    n = std::clamp(n, kFirstKey, kLastKey);
    const float b = x0 + static_cast<float>(whiteIndex(n)) * ww();
    return isBlack(n) ? b - ww() * 0.3f : b;
  }
  float right(int n) const {
    n = std::clamp(n, kFirstKey, kLastKey);
    return isBlack(n) ? left(n) + ww() * 0.6f : left(n) + ww();
  }
  // The key under x on the white-key row (black keys are picked on the upper part).
  int noteAt(float x, bool upper) const {
    if (x < x0) return 0;
    if (x >= x0 + w) return 127;
    if (upper)
      for (int n = kFirstKey; n <= kLastKey; ++n)
        if (isBlack(n) && x >= left(n) && x < right(n)) return n;
    const int wi = std::clamp(static_cast<int>((x - x0) / ww()), 0, 51);
    int i = 0;
    for (int n = kFirstKey; n <= kLastKey; ++n)
      if (!isBlack(n) && i++ == wi) return n;
    return kLastKey;
  }
};

}  // namespace

float MidiView::keyboardHeight() const {
  const int rows = std::clamp(static_cast<int>(rig_.tracks.size()), 1, kMaxBarRows);
  const auto& st = ImGui::GetStyle();
  return static_cast<float>(rows) * (kBarRow + st.ItemSpacing.y) + kKeysH + ImGui::GetTextLineHeightWithSpacing() +
         2 * st.WindowPadding.y + 2 * st.ItemSpacing.y;
}

void MidiView::drawKeyboard(float height) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::BeginChild("##keyboard", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
  ImGui::PopStyleColor();
  caption("KEY RANGES");
  const float pad = 4.0f;
  const KeyGeom g{ImGui::GetCursorScreenPos().x + pad, ImGui::GetContentRegionAvail().x - 2 * pad};
  const float barsH = ImGui::GetContentRegionAvail().y - kKeysH;
  drawKeyBars(g.x0, g.w, barsH);
  drawKeys(g.x0, g.w);
  ui::frameWindow();
  ImGui::EndChild();
}

// One bar per track over the keys it plays; drag its ends for the range, click to select.
void MidiView::drawKeyBars(float x0, float width, float height) {
  const KeyGeom g{x0, width};
  // Bars, one row per track (scrolls when there are many).
  ImGui::BeginChild("##bars", ImVec2(0, height), ImGuiChildFlags_None);
  auto* dl = ImGui::GetWindowDrawList();
  for (std::size_t i = 0; i < rig_.tracks.size(); ++i) {
    auto& t = rig_.tracks[i];
    ImGui::PushID(t.id.c_str());
    const ImVec2 rp = ImGui::GetCursorScreenPos();
    const float y0 = rp.y + 1, y1 = rp.y + kBarRow - 2;
    const bool plays = rig_.plays(t);
    ImU32 col = stripColors(parseRgb(t.color), kTrackFallback, false).header;
    if (!plays) col = setAlpha(col, 80);
    const float bx0 = g.left(t.lowNote), bx1 = g.right(t.highNote);
    // Faint guide for the whole row, then the bar; open ends get an arrow.
    dl->AddRectFilled(ImVec2(g.x0, y0), ImVec2(g.x0 + g.w, y1), theme::kKeybarGuide, 2.0f);
    dl->AddRectFilled(ImVec2(bx0, y0), ImVec2(bx1, y1), col, 3.0f);
    if (std::ranges::contains(rig_.selected, t.id)) dl->AddRect(ImVec2(bx0 - 1, y0 - 1), ImVec2(bx1 + 1, y1 + 1), theme::kSelectPrimary, 3.0f, 0, 1.5f);
    const float ah = (y1 - y0) * 0.5f;
    const ImU32 txt = plays ? theme::kKeybarText : theme::kKeybarTextDim;
    if (t.lowNote < kFirstKey)
      dl->AddTriangleFilled(ImVec2(bx0 - 5, y0 + ah), ImVec2(bx0, y0), ImVec2(bx0, y1), col);
    if (t.highNote > kLastKey)
      dl->AddTriangleFilled(ImVec2(bx1 + 5, y0 + ah), ImVec2(bx1, y0), ImVec2(bx1, y1), col);
    const std::string label =
        std::format("{}  {} to {}", t.name, midi::noteName(t.lowNote), midi::noteName(t.highNote));
    dl->PushClipRect(ImVec2(bx0, y0), ImVec2(bx1, y1), true);
    dl->AddText(ImVec2(bx0 + 4, y0 + (y1 - y0 - ImGui::GetFontSize()) * 0.5f), txt, label.c_str());
    dl->PopClipRect();

    // Grab handles at both ends.
    const float hw = 7.0f;
    auto handle = [&](const char* id, float x, int& note, bool low) {
      ImGui::SetCursorScreenPos(ImVec2(x - hw * 0.5f, y0));
      ImGui::InvisibleButton(id, ImVec2(hw, y1 - y0));
      if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
        ImGui::SetTooltip("%s: %s\nDrag to change; past the end of the keyboard = all keys", low ? "Lowest key" : "Highest key",
                          midi::noteName(note).c_str());
      if (ImGui::IsItemActivated() && selected_ != t.id) selectTrack(t.id, false);
      if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {  // a click alone only selects
        int n = g.noteAt(ImGui::GetIO().MousePos.x, false);
        n = low ? std::min(n, t.highNote) : std::max(n, t.lowNote);
        if (n != note) {
          note = n;
          changed();
        }
        ImGui::SetTooltip("%s", midi::noteName(note).c_str());
      }
    };
    handle("##lo", bx0, t.lowNote, true);
    handle("##hi", bx1, t.highNote, false);
    ImGui::SetCursorScreenPos(ImVec2(bx0 + hw * 0.5f, y0));
    if (bx1 - bx0 > hw) {
      ImGui::InvisibleButton("##bar", ImVec2(bx1 - bx0 - hw, y1 - y0));
      if (ImGui::IsItemClicked()) selectTrack(t.id, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper);
    }
    ImGui::SetCursorScreenPos(rp);
    ImGui::Dummy(ImVec2(g.w, kBarRow));
    ImGui::PopID();
  }
  ImGui::EndChild();
}

void MidiView::drawKeys(float x0, float width) {
  const KeyGeom g{x0, width};
  // The keys. Each key is tinted with the colours of the tracks that play it, so layers show.
  ImGui::SetCursorScreenPos(ImVec2(g.x0, ImGui::GetCursorScreenPos().y));
  const ImVec2 kp = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##keys", ImVec2(g.w, kKeysH));
  const bool hovered = ImGui::IsItemHovered();
  auto* dl = ImGui::GetWindowDrawList();
  const float ky0 = kp.y, ky1 = kp.y + kKeysH, blackH = kKeysH * 0.6f;
  auto tracksOn = [&](int n) {
    std::vector<ImU32> cols;
    for (const auto& t : rig_.tracks)
      if (rig_.plays(t) && n >= t.lowNote && n <= t.highNote)
        cols.push_back(stripColors(parseRgb(t.color), kTrackFallback, false).header);
    return cols;
  };
  auto tintStripes = [&](ImVec2 a, ImVec2 b, const std::vector<ImU32>& cols, int alpha) {
    // A thin stripe per playing track along the bottom of the key.
    const float sh = std::min(5.0f, (b.y - a.y) / 6.0f);
    for (std::size_t c = 0; c < cols.size() && c < 4; ++c) {
      const float y = b.y - static_cast<float>(c + 1) * sh;
      dl->AddRectFilled(ImVec2(a.x + 1, y), ImVec2(b.x - 1, y + sh - 1),
                        setAlpha(cols[c], static_cast<unsigned>(alpha)));
    }
  };
  for (int n = kFirstKey; n <= kLastKey; ++n) {
    if (isBlack(n)) continue;
    const ImVec2 a(g.left(n), ky0), b(g.right(n), ky1);
    dl->AddRectFilled(a, b, theme::kKeyWhite, 2.0f);
    dl->AddRect(a, b, theme::kKeyOutline, 2.0f);
    tintStripes(a, b, tracksOn(n), 255);
    if (n % 12 == 0) {
      const std::string c = midi::noteName(n);
      const float tw = ImGui::CalcTextSize(c.c_str()).x;
      if (tw < b.x - a.x + 6)
        dl->AddText(ImVec2(a.x + (b.x - a.x - tw) * 0.5f, b.y - ImGui::GetFontSize() - 7), theme::kKeyLabel,
                    c.c_str());
    }
  }
  for (int n = kFirstKey; n <= kLastKey; ++n) {
    if (!isBlack(n)) continue;
    const ImVec2 a(g.left(n), ky0), b(g.right(n), ky0 + blackH);
    dl->AddRectFilled(a, b, theme::kKeyBlack, 2.0f);
    tintStripes(a, b, tracksOn(n), 220);
  }
  // Click a key: it plays (through the tracks, like the keyboard), softer near the top of the
  // key, louder near the bottom; drag for a glissando. Shift-drag: the selected track's range.
  {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const bool onBlack = m.y < ky0 + blackH;
    const int n = std::clamp(g.noteAt(m.x, onBlack), kFirstKey, kLastKey);
    auto velocity = [&] {
      const float keyBottom = onBlack ? ky0 + blackH : ky1;
      const float f = std::clamp((m.y - ky0) / (keyBottom - ky0), 0.0f, 1.0f);
      return std::clamp(static_cast<int>(std::lround(30.0f + 97.0f * f)), 1, 127);
    };
    auto* sel = selectedTrack();
    if (ImGui::IsItemActivated()) {
      if (ImGui::GetIO().KeyShift && sel) {
        dragFrom_ = n;  // setting a range
        if (learn_.track == sel->id) learn_ = {};
      } else {
        screenNote_ = n;
        engine_.playFromScreen(midi::Message::noteOn(1, n, velocity()));
      }
    }
    if (ImGui::IsItemActive() && dragFrom_ >= 0 && sel) {
      const int lo = std::min(dragFrom_, n), hi = std::max(dragFrom_, n);
      if (lo != sel->lowNote || hi != sel->highNote) {
        sel->lowNote = lo;
        sel->highNote = hi;
        splitMode_.insert(sel->id);
        changed();
      }
    }
    if (ImGui::IsItemActive() && screenNote_ >= 0 && n != screenNote_) {  // a glissando
      engine_.playFromScreen(midi::Message::noteOff(1, screenNote_, 0));
      screenNote_ = n;
      engine_.playFromScreen(midi::Message::noteOn(1, n, velocity()));
    }
    if (ImGui::IsItemDeactivated()) {
      dragFrom_ = -1;
      if (screenNote_ >= 0) engine_.playFromScreen(midi::Message::noteOff(1, screenNote_, 0));
      screenNote_ = -1;
    }
    keyboardFrame_ = ImGui::GetFrameCount();
    if (screenNote_ >= 0) {  // the key being played, lit
      const ImVec2 a(g.left(screenNote_), ky0), b(g.right(screenNote_), isBlack(screenNote_) ? ky0 + blackH : ky1);
      dl->AddRectFilled(a, b, setAlpha(theme::kBrandElectric, 0x66), 2.0f);
    }
  }
  if (learn_.first >= kFirstKey && learn_.first <= kLastKey) {  // first key of a range being played
    const int n = learn_.first;
    const ImVec2 a(g.left(n), ky0), b(g.right(n), isBlack(n) ? ky0 + blackH : ky1);
    dl->AddRect(a, b, theme::kLearn, 2.0f, 0, 2.5f);
  }
  if (hovered && dragFrom_ < 0) {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const int n = g.noteAt(m.x, m.y < ky0 + blackH);
    std::string tip = std::format("{} (note {})\nClick to play  |  Shift-drag to set the selected track's range", midi::noteName(n), n);
    for (const auto& t : rig_.tracks)
      if (rig_.plays(t) && n >= t.lowNote && n <= t.highNote) {
        const int out = n + t.transpose;
        tip += out == n ? std::format("\n{}", t.name)
                        : (out < 0 || out > 127) ? std::format("\n{}: transposed out of range", t.name)
                                                 : std::format("\n{}: plays {}", t.name, midi::noteName(out));
      }
    ImGui::SetTooltip("%s", tip.c_str());
  }
}

}  // namespace tormix::desktop
