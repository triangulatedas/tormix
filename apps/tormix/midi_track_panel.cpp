// The track panel, left of the strips: the selected track's settings in cards (input, output,
// sound, keys, velocity, messages), with the patch browser and the INTEGRA-7's Studio Set
// parts. MidiView's drawing; its state is in midi_view.cpp.
#include "midi_view.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <numbers>
#include <string>
#include <tuple>

#include <imgui.h>
#include <imgui_internal.h>

#include "midi_view_ui.hpp"
#include "tormix/platform/text.hpp"

namespace tormix::desktop {

using namespace midiui;

namespace {

constexpr float kInspectorWidth = theme::kSizeInspector;

using platform::lower;

}  // namespace

void MidiView::drawInspector(float height) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::BeginChild("##inspector", ImVec2(kInspectorWidth, height), ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PopStyleColor();
  ImGui::SetWindowFontScale(settingsScale_);
  auto* it = selectedTrack();
  if (!it) {
    caption("TRACK SETTINGS");
    ImGui::TextDisabled("%s", rig_.tracks.empty() ? "Add a track to start" : "Click a track to edit it");
  } else {
    // Leave room for the scrollbar whether it shows or not: with a width that changed when
    // it appears, opening a tall section made the layout flip back and forth every frame.
    const auto& st = ImGui::GetStyle();
    // The track's own colour down the panel's left edge: which track this is, at a glance.
    {
      const auto colors = stripColors(parseRgb(it->color), kTrackFallback, false);
      const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
      // Inside the dock's frame, following it round its corners and a little along the top
      // and bottom.
      constexpr float kIn = 4.75f, kThick = 2.5f, kTail = 26.0f;
      constexpr float kPi = std::numbers::pi_v<float>;
      const float r = std::max(3.0f, theme::kRadiusPanel * 0.75f);
      const float x = wp.x + kIn, top = wp.y + kIn, bottom = wp.y + ws.y - kIn;
      auto* dl = ImGui::GetWindowDrawList();
      dl->PathArcTo(ImVec2(x + r, top + r), r, -kPi * 0.5f, -kPi, 12);
      dl->PathArcTo(ImVec2(x + r, bottom - r), r, kPi, kPi * 0.5f, 12);
      dl->PathStroke(colors.header, ImDrawFlags_None, kThick);
      // The ends thin out to nothing, straight along the border and tapering on the inside.
      const float h = kThick * 0.5f, x0 = x + r - 0.5f, x1 = x + r + kTail;
      const ImVec2 topTail[] = {ImVec2(x0, top - h), ImVec2(x1, top - h), ImVec2(x0, top + h)};
      const ImVec2 bottomTail[] = {ImVec2(x0, bottom - h), ImVec2(x1, bottom + h), ImVec2(x0, bottom + h)};
      // Antialiased, then faded out along their length too, so they end smoothly.
      const int first = dl->VtxBuffer.Size;
      dl->AddConvexPolyFilled(topTail, 3, colors.header);
      dl->AddConvexPolyFilled(bottomTail, 3, colors.header);
      for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        auto& v = dl->VtxBuffer[i];
        const float t = std::clamp((v.pos.x - x0) / (x1 - x0), 0.0f, 1.0f);
        const float fade = (1.0f - t) * (1.0f - t);
        v.col = withAlpha(v.col, fade);
      }
    }
    drawTrackSettings(*it, kInspectorWidth - 2 * st.WindowPadding.x - st.ScrollbarSize - 2 * st.ChildBorderSize);
  }
  ui::frameWindow();
  ImGui::EndChild();
}

void MidiView::drawTrackSettings(midi::Track& t, float w) {
  ImGui::PushID(t.id.c_str());
  drawTrackNameBar(t, w);  // its name (editable) on a bar in its colour
  drawInputCard(t, w);     // port or group, and channel
  drawOutputCard(t, w);    // port or software instrument, and channel
  drawSoundSection(t, w);
  drawKeysCard(t, w);      // transpose and key range
  drawVelocityCard(t, w);  // how hard you play -> how loud it sounds
  {                        // what the track passes on
    const midi::PassFilter standard;
    Card card("msg", "Messages", t.pass == standard ? "Standard" : "Custom", w, false, ui::Icon::Filter);
    if (card.open()) drawFilterList(t);
  }
  ImGui::PopID();
}

void MidiView::drawTrackNameBar(midi::Track& t, float w) {
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  const float hh = ImGui::GetFrameHeight() + 8;
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + hh), colors.header, 7.0f);
  // The track's symbol (what it plays): click to choose; shown in the recorder too.
  auto* dl = ImGui::GetWindowDrawList();
  const float is = ImGui::GetFrameHeight();
  const ImVec2 ip(hp.x + 4, hp.y + 4);
  ImGui::SetCursorScreenPos(ip);
  if (ImGui::InvisibleButton("##kind", ImVec2(is, is))) ImGui::OpenPopup("##kinds");
  {
    const bool hot = ImGui::IsItemHovered();
    if (hot) dl->AddRectFilled(ip, ImVec2(ip.x + is, ip.y + is), theme::kNamebarHover, 4.0f);
    // Chosen: its symbol. None yet: the output's icon (a 5-pin DIN socket, or a rack for a
    // software instrument), dimmed.
    const auto icon = ui::kindIcon(t.kind);
    const ImVec2 c(ip.x + is * 0.5f, ip.y + is * 0.5f);
    const bool rack = !t.out.none() && !t.out.isPort();
    if (icon) ui::drawIcon(dl, *icon, c, is * 0.9f, colors.text);
    else ui::drawIcon(dl, rack ? ui::Icon::Rack : ui::Icon::Midi, c, is * 0.9f, hot ? colors.text : colors.subText);
    if (hot) {
      std::string name = "none chosen";
      for (const auto& k : ui::instrumentKinds())
        if (k.id == t.kind) name = std::string(k.name);
      ImGui::SetTooltip("What this track plays: %s\nClick to choose its symbol (shown in the recorder too)", name.c_str());
    }
  }
  if (std::exchange(showSymbols_, false)) ImGui::OpenPopup("##kinds");
  if (ImGui::BeginPopup("##kinds")) {
    if (ui::kindGrid(t.kind)) changed();
    ImGui::EndPopup();
  }
  ImGui::SetCursorScreenPos(ImVec2(ip.x + is + 2, hp.y + 4));
  copyToBuffer(nameEdit_, t.name);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::kClear);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, theme::kNamebarHover);
  ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
  ImGui::SetNextItemWidth(w - 8 - is - 2);
  if (ImGui::InputText("##name", nameEdit_.data(), nameEdit_.size())) {
    t.name = nameEdit_.data();
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Track name: click to rename.\nRight-click the strip's header for colour, duplicate, move, delete.");
  ImGui::PopStyleColor(3);
  ImGui::SetCursorScreenPos(ImVec2(hp.x, hp.y + hh + ImGui::GetStyle().ItemSpacing.y + 2));
}

void MidiView::drawInputCard(midi::Track& t, float w) {
  const std::string label = sourceLabel(rig_, t.in);
  const bool missing = t.in.kind == midi::Source::Kind::Port && !connected(t.in.port, engine_.inputs());
  const bool noInput = t.in.kind == midi::Source::Kind::None;
  Card card("in", "Input",
            noInput ? label
                    : std::format("{}{} · {}", label, missing ? " (off)" : "",
                                  t.inChannel ? std::format("ch {}", t.inChannel) : "any channel"),
            w, true, ui::Icon::Midi, missing);
  if (card.open()) {
    const float cw = card.width();
    float rw = row("From", cw);
    ImGui::SetNextItemWidth(rw);
    if (ImGui::BeginCombo("##in", fitText(label + (missing ? " (off)" : ""), rw - 24).c_str(), ImGuiComboFlags_HeightLarge)) {
      if (ImGui::Selectable("No input", noInput)) {
        if (t.outChannel == 0) t.outChannel = midi::setupChannel(t);  // "same as input" means nothing now
        t.in = {midi::Source::Kind::None, {}, {}};
        changed();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Plays nothing from a keyboard: only sends its sound setup (e.g. an effects unit's patch)");
      ImGui::Separator();
      for (const auto& g : rig_.groups)
        if (ImGui::Selectable(g.name.c_str(), t.in.kind == midi::Source::Kind::Group && t.in.groupId == g.id)) {
          t.in = {midi::Source::Kind::Group, {}, g.id};
          changed();
        }
      ImGui::Separator();
      for (const auto& p : engine_.inputs()) {
        const auto name = rig_.displayName(midi::Direction::In, p.ref);
        const auto item = name == p.ref.label() ? name : std::format("{}   ({})", name, p.ref.label());
        if (ImGui::Selectable(item.c_str(), t.in.kind == midi::Source::Kind::Port && t.in.port == p.ref)) {
          t.in = {midi::Source::Kind::Port, p.ref, {}};
          changed();
        }
      }
      if (missing) ImGui::TextDisabled("%s (not connected)", label.c_str());
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The keyboard or controller this track listens to.\n\"All MIDI In\" = every input ticked in MIDI ports...");
    if (!noInput) {
      rw = row("Channel", cw);
      if (channelCombo("##inch", &t.inChannel, rw, "Any", "Plays whatever channel arrives")) changed();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Only listen to this MIDI channel (Any = all of them)");
    }
  }
}

void MidiView::drawOutputCard(midi::Track& t, float w) {
  const bool none = t.out.none();
  const bool soft = !t.out.isPort();
  const bool missing = !none && (soft ? !soft_.loaded(t.out.instrument) : !connected(t.out.port, engine_.outputs()));
  const std::string label = rig_.sinkName(t.out) + (missing && !soft ? " (off)" : "");
  Card card("out", "Output",
            none ? label : std::format("{} · {}", label, t.outChannel ? std::format("ch {}", t.outChannel) : "same ch"), w, true, ui::Icon::Out, missing);
  if (card.open()) {
    const float cw = card.width();
    float rw = row("To", cw);
    ImGui::SetNextItemWidth(rw);
    if (ImGui::BeginCombo("##out", fitText(label, rw - 24).c_str(), ImGuiComboFlags_HeightLarge)) {
      if (ImGui::Selectable("No output", none)) {
        t.out = {};
        changed();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sends nothing: e.g. a controller that only plays into Tormix");
      ImGui::Separator();
      for (const auto& p : engine_.outputs()) {
        const bool control = midi::isControlSurfacePort(p.ref.name);
        const auto name = rig_.displayName(midi::Direction::Out, p.ref);
        std::string item = name == p.ref.label() ? name : std::format("{}   ({})", name, p.ref.label());
        if (control) item += "  (control port)";
        if (ImGui::Selectable(item.c_str(), t.out.isPort() && t.out.port == p.ref)) {
          t.out = midi::Sink{p.ref, midi::Sink::Kind::Port, {}};
          if (const int ch = rig_.channelFor(p.ref)) t.outChannel = ch;  // the device listens there
          // Keep the instrument if it is valid for this device, else take the device's default.
          const auto valid = rig_.instrumentsFor(p.ref);
          if (!valid.empty() && std::ranges::none_of(valid, [&](const auto* v) { return v->id == t.profile; })) {
            t.profile = valid.front()->id;
            t.program = t.bankMsb = t.bankLsb = t.scene = -1;  // the old instrument's patch means nothing here
          }
          changed();
        }
      }
      if (missing && !soft) ImGui::TextDisabled("%s (not connected)", label.c_str());
      // Software instruments (VST3), and adding one.
      ImGui::Separator();
      ImGui::TextDisabled("Software instruments");
      for (const auto& si : rig_.instruments) {
        ImGui::PushID(si.id.c_str());
        if (ImGui::Selectable(si.name.c_str(), soft && t.out.instrument == si.id)) {
          if (!(soft && t.out.instrument == si.id)) {
            t.out = midi::Sink::toInstrument(si.id);
            t.outChannel = 0;
            t.profile.clear();  // its sounds are in its own window
            t.program = t.bankMsb = t.bankLsb = t.scene = -1;
            // Volume and pan are Tormix's own for an instrument (like a DAW fader): start level.
            if (t.volume < 0) t.volume = 100;
            if (t.pan < 0) t.pan = 64;
            changed();
          }
        }
        ImGui::PopID();
      }
      if (ImGui::Selectable("Add a software instrument...")) {
        showAddSoft_ = true;
        addSoftFor_ = t.id;
      }
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sound module or software instrument this track plays");
    if (soft) {
      if (auto it = std::ranges::find(rig_.instruments, t.out.instrument, &midi::SoftInstrument::id); it != rig_.instruments.end()) {
        const auto* si = &*it;
        // Where the instrument's sound goes: one pair per instrument (like a module's cable),
        // shared by every track that plays it.
        const float aw = row("Audio", cw);
        if (soft_.pairCombo("##audiopair", it->outputPair, audioTarget_, aw)) changed();
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Where %s's sound goes: a pair of the audio interface's USB channels,\n"
                            "a strip in the mixer view. Every track that plays %s shares it.",
                            si->name.c_str(), si->name.c_str());
        if (const auto why = soft_.problem(si->id); !why.empty())
          ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", why.c_str());
      }
    }
    if (!none) {
      rw = row("Channel", cw);
      if (channelCombo("##outch", &t.outChannel, rw, "Same as input", "Sends on the channel it came in on")) changed();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("The MIDI channel the sound module listens on");
    }
  }
}

void MidiView::drawKeysCard(midi::Track& t, float w) {
  const bool whole = t.lowNote == 0 && t.highNote == 127;
  const bool split = !whole || splitMode_.contains(t.id);
  std::string summary = split ? std::format("{} to {}", midi::noteName(t.lowNote), midi::noteName(t.highNote)) : "Whole keyboard";
  if (t.transpose != 0) summary = transposeText(t.transpose) + " · " + summary;
  Card card("keys", "Keys", summary, w, true, ui::Icon::Keyboard);
  if (card.open()) {
    const float cw = card.width();
    float rw = row("Transpose", cw);
    const float btn = ImGui::GetFrameHeight();
    if (ImGui::Button("-##oct", ImVec2(btn, 0)) && t.transpose > -48) {
      t.transpose = std::max(-48, t.transpose - 12);
      changed();
      status_ = std::format("{}: transpose {}", t.name.empty() ? t.id : t.name, t.transpose ? transposeText(t.transpose) : "none");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("One octave down");
    ImGui::SameLine(0, 2);
    ImGui::SetNextItemWidth(rw - btn * 2 - 4);
    const std::string tr = transposeText(t.transpose);
    if (ImGui::DragInt("##tr", &t.transpose, 0.12f, -48, 48, tr.c_str())) changed();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Shifts every note this track plays.\n- / + : one octave. Drag sideways for semitones; double-click to type.");
    ImGui::SameLine(0, 2);
    if (ImGui::Button("+##oct", ImVec2(btn, 0)) && t.transpose < 48) {
      t.transpose = std::min(48, t.transpose + 12);
      changed();
      status_ = std::format("{}: transpose {}", t.name.empty() ? t.id : t.name, t.transpose ? transposeText(t.transpose) : "none");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("One octave up");

    row("Keys played", cw);
    const bool learning = learn_.track == t.id;
    if (ui::segment("All", !split, kNeutralOn, ui::Seg::First)) {
      splitMode_.erase(t.id);
      if (learning) learn_ = {};
      if (!whole) {
        t.lowNote = 0;
        t.highNote = 127;
        changed();
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("This track plays every key");
    ImGui::SameLine(0, 1);
    if (ui::segment("Range", split, kNeutralOn, ui::Seg::Last) && !split) {
      splitMode_.insert(t.id);
      learn_ = {t.id, -1};
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("This track plays only part of the keyboard (for splits)");
    if (split) {
      const std::string text = !learning          ? std::format("{} to {}", midi::noteName(t.lowNote), midi::noteName(t.highNote))
                               : learn_.first < 0 ? std::string("Play the lowest key...")
                                                  : std::format("{}, now the highest key...", midi::noteName(learn_.first));
      if (learning) ImGui::PushStyleColor(ImGuiCol_Button, theme::kLearnButton);
      if (ImGui::Button(text.c_str(), ImVec2(cw, 0))) learn_ = learning ? KeyLearn{} : KeyLearn{t.id, -1};
      if (learning) ImGui::PopStyleColor();
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(learning ? "Click to stop" : "Click, then play the lowest and the highest key of the range");
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cw);
      ImGui::TextWrapped(showKeyboard_ ? "Click and play two keys, or Shift-drag across the keyboard below the tracks."
                                       : "Click and play two keys, or show the Keyboard (toolbar) and Shift-drag across it.");
      ImGui::PopTextWrapPos();
      ImGui::PopStyleColor();
    }
  }
}

void MidiView::drawVelocityCard(midi::Track& t, float w) {
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  const bool linear = t.velCurve == 0 && t.velMin <= 1 && t.velMax >= 127;
  std::string summary = linear ? "As played" : curveText(t.velCurve);
  if (t.velMin > 1 || t.velMax < 127) summary += std::format(" · {}-{}", t.velMin, t.velMax);
  Card card("vel", "Velocity", summary, w, false, ui::Icon::Curve);
  if (card.open()) {
    const float cw = card.width();
    // The curve: across = how hard you play, up = what is sent.
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float gh = std::round(ImGui::GetFrameHeight() * 3.2f);  // fixed: never tied to the width
    const ImVec2 p1(p0.x + cw, p0.y + gh);
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, theme::kSurfaceInset, theme::kRadiusInset);
    dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p1.x, p0.y), theme::kCurveReference);
    ImVec2 pts[32];
    for (int i = 0; i < 32; ++i) {
      const int played = 1 + i * 126 / 31;
      const float x = static_cast<float>(played - 1) / 126.0f;
      const float y = static_cast<float>(midi::velocityOut(t, played) - 1) / 126.0f;
      pts[i] = ImVec2(p0.x + x * cw, p1.y - y * gh);
    }
    dl->AddPolyline(pts, 32, colors.header, ImDrawFlags_None, 2.0f);
    const ImU32 axis = theme::kCurveAxis;
    dl->AddText(ImVec2(p1.x - ImGui::CalcTextSize("you play").x - 4, p1.y - ImGui::GetTextLineHeight() - 2), axis, "you play");
    dl->AddText(ImVec2(p0.x + 4, p0.y + 2), axis, "it sounds");
    ImGui::Dummy(ImVec2(cw, gh));
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How hard you play (across) becomes how loud it sounds (up).\nThe faint diagonal is \"as played\".");

    // Three knobs in a row, each named above with its value below: drag up/down (Shift = fine),
    // the wheel turns it, double-click puts it back.
    {
      const float d = 34.0f, colW = cw / 3.0f;
      const float y0 = ImGui::GetCursorPosY(), x0 = ImGui::GetCursorPosX();
      auto knobAt = [&](int col, const char* name, const char* id, float* v, const std::string& text, bool centre, float detent) {
        const float cx = x0 + colW * static_cast<float>(col) + colW * 0.5f;
        ImGui::SetCursorPos(ImVec2(cx - ImGui::CalcTextSize(name).x * 0.5f, y0));
        ImGui::TextDisabled("%s", name);
        ImGui::SetCursorPos(ImVec2(cx - d * 0.5f, y0 + ImGui::GetTextLineHeightWithSpacing()));
        const bool moved = ui::knob(id, v, d, text.c_str(), colors.header, centre, detent);
        const bool reset = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        return std::pair{moved, reset};
      };
      // Response: -100 (soft) .. +100 (hard), as played in the middle.
      float vc = (static_cast<float>(t.velCurve) + 100.0f) / 200.0f;
      auto [m1, r1] = knobAt(0, "Response", "##vc", &vc, curveText(t.velCurve), true, 0.5f);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Soft: light playing already sounds loud.\nHard: you must play harder to get loud.\nDrag up or down; double-click: as played.");
      if (r1) t.velCurve = 0, changed();
      else if (m1) t.velCurve = std::clamp(static_cast<int>(std::lround(vc * 200.0f - 100.0f)), -100, 100), changed();
      // Softest and Loudest: 1..127, the one never past the other.
      float vmin = static_cast<float>(t.velMin - 1) / 126.0f;
      auto [m2, r2] = knobAt(1, "Softest", "##vmin", &vmin, std::to_string(t.velMin), false, -1.0f);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How loud your lightest touch sounds (1-127).\nRaise it if quiet notes disappear.\nDouble-click: 1.");
      if (r2) t.velMin = 1, changed();
      else if (m2) t.velMin = std::clamp(1 + static_cast<int>(std::lround(vmin * 126.0f)), 1, t.velMax), changed();
      float vmax = static_cast<float>(t.velMax - 1) / 126.0f;
      auto [m3, r3] = knobAt(2, "Loudest", "##vmax", &vmax, std::to_string(t.velMax), false, -1.0f);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How loud your hardest hit sounds (1-127).\nLower it to tame a module that is too bright or loud.\nSoftest = Loudest: every note the same.  Double-click: 127.");
      if (r3) t.velMax = 127, changed();
      else if (m3) t.velMax = std::clamp(1 + static_cast<int>(std::lround(vmax * 126.0f)), t.velMin, 127), changed();
      ImGui::SetCursorPos(ImVec2(x0, y0 + ImGui::GetTextLineHeightWithSpacing() + d + ImGui::GetTextLineHeight() + 6.0f));
      ImGui::Dummy(ImVec2(cw, 0));
    }
    if (!linear) {
      if (ImGui::Button("Reset to as played", ImVec2(cw, 0))) {
        t.velCurve = 0;
        t.velMin = 1;
        t.velMax = 127;
        changed();
      }
    }
  }
}

void MidiView::drawSoundSection(midi::Track& t, float w) {
  if (!t.out.isPort()) {
    drawInstrumentSound(t, w);
    return;
  }
  const auto* profile = rig_.profile(t.profile);
  const bool hasScenes = profile && profile->scenes.count > 0;
  const bool sceneMode = hasScenes && (t.scene >= 0 || sceneMode_.contains(t.id));
  std::string summary;
  if (sceneMode) {
    summary = t.scene < 0 ? std::format("{}: none chosen", profile->scenes.name) : sceneName(*profile, t.scene);
  } else {
    summary = patchText(profile, t);
  }
  Card card("sound", "Sound", summary, w, true, ui::Icon::Wave);
  if (!card.open()) {
    drawPatchPopup(t, profile);
    return;
  }
  const float cw = card.width();
  float rw = row("Instrument", cw);
  ImGui::SetNextItemWidth(rw);
  if (ImGui::BeginCombo("##profile", fitText(profile ? shortName(*profile) : "Generic", rw - 24).c_str(),
                        ImGuiComboFlags_HeightLarge)) {
    if (ImGui::Selectable("Generic", !profile)) {
      t.profile.clear();
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("No patch list; program and bank are typed in as numbers");
    ImGui::Separator();
    // The sound lists valid for the device on this track's output (the Instruments page).
    auto valid = rig_.instrumentsFor(t.out.port);
    if (profile && std::ranges::find(valid, profile) == valid.end()) valid.insert(valid.begin(), profile);  // kept
    for (const auto* p : valid)
      if (ImGui::Selectable(p->name.c_str(), profile == p) && profile != p) {
        t.profile = p->id;
        t.program = t.bankMsb = t.bankLsb = t.scene = -1;
        changed();
      }
    ImGui::Separator();
    if (ImGui::Selectable("Instruments for this device...")) {
      showInstruments_ = true;
      instrumentsFocus_ = t.out.port;
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The instrument on the output: %s\nGives the patch list, and whether it responds to volume and pan",
                      profile ? profile->name.c_str() : "Generic");

  // A module with Studio Sets: either a patch for this channel's part, or a whole Studio Set.
  if (hasScenes) {
    row("Plays", cw);
    // One part's sound: "Patch" (INTEGRA-7), or "Tone" where a whole setup is the patch (U-110).
    const char* partSound = profile->scenes.name == "Patch" ? "Tone" : "Patch";
    if (ui::segment(partSound, !sceneMode, kNeutralOn, ui::Seg::First)) {
      sceneMode_.erase(t.id);
      if (t.scene >= 0) {
        t.scene = -1;
        changed();
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("One %s for the part on this track's channel", partSound[0] == 'T' ? "tone" : "patch");
    ImGui::SameLine(0, 1);
    if (ui::segment(profile->scenes.name.c_str(), sceneMode, kNeutralOn, ui::Seg::Last)) sceneMode_.insert(t.id);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("A whole %s: several parts with their effects, made on the %s",
                        profile->scenes.name.c_str(), shortName(*profile).c_str());
    if (sceneMode) {
      drawStudioSet(t, *profile, cw);
      return;
    }
  }
  if (profile && !profile->programChange) {
    ImGui::TextDisabled("%s", fitText("No program change", cw).c_str());
    return;
  }
  if (ImGui::Button(fitText(patchText(profile, t), cw - 8).c_str(), ImVec2(cw, 0))) {
    search_.fill('\0');
    ImGui::OpenPopup("##patch");
  }
  const auto* cur = currentPatch(profile, t);
  if (cur && integra_.patchUnavailable(profile, *cur)) {  // the chosen patch's expansion isn't loaded: it won't play
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRect(a, b, theme::kStateWarningRing, theme::kRadiusFrame, 0, 1.5f);
  }
  if (ImGui::IsItemHovered()) {
    std::string tip = patchText(profile, t);
    if (cur) tip += std::format("\n{}{}", cur->group, cur->category.empty() ? "" : "  -  " + cur->category);
    if (cur && integra_.patchUnavailable(profile, *cur)) tip += "\nIts expansion isn't loaded on the INTEGRA-7: it won't play";
    tip += "\nClick to choose a patch";
    ImGui::SetTooltip("%s", tip.c_str());
  }
  drawPatchPopup(t, profile);
}

// A software instrument: the sounds it names itself (its program list) when it has them,
// its presets (whole sounds with their settings, from disk) and its own window.
void MidiView::drawInstrumentSound(midi::Track& t, float w) {
  auto it = std::ranges::find(rig_.instruments, t.out.instrument, &midi::SoftInstrument::id);
  if (it == rig_.instruments.end()) return;
  const int ch = midi::setupChannel(t);
  const auto* sounds = soft_.soundList(it->id, ch);
  const bool numbers = !sounds && soft_.takesProgramChange(it->id, ch);
  // The preset it plays: the file Tormix loaded (the host's knowledge, as in Cubase); a sound
  // picked in the plug-in's own browser can't be known by any host.
  const std::filesystem::path file = it->preset;
  const std::string preset = file.empty() ? std::string("Saved sound") : file.stem().string();
  const std::string where = file.empty() ? std::string{}
                                         : file.parent_path().parent_path().filename().string() + " / " +
                                               file.parent_path().filename().string();
  Card card("sound", "Sound", soundSummary(t), w, true, ui::Icon::Wave);
  if (!card.open()) {
    drawPatchPopup(t, sounds);
    return;
  }
  const float cw = card.width();
  if (sounds || numbers) {
    const float rw = row(sounds ? "Sound" : "Program", cw);
    if (ImGui::Button(fitText(t.program < 0 ? (sounds ? "Choose a sound..." : "Choose a number...") : patchText(sounds, t), rw - 8).c_str(),
                      ImVec2(rw, 0))) {
      search_.fill('\0');
      ImGui::OpenPopup("##patch");
    }
    if (ImGui::IsItemHovered()) {
      if (sounds)
        ImGui::SetTooltip("%s's own sound list (%zu sounds): picked by program change on channel %d,\n"
                          "saved with the track and sent again when it loads",
                          it->name.c_str(), sounds->patches.size(), ch);
      else
        ImGui::SetTooltip("%s switches its sounds by program number (it doesn't publish their names).\n"
                          "Sent on channel %d, saved with the track", it->name.c_str(), ch);
    }
    drawPatchPopup(t, sounds);
  }
  // The sound it plays as a whole: chosen in Tormix's browser (its preset files, with their
  // tags), or in its own window when it has none (HALion Sonic's has its own browser). Either
  // way its name follows: the preset loaded, else the name its saved state holds.
  const bool browsable = soft_.hasPresets(*it);
  const auto stateName = soft_.stateName(it->id, ch);
  const std::string shown = !stateName.empty() ? stateName : preset;
  const float rw = row("Preset", cw);
  const float iw = ui::iconSegmentWidth();
  if (ImGui::Button(fitText(shown, rw - iw - 12).c_str(), ImVec2(rw - iw - 4, 0))) openSoundBrowser(t.id);
  if (ImGui::IsItemHovered()) {
    std::string tip = shown;
    if (!where.empty() && stateName.empty()) tip += "\n" + where;
    tip += browsable ? std::format("\nClick to browse {}'s presets", it->name)
                     : std::format("\nClick to choose in {}'s window (its name shows when you close it)", it->name);
    ImGui::SetTooltip("%s", tip.c_str());
  }
  ImGui::SameLine(0, 4);
  if (ui::iconSegment("##window", ui::Icon::OpenWindow, false, kNeutralOn, ui::Seg::Only)) soft_.openEditor(*it);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open %s's window", it->name.c_str());
}

// A whole-module setup (INTEGRA-7 Studio Set, U-110 patch): choose one (loaded on the
// control channel). For the INTEGRA-7, also which parts of the loaded Studio Set listen on
// which channel, so the track sends where they play.
void MidiView::drawStudioSet(midi::Track& t, const midi::InstrumentProfile& profile, float w) {
  const auto& sc = profile.scenes;
  // The INTEGRA-7's loaded parts are read from it; other devices' aren't.
  const bool connectedIntegra = profile.id == midi::kProfileIntegra7 && integra_.done();
  auto setName = [&](int i) {
    const auto n = sceneName(profile, i);
    return n == std::format("{} {}", sc.name, i + 1) ? n : std::format("{:02} {}", i + 1, n);
  };
  const std::string none = std::format("Choose a {}...", sc.name);
  ImGui::SetNextItemWidth(w);
  if (ImGui::BeginCombo("##scene", fitText(t.scene < 0 ? none : setName(t.scene), w - 24).c_str(),
                        ImGuiComboFlags_HeightLarge)) {
    for (int i = 0; i < sc.count; ++i)
      if (ImGui::Selectable(setName(i).c_str(), t.scene == i)) {
        t.scene = i;
        changed();
        integra_.readPartsIn(1.0);  // give it time to load, then see its parts
      }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s: loads a whole setup of parts with their effects\n(program change on channel %d)%s",
                      sc.name.c_str(), sc.channel,
                      connectedIntegra && integra_.studioSets().empty() ? "\nNames not read yet" : "");

  // Only one Studio Set can be loaded: say so when another track wants a different one.
  if (t.scene >= 0)
    for (const auto& o : rig_.tracks)
      if (o.id != t.id && o.enabled && o.out == t.out && o.scene >= 0 && o.scene != t.scene) {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::kStateWarning);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
        ImGui::TextWrapped("%s loads another %s. Only one is loaded at a time: the last one sent wins.",
                           o.name.c_str(), sc.name.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        break;
      }

  if (connectedIntegra) drawLoadedParts(t, profile, w);
}

// The INTEGRA-7's loaded Studio Set: its parts and the channels they listen on. Highlighted:
// those this track plays.
void MidiView::drawLoadedParts(midi::Track& t, const midi::InstrumentProfile& profile, float w) {
  const int ch = midi::setupChannel(t);
  ImGui::Dummy(ImVec2(0, 2));
  {
    const std::string title = integra_.currentSet().empty() ? "LOADED" : "LOADED: " + integra_.currentSet();
    caption(fitText(title, w - ImGui::GetFrameHeight() - 4).c_str());
    ImGui::SameLine(w - ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.x);
    if (ImGui::SmallButton("R")) integra_.readParts();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Read the parts from the INTEGRA-7 again");
  }
  bool any = false, heard = false;
  int others = 0;
  for (const auto& p : integra_.parts()) {
    if (!p || !p->receive) continue;
    any = true;
    if (p->channel == ch) heard |= p->level > 0;
    else ++others;
  }
  bool showOthers = false;
  auto drawPart = [&](const midi::integra::Part* p) {
    const bool mine = p->channel == ch;
    const midi::Patch* tone = nullptr;
    for (const auto& pt : profile.patches)
      if (pt.bankMsb == p->bankMsb && pt.bankLsb == p->bankLsb && pt.program == p->program) {
        tone = &pt;
        break;
      }
    const std::string toneName =
        tone ? tone->name : std::format("{}/{} #{}", p->bankMsb, p->bankLsb, p->program + 1);
    const std::string row = std::format("ch {:<2}  {}{}", p->channel, toneName, p->level == 0 ? "  (level 0)" : "");
    ImGui::PushID(p->number);
    if (!mine) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    if (ImGui::Selectable(fitText(row, w).c_str(), mine)) {
      t.outChannel = p->channel;
      changed();
    }
    if (!mine) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Part %d listens on channel %d\n%s%s\nLevel %d\n%s", p->number, p->channel, toneName.c_str(),
                        tone && !tone->group.empty() ? ("\n" + tone->group).c_str() : "", p->level,
                        mine ? "This track plays it" : "Click: send this track on its channel");
    ImGui::PopID();
  };
  for (const auto& p : integra_.parts())
    if (p && p->receive && p->channel == ch) drawPart(&*p);
  if (!any) {
    ImGui::TextDisabled("Reading parts...");
  } else if (!heard) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kStateWarning);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::TextWrapped("No part plays channel %d: this track won't be heard. Pick a part below to use its channel.", ch);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
  }
  if (others > 0) {
    showOthers = ImGui::TreeNodeEx("##others", ImGuiTreeNodeFlags_SpanAvailWidth | (heard ? 0 : ImGuiTreeNodeFlags_DefaultOpen),
                                   "Other parts (%d)", others);
    if (showOthers) {
      for (const auto& p : integra_.parts())
        if (p && p->receive && p->channel != ch) drawPart(&*p);
      ImGui::TreePop();
    }
  }
}

void MidiView::drawPatchPopup(midi::Track& t, const midi::InstrumentProfile* profile) {
  ImGui::SetNextWindowSizeConstraints(ImVec2(320, 120), ImVec2(520, 560));
  if (!ImGui::BeginPopup("##patch")) return;
  auto choose = [&](int program, int msb, int lsb) {
    t.program = program;
    t.bankMsb = msb;
    t.bankLsb = lsb;
    changed();
  };
  if (ImGui::Selectable("No program change", t.program < 0)) choose(-1, -1, -1);
  ImGui::Separator();

  if (!profile || profile->patches.empty()) {
    // No list: type the numbers.
    int prog = t.program + 1, msb = t.bankMsb, lsb = t.bankLsb;
    ImGui::SetNextItemWidth(140);
    if (ImGui::InputInt("Program (1-128)", &prog)) choose(std::clamp(prog, 1, 128) - 1, t.bankMsb, t.bankLsb);
    ImGui::SetNextItemWidth(140);
    if (ImGui::InputInt("Bank MSB (CC0)", &msb)) choose(std::max(t.program, 0), std::clamp(msb, -1, 127), t.bankLsb);
    ImGui::SetNextItemWidth(140);
    if (ImGui::InputInt("Bank LSB (CC32)", &lsb)) choose(std::max(t.program, 0), t.bankMsb, std::clamp(lsb, -1, 127));
    ImGui::TextDisabled("-1 = don't send that bank byte");
    ImGui::EndPopup();
    return;
  }

  if (profile->id == midi::kProfileIntegra7) {
    drawExpansions();
    ImGui::Separator();
  }
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##search", "Search name or category", search_.data(), search_.size());
  const std::string want = lower(search_.data());
  const auto* current = currentPatch(profile, t);
  auto hidden = [&](const midi::Patch& p) { return loadedOnly_ && integra_.patchUnavailable(profile, p); };
  ImGui::BeginChild("##patches", ImVec2(0, 420));
  auto patchRow = [&](const midi::Patch& p, bool showGroup) {
    ImGui::PushID(&p);
    const bool unavailable = integra_.patchUnavailable(profile, p);
    std::string label = p.name;
    if (showGroup) label += std::format("   {}", p.group);
    if (unavailable) label += "   (not loaded)";
    if (unavailable) ImGui::BeginDisabled();
    if (ImGui::Selectable(label.c_str(), &p == current)) {
      choose(p.program, p.bankMsb, p.bankLsb);
      ImGui::CloseCurrentPopup();
    }
    if (unavailable) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      std::string tip = std::format("{}\nProgram {}", p.category.empty() ? p.name : p.category, p.program + 1);
      if (p.bankMsb >= 0) tip += std::format(", bank MSB {}", p.bankMsb);
      if (p.bankLsb >= 0) tip += std::format(", LSB {}", p.bankLsb);
      ImGui::SetTooltip("%s", tip.c_str());
    }
    ImGui::PopID();
  };
  if (!want.empty()) {
    int shown = 0;
    for (const auto& p : profile->patches) {
      if (hidden(p) || (!lower(p.name).contains(want) && !lower(p.category).contains(want))) continue;
      if (++shown > 400) {
        ImGui::TextDisabled("More matches: type more of the name");
        break;
      }
      patchRow(p, true);
    }
    if (shown == 0) ImGui::TextDisabled("Nothing matches");
  } else {
    // By group; the current patch's group opens.
    for (std::size_t i = 0; i < profile->patches.size();) {
      const auto& group = profile->patches[i].group;
      std::size_t end = i;
      while (end < profile->patches.size() && profile->patches[end].group == group) ++end;
      const bool groupUnavailable = integra_.patchUnavailable(profile, profile->patches[i]);  // a group is one expansion
      if (groupUnavailable && loadedOnly_) {
        i = end;
        continue;
      }
      const bool open = group.empty() || [&] {
        if (current && current->group == group && ImGui::IsWindowAppearing()) ImGui::SetNextItemOpen(true);
        return ImGui::TreeNode(group.c_str(), "%s  (%zu)%s", group.c_str(), end - i,
                               groupUnavailable ? "   not loaded" : "");
      }();
      if (open) {
        for (std::size_t k = i; k < end; ++k) patchRow(profile->patches[k], false);
        if (!group.empty()) ImGui::TreePop();
      }
      i = end;
    }
  }
  ImGui::EndChild();
  ImGui::EndPopup();
}

// The patch browser's line on the INTEGRA-7's expansions: which are loaded, hiding the others.
void MidiView::drawExpansions() {
  using State = IntegraLink::State;
  switch (integra_.state()) {
    case State::NotConnected: ImGui::TextDisabled("INTEGRA-7 not connected: can't tell which expansions are loaded"); break;
    case State::Waiting:
    case State::Checking: ImGui::TextDisabled("Asking the INTEGRA-7 which expansions are loaded..."); break;
    case State::Done: {
      const auto list = integra_.loadedList();
      ImGui::TextUnformatted(std::format("Loaded expansions: {}", list.empty() ? "none" : list).c_str());
      if (ImGui::IsItemHovered()) {
        std::string tip = "The INTEGRA-7 holds up to 4 expansions at a time:";
        for (const auto& e : midi::integra::expansions())
          tip += std::format("\n{}  {}", integra_.expansionLoaded(e.id) ? "loaded " : "   -    ", e.name);
        ImGui::SetTooltip("%s", tip.c_str());
      }
      ImGui::Checkbox("Loaded only", &loadedOnly_);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hide patches of expansions that aren't loaded (they would not play)");
      ImGui::SameLine();
      if (ImGui::SmallButton("Check again")) integra_.checkExpansions();
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("After loading other expansions on the INTEGRA-7");
      break;
    }
  }
}

void MidiView::drawFilterList(midi::Track& t) {
  auto& p = t.pass;
  const std::array items{std::tuple{"Notes", &p.notes, "Note on and off"},
                         std::tuple{"Controllers (CC)", &p.cc, "Mod wheel, sustain pedal, knobs ..."},
                         std::tuple{"Pitch bend", &p.pitchBend, ""},
                         std::tuple{"Aftertouch", &p.aftertouch, "Channel and polyphonic pressure"},
                         std::tuple{"Program change", &p.program, "Patch changes sent from the keyboard"},
                         std::tuple{"System exclusive", &p.sysex, "Device-specific data; off by default"},
                         std::tuple{"Clock and transport", &p.realtime, "MIDI clock, start/stop; off by default"}};
  ImGui::TextDisabled("What this track passes on:");
  for (auto [label, flag, tip] : items) {
    if (ImGui::Checkbox(label, flag)) changed();
    if (*tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
  }
}

}  // namespace tormix::desktop
