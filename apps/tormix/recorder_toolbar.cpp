// The recorder view's toolbar: the reel menu, transport, tempo and edit tools; and the
// project window (the reel, tempo and markers, the click).
#include "recorder_view.hpp"

#include "key_bindings.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <format>
#include <tuple>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/midi/midi_clock.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/paths.hpp"
#include "recorder_view_parts.hpp"
#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

using namespace recorder_ui;

// ---------- tempo ----------

void RecorderView::setTempo(midi::TapeTempo t) {
  if (!deck_) return;
  // While a field or marker is dragged: shown at once, the reel retimed once it's let go
  // (each retiming moves every MIDI take, in every undo step, under the lock MIDI waits on).
  if (ImGui::GetCurrentContext() && ImGui::IsAnyItemActive()) {
    pendingTempo_ = t;
    tempo_ = midi::Tape::tidy(t);
    return;
  }
  pendingTempo_.reset();
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tape.changeTempo(t);  // MIDI takes follow; audio stays in seconds
    tempo_ = tape.tempo();
  });
  if (preRollBars_ > 0) {  // a count-in in bars follows the tempo
    preRoll_ = preRollBars_ * tempo_.barSeconds(std::max(0.0, playhead_));
    saveSettings();
  }
}

void RecorderView::toggleClick() {
  auto t = tempo_;
  t.click = !t.click;
  setTempo(t);
  const auto m = t.at(std::max(0.0, playhead_));
  status_ = t.click ? std::format("Click on: {:g} BPM, {}/{}", m.bpm, m.beats, m.unit) : "Click off";
}

void RecorderView::tapTempo(int bar) {
  // The average of the last taps (up to 8); a pause over 2 seconds starts again.
  const double now = platform::steadySeconds();
  if (!taps_.empty() && now - taps_.back() > 2.0) taps_.clear();
  taps_.push_back(now);
  if (taps_.size() > 8) taps_.erase(taps_.begin());
  if (taps_.size() < 2) {
    status_ = "Tap tempo: tap again in time";
    return;
  }
  // The marker in force at the playhead (or at `bar`) gets the tempo.
  auto t = tempo_;
  auto m = bar > 0 ? t.atBar(bar) : t.at(std::max(0.0, playhead_));
  const double bpm = 60.0 * static_cast<double>(taps_.size() - 1) / (taps_.back() - taps_.front()) * m.unit / 4.0;
  m.bpm = std::round(std::clamp(bpm, 20.0, 300.0) * 10.0) / 10.0;
  t.set(m);
  setTempo(t);
  status_ = m.bar > 1 ? std::format("Tap tempo: {:g} BPM from bar {}", m.bpm, m.bar) : std::format("Tap tempo: {:g} BPM", m.bpm);
}

void RecorderView::drawTempo() {
  const auto here = tempo_.at(std::max(0.0, playhead_));  // the tempo where the playhead is
  const std::string value = std::format("{:g} {}/{}", here.bpm, here.beats, here.unit);
  const float valueW = tempoValueWidth();
  if (ui::iconSegment("##click", ui::Icon::Metronome, tempo_.click, theme::kStateOn, ui::Seg::First)) toggleClick();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(tempo_.click ? "The click is on: you hear the beat while the tape runs  (K)\nClick: off"
                                   : "The click: hear the beat while the tape runs  (K)\nIt never changes what you record");
  ImGui::SameLine(0, 1);
  // The value; its frame lights on every beat while the tape runs (the first beat in the accent).
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool open = ImGui::InvisibleButton("##tempo", ImVec2(valueW, ImGui::GetFrameHeight()));
  auto* dl = ImGui::GetWindowDrawList();
  ImU32 bg = ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button);
  if (playing_ || countdown_ > 0) {
    const double beat = tempo_.beatAt(playhead_);
    const double frac = beat - std::floor(beat);
    if (frac < 0.18) {
      const bool one = tempo_.barBeat(playhead_).second == 1;
      bg = withAlpha(one ? theme::kBrandSpark : theme::kBrandElectric, static_cast<float>(0.9 - frac * 3.0));
    }
  }
  dl->AddRectFilled(p, ImVec2(p.x + valueW, p.y + ImGui::GetFrameHeight()), bg, ImGui::GetStyle().FrameRounding + 1.0f,
                    ImDrawFlags_RoundCornersRight);
  const ImVec2 ts = ImGui::CalcTextSize(value.c_str());
  dl->AddText(ImVec2(p.x + (valueW - ts.x) * 0.5f, p.y + (ImGui::GetFrameHeight() - ts.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text),
              value.c_str());
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", std::format("The tempo and time signature here{}: a guide for the click, the bars on the ruler,\n"
                                        "MIDI clock and exports. MIDI recordings follow it; audio stays in seconds.\n"
                                        "Click: project settings   Scroll: this tempo (Shift: by 0.1)   T: tap tempo",
                                        here.bar > 1 ? std::format(" (from bar {})", here.bar) : std::string())
                                .c_str());
    if (const float w = ImGui::GetIO().MouseWheel; w != 0.0f) {
      auto t = tempo_;
      auto m = here;
      m.bpm = std::clamp(std::round((m.bpm + w * (ImGui::GetIO().KeyShift ? 0.1 : 1.0)) * 10.0) / 10.0, 20.0, 300.0);
      t.set(m);
      setTempo(t);
    }
  }
  if (open) {
    projectPage_ = ProjectPage::Tempo;
    showProject_ = !showProject_;
  }
}

// A tempo as a number to drag (up/right: faster), scroll or, double-clicked, type. Shift:
// finer. `big`: the project window's large number with "BPM" under it.
bool RecorderView::bpmField(const char* id, double& bpm, ImVec2 size, bool big) {
  const auto& io = ImGui::GetIO();
  const ImGuiID iid = ImGui::GetID(id);
  const double before = bpm;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  if (editBpm_ == iid) {
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + (size.y - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::SetNextItemWidth(size.x);
    if (editBpmFocus_) ImGui::SetKeyboardFocusHere(), editBpmFocus_ = false;
    double v = bpm;
    if (ImGui::InputDouble(std::format("{}type", id).c_str(), &v, 0, 0, "%.1f", ImGuiInputTextFlags_EnterReturnsTrue)) {
      bpm = std::round(std::clamp(v, 20.0, 300.0) * 10.0) / 10.0;
      editBpm_ = 0;
    }
    if (ImGui::IsItemDeactivated() || ImGui::IsKeyPressed(ImGuiKey_Escape)) editBpm_ = 0;
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(size);
    return bpm != before;
  }
  ImGui::InvisibleButton(id, size);
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  if (ImGui::IsItemActivated()) dragBpm_ = bpm;
  if (ImGui::IsItemActive() && (io.MouseDelta.y != 0.0f || io.MouseDelta.x != 0.0f)) {
    dragBpm_ = std::clamp(dragBpm_ + (io.MouseDelta.x - io.MouseDelta.y) * (io.KeyShift ? 0.02 : 0.2), 20.0, 300.0);
    bpm = std::round(dragBpm_ * 10.0) / 10.0;
  }
  if (ImGui::IsItemHovered()) {
    if (io.MouseWheel != 0.0f) bpm = std::clamp(std::round((bpm + io.MouseWheel * (io.KeyShift ? 0.1 : 1.0)) * 10.0) / 10.0, 20.0, 300.0);
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) editBpm_ = iid, editBpmFocus_ = true;
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    ImGui::SetTooltip("Tempo: drag or scroll to change (Shift: finer); double-click to type");
  }
  dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ImGui::GetColorU32(hot ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),
                    big ? 6.0f : ImGui::GetStyle().FrameRounding);
  const std::string num = std::format("{:.1f}", bpm);
  if (big) {
    const float fs = ImGui::GetFontSize() * 2.3f;
    const ImVec2 ns = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, num.c_str());
    dl->AddText(ImGui::GetFont(), fs, ImVec2(p.x + (size.x - ns.x) * 0.5f, p.y + 4.0f), ImGui::GetColorU32(ImGuiCol_Text), num.c_str());
    const ImVec2 us = ImGui::CalcTextSize("BPM");
    dl->AddText(ImVec2(p.x + (size.x - us.x) * 0.5f, p.y + size.y - us.y - 4.0f), theme::kTextCaption, "BPM");
  } else {
    const std::string txt = num + " BPM";
    const ImVec2 ts = ImGui::CalcTextSize(txt.c_str());
    dl->AddText(ImVec2(p.x + (size.x - ts.x) * 0.5f, p.y + (size.y - ts.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), txt.c_str());
  }
  return bpm != before;
}

// The time signature: two dropdowns, beats in a bar / the note that is a beat.
bool RecorderView::signatureDrops(const char* id, int& beats, int& unit) {
  bool changed = false;
  const std::string bid = std::format("{}b", id), uid = std::format("{}u", id);
  if (ui::dropButton(bid.c_str(), std::to_string(beats), 64.0f)) ImGui::OpenPopup(std::format("{}list", bid).c_str());
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Beats in a bar");
  if (ImGui::BeginPopup(std::format("{}list", bid).c_str())) {
    for (int n = 1; n <= 16; ++n)
      if (ui::dropItem(std::format("##b{}", n).c_str(), std::to_string(n), n == 1 ? "beat a bar" : "beats a bar", n == beats)) {
        changed = beats != n;
        beats = n;
        ImGui::CloseCurrentPopup();
      }
    ImGui::EndPopup();
  }
  ImGui::SameLine(0, 0);
  {
    const ImVec2 sp = ImGui::GetCursorScreenPos();
    const ImVec2 ss = ImGui::CalcTextSize("/");
    ImGui::GetWindowDrawList()->AddText(ImVec2(sp.x + 6.0f, sp.y + (ImGui::GetFrameHeight() - ss.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), "/");
    ImGui::Dummy(ImVec2(ss.x + 12.0f, ImGui::GetFrameHeight()));
  }
  ImGui::SameLine(0, 0);
  static constexpr std::pair<int, const char*> kUnits[] = {{2, "half notes"}, {4, "quarter notes"}, {8, "eighth notes"}, {16, "sixteenth notes"}};
  if (ui::dropButton(uid.c_str(), std::to_string(unit), 64.0f)) ImGui::OpenPopup(std::format("{}list", uid).c_str());
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The note that is one beat");
  if (ImGui::BeginPopup(std::format("{}list", uid).c_str())) {
    for (const auto& [u, name] : kUnits)
      if (ui::dropItem(std::format("##u{}", u).c_str(), std::to_string(u), name, u == unit)) {
        changed = unit != u;
        unit = u;
        ImGui::CloseCurrentPopup();
      }
    ImGui::EndPopup();
  }
  return changed;
}

// Project settings (docs/RECORDER.md, "Tempo and the click"): the reel's own settings, in a window with pages.
void RecorderView::drawProjectWindow() {
  if (!showProject_) {
    if (listen_) setListen(false);
    return;
  }
  const auto* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(720, 500), ImGuiCond_Appearing);
  const auto title = std::format("Project settings  ·  {}###projectwin", reelName_.empty() ? std::string("Reel") : reelName_);
  if (!ImGui::Begin(title.c_str(), &showProject_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::End();
    return;
  }
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape) && editBpm_ == 0 &&
      !ImGui::IsAnyItemActive())
    showProject_ = false;
  struct Page {
    ProjectPage page;
    ui::Icon icon;
    const char* title;
  };
  static constexpr Page kPages[] = {{ProjectPage::Reel, ui::Icon::Tape, "Reel"},
                                    {ProjectPage::Tempo, ui::Icon::Bars, "Tempo"},
                                    {ProjectPage::Click, ui::Icon::Metronome, "Click"}};
  ImGui::BeginChild("##projpages", ImVec2(170, 0));
  {
    auto* dl = ImGui::GetWindowDrawList();
    for (const auto& pg : kPages) {
      const ImVec2 a = ImGui::GetCursorScreenPos();
      const float h = ImGui::GetFrameHeight() + 8.0f, w = ImGui::GetContentRegionAvail().x;
      const bool cur = projectPage_ == pg.page;
      if (ImGui::InvisibleButton(pg.title, ImVec2(w, h))) projectPage_ = pg.page;
      const bool hot = ImGui::IsItemHovered();
      if (cur || hot) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), cur ? theme::kControlHover : theme::kSurfaceCardHover, theme::kRadiusFrame);
      if (cur) dl->AddRectFilled(ImVec2(a.x, a.y + 5), ImVec2(a.x + 3, a.y + h - 5), theme::kBrandElectric, 1.5f);
      const float is = ImGui::GetFrameHeight() * 0.85f;
      ui::drawIcon(dl, pg.icon, ImVec2(a.x + 12 + is * 0.5f, a.y + h * 0.5f), is, theme::kBrandElectric, theme::kBrandSpark);
      dl->AddText(ImVec2(a.x + 20 + is, a.y + (h - ImGui::GetTextLineHeight()) * 0.5f), cur ? theme::kText : ImGui::GetColorU32(ImGuiCol_Text),
                  pg.title);
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("##projpage", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
  switch (projectPage_) {
    case ProjectPage::Reel: drawProjectReel(); break;
    case ProjectPage::Tempo: drawProjectTempo(); break;
    case ProjectPage::Click: drawProjectClick(); break;
  }
  ImGui::EndChild();
  ImGui::End();
}

void RecorderView::drawProjectReel() {
  const float labelW = 110.0f;
  caption("REEL");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Name");
  ImGui::SameLine(labelW);
  if (ImGui::IsWindowAppearing() || projectName_.empty() || (!ImGui::IsItemActive() && projectNameFor_ != reelName_)) {
    projectName_ = reelName_;
    projectNameFor_ = reelName_;
  }
  std::array<char, 64> buf{};
  copyToBuffer(buf, projectName_);
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  ImGui::BeginDisabled(recording_);
  if (ImGui::InputText("##projname", buf.data(), buf.size())) projectName_ = buf.data();
  if (ImGui::IsItemDeactivatedAfterEdit() && projectName_ != reelName_) {
    renameError_ = renameReel(projectName_);
    if (!renameError_.empty()) projectName_ = reelName_;
    projectNameFor_ = reelName_;
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The reel's name (its folder too). Type and press Enter");
  if (!renameError_.empty()) {
    ImGui::Dummy(ImVec2(labelW - ImGui::GetStyle().ItemSpacing.x, 0));
    ImGui::SameLine();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", renameError_.c_str());
  }
  int midiTracks = 0, audioTracks = 0;
  for (const auto& tt : tape_) {
    if (!tt.audio && !tt.events.empty()) ++midiTracks;
    if (tt.audio) ++audioTracks;
  }
  auto row = [&](const char* label, const std::string& value) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(labelW);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "%s", value.c_str());
  };
  row("Length", clock(length_));
  const auto [bars, beat] = tempo_.barBeat(length_);
  row("Bars", std::format("{}", beat > 1 ? bars : bars - 1 > 0 ? bars - 1 : 1));
  row("Tracks", std::format("{} MIDI with recordings, {} audio", midiTracks, audioTracks));
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Folder");
  ImGui::SameLine(labelW);
  const auto folder = reelsDir_ / reelName_;
  ImGui::BeginDisabled(!std::filesystem::exists(folder));
  if (ui::iconSegment("##projreveal", ui::Icon::File, false, theme::kControlOn, ui::Seg::Only)) {
    saveNow();
    reveal(folder);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Show the reel's folder in %s", kFileManager);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "%s", tormix::platform::tildePath(folder).c_str());
}

void RecorderView::drawProjectTempo() {
  auto t = tempo_;
  auto* dl = ImGui::GetWindowDrawList();
  const float labelW = 110.0f;
  caption("AT THE START");
  // The starting tempo: a big number, the tap pad beside it, the beats of a bar below.
  const float numW = 170.0f, numH = 58.0f, pad = 62.0f;
  const ImVec2 row = ImGui::GetCursorScreenPos();
  if (bpmField("##startbpm", t.bpm, ImVec2(numW, numH), true)) {}
  ImGui::SameLine(0, 14);
  const ImVec2 pc(ImGui::GetCursorScreenPos().x + pad * 0.5f, row.y + numH * 0.5f);
  ImGui::SetCursorScreenPos(ImVec2(pc.x - pad * 0.5f, pc.y - pad * 0.5f));
  if (ImGui::InvisibleButton("##tap", ImVec2(pad, pad))) {
    tapTempo(1);
    t.bpm = tempo_.bpm;
  }
  {
    const bool hot = ImGui::IsItemHovered();
    const double since = taps_.empty() ? 1.0
                                       : platform::steadySeconds() - taps_.back();
    const float flash = since < 0.15 ? static_cast<float>(1.0 - since / 0.15) : 0.0f;
    dl->AddCircleFilled(pc, pad * 0.48f, ImGui::GetColorU32(hot ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 40);
    if (flash > 0) dl->AddCircleFilled(pc, pad * 0.48f, withAlpha(theme::kBrandSpark, flash * 0.8f), 40);
    dl->AddCircle(pc, pad * 0.48f, hot ? theme::kBrandSpark : theme::kBorderDivider, 40, 1.5f);
    const ImVec2 ts = ImGui::CalcTextSize("TAP");
    dl->AddText(ImVec2(pc.x - ts.x * 0.5f, pc.y - ts.y * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), "TAP");
    if (hot) ImGui::SetTooltip("Tap in time to set the starting tempo\n(T in the recorder: the tempo where the playhead is)");
  }
  // Right of the pad: the time signature, and the beats of a bar lit in time.
  ImGui::SameLine(0, 18);
  const ImVec2 sigPos(ImGui::GetCursorScreenPos().x, row.y);
  ImGui::SetCursorScreenPos(ImVec2(sigPos.x, row.y));
  ImGui::Dummy(ImVec2(0, 0));
  ImGui::SetCursorScreenPos(ImVec2(sigPos.x, row.y));
  signatureDrops("##startsig", t.beats, t.unit);
  {
    double beat = -1;
    if (playing_ || countdown_ > 0) beat = tempo_.beatAt(playhead_);
    else if (listen_) beat = tempo_.beatAt(std::chrono::duration<double>(std::chrono::steady_clock::now() - listenStart_).count());
    const auto mark = beat >= 0 ? tempo_.at(tempo_.timeOfBeat(std::floor(beat))) : midi::TempoMark{1, t.bpm, t.beats, t.unit};
    const int n = std::clamp(mark.beats, 1, 16);
    const int now = beat >= 0 ? tempo_.barBeatOf(static_cast<long>(std::floor(beat))).second - 1 : -1;
    const double frac = beat - std::floor(beat);
    const float r = 4.5f, gap = 14.0f;
    const ImVec2 d0(sigPos.x + 4.0f + r, row.y + numH - r - 4.0f);
    for (int i = 0; i < n; ++i) {
      const ImVec2 c(d0.x + static_cast<float>(i) * gap, d0.y);
      const ImU32 on = i == 0 ? theme::kBrandSpark : theme::kBrandElectric;
      if (i == now) dl->AddCircleFilled(c, r + 1.0f, withAlpha(on, static_cast<float>(1.0 - frac * 0.7)), 16);
      else dl->AddCircle(c, r, i == 0 ? withAlpha(theme::kBrandSpark, 0.7f) : theme::kBorderDivider, 16, 1.5f);
    }
  }
  ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + numH + 10.0f));
  ImGui::Dummy(ImVec2(0, 0));

  // The markers: a row each (bar, tempo, time signature, remove); + adds one.
  ImGui::Spacing();
  caption("TEMPO MARKERS");
  ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ui::iconSegmentWidth());
  if (ui::iconSegment("##addmark", ui::Icon::Plus, false, theme::kControlOn, ui::Seg::Only)) {
    const auto [bar, beat] = tempo_.barBeat(std::max(0.0, playhead_));
    const int at = std::max(2, beat == 1 && std::abs(tempo_.timeOfBar(bar) - playhead_) < 1e-3 ? bar : bar + 1);
    auto m = t.atBar(at);
    m.bar = at;
    t.set(m);
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("A tempo marker at the next bar from the playhead\n(or double-click the bar row on the ruler)");
  if (t.changes.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption),
                       "None: one tempo for the whole reel. A marker changes the tempo or time signature from a bar on. "
                       "Add one with + (at the next bar from the playhead) or by double-clicking the bar row on the ruler.");
    ImGui::PopTextWrapPos();
  }
  int removeBar = 0;
  for (std::size_t i = 0; i < t.changes.size(); ++i) {
    auto& m = t.changes[i];
    ImGui::PushID(static_cast<int>(i));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Bar");
    ImGui::SameLine(40.0f);
    int bar = m.bar;
    ImGui::SetNextItemWidth(64.0f);
    if (ImGui::DragInt("##bar", &bar, 0.1f, 2, 9999)) {
      const int prev = i > 0 ? t.changes[i - 1].bar : 1, next = i + 1 < t.changes.size() ? t.changes[i + 1].bar : 10000;
      m.bar = std::clamp(bar, prev + 1, next - 1);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Bar %d, at %s.  Drag to move it (or drag it on the ruler)", m.bar, clock(tempo_.timeOfBar(m.bar)).c_str());
    ImGui::SameLine(labelW + 10.0f);
    bpmField("##mbpm", m.bpm, ImVec2(120.0f, ImGui::GetFrameHeight()), false);
    ImGui::SameLine(0, 12);
    signatureDrops("##msig", m.beats, m.unit);
    ImGui::SameLine(0, 12);
    if (ui::iconSegment("##del", ui::Icon::Trash, false, theme::kControlOn, ui::Seg::Only)) removeBar = m.bar;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove this marker");
    ImGui::PopID();
  }
  if (removeBar) t.remove(removeBar);

  ImGui::Spacing();
  caption("TIME");
  if (ui::iconSegment("##showbars", ui::Icon::Bars, t.bars, theme::kControlOn, ui::Seg::Only)) t.bars = !t.bars;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Work in bars and beats, or free in seconds (also: click the counter)");
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "%s",
                     t.bars ? "Bars: the counter, jog wheel and winding go by bars and beats; the bar row and tempo markers show"
                            : "Free: in seconds, no bar row. The click and MIDI clock still follow the tempo");
  if (t != tempo_) setTempo(t);
}

void RecorderView::drawProjectClick() {
  auto t = tempo_;
  const float labelW = 110.0f;
  caption("CLICK");
  const bool builtIn = t.clickTrack.empty();
  const MidiTrackRef* clickRef = nullptr;
  for (const auto& r : refs_)
    if (r.id == t.clickTrack) clickRef = &r;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Click");
  ImGui::SameLine(labelW);
  if (ui::iconSegment("##clickon", ui::Icon::Metronome, t.click, theme::kStateOn, ui::Seg::First)) t.click = !t.click;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip(t.click ? "The click is on while the tape runs  (K)" : "The click is off  (K)");
  ImGui::SameLine(0, 1);
  if (ui::iconSegment("##listen", ui::Icon::Speaker, listen_, theme::kStateOn, ui::Seg::Last)) setListen(!listen_);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(playing_ ? "Listen: with the tape running you hear the click when it is on"
                      : listen_ ? "Listening: the click plays the tempo map from bar 1. Click to stop"
                                : "Listen to the click (the tape stays stopped)");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Plays on");
  ImGui::SameLine(labelW);
  const float wide = ImGui::GetContentRegionAvail().x;
  const std::string where = builtIn ? std::string("Tormix") : clickRef ? clickRef->name : std::string("(a track that is gone)");
  if (ui::dropButton("##clicksrcb", where, wide, {.icon = builtIn ? std::optional(ui::Icon::Metronome) : std::optional(ui::Icon::Midi)}))
    ImGui::OpenPopup("##clicksrc");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("What makes the click: Tormix's own sounds (on its output, never recorded),\n"
                      "or notes sent to a track's module (a drum part)");
  if (ImGui::BeginPopup("##clicksrc")) {
    if (ui::dropItem("##src0", "Tormix", "built-in sounds", builtIn)) t.clickTrack.clear(), ImGui::CloseCurrentPopup();
    for (const auto& r : refs_) {
      const ImU32 swatch = r.color ? (0xFF000000u | ((r.color & 0xFF) << 16) | (r.color & 0xFF00) | ((r.color >> 16) & 0xFF)) : 0;
      if (ui::dropItem(std::format("##src{}", r.id).c_str(), r.name, r.output, r.id == t.clickTrack, 0, swatch)) {
        t.clickTrack = r.id;
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndPopup();
  }
  const auto names = audio::clickSoundNames();
  auto soundLabel = [&](int i) -> std::string {
    if (builtIn) return i >= 0 && i < static_cast<int>(names.size()) ? names[static_cast<std::size_t>(i)] : names[0];
    const std::string gm = midi::gmDrumName(i);
    return gm.empty() ? std::format("Note {}", midi::noteName(i)) : gm;
  };
  auto soundPicker = [&](const char* label, const char* id, int& sound, int& note, const char* tip) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(labelW);
    int& v = builtIn ? sound : note;
    const std::string list = std::format("{}list", id);
    if (ui::dropButton(id, soundLabel(v), wide)) ImGui::OpenPopup(list.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, 360));
    if (ImGui::BeginPopup(list.c_str())) {
      if (builtIn) {
        for (int i = 0; i < static_cast<int>(names.size()); ++i)
          if (ui::dropItem(std::format("##s{}", i).c_str(), names[static_cast<std::size_t>(i)], "", i == v)) v = i, ImGui::CloseCurrentPopup();
      } else {
        for (int n = 24; n <= 96; ++n) {
          if (ui::dropItem(std::format("##n{}", n).c_str(), soundLabel(n), std::format("{}  {}", midi::noteName(n), n), n == v))
            v = n, ImGui::CloseCurrentPopup();
          if (n == v && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(0.5f);
        }
      }
      ImGui::EndPopup();
    }
  };
  soundPicker("Beat 1", "##snd1", t.clickSound1, t.clickNote1, "The sound on the first beat of a bar");
  soundPicker("Other beats", "##snd2", t.clickSound2, t.clickNote2, "The sound on the other beats");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Level");
  ImGui::SameLine(labelW);
  ImGui::SetNextItemWidth(wide);
  if (builtIn) {
    float db = static_cast<float>(t.clickDb);
    if (ImGui::SliderFloat("##clicklevel", &db, -40.0f, 0.0f, "%.0f dB")) t.clickDb = std::round(db);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How loud the click is on Tormix's output");
  } else {
    if (ImGui::SliderInt("##clickvel", &t.clickVelocity, 1, 127, "velocity %d")) t.clickVelocity = std::clamp(t.clickVelocity, 1, 127);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How hard the notes are played (beat 1; the others a quarter softer).\nThe module's own volume sets the rest");
  }
  if (!builtIn && clickRef && clickRef->output.empty())
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s has no output: the click won't sound", clickRef->name.c_str());
  ImGui::Spacing();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption),
                     "The click plays while the tape runs and in the pre-roll; it is never recorded.");
  if (t != tempo_) setTempo(t);
}

void RecorderView::setListen(bool on) {
  listen_ = on;
  listenStart_ = std::chrono::steady_clock::now();
  if (deck_) deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { tape.setClickPreview(on); });
}

float RecorderView::tempoValueWidth() const {
  const auto here = tempo_.at(std::max(0.0, playhead_));
  const std::string value = std::format("{:g} {}/{}", here.bpm, here.beats, here.unit);
  return std::round(std::max(ImGui::CalcTextSize(value.c_str()).x, ImGui::CalcTextSize("000.0 4/4").x) + ImGui::GetStyle().FramePadding.x * 2);
}

std::string RecorderView::renameReel(const std::string& wanted) {
  std::string name = wanted;
  while (!name.empty() && (name.front() == ' ')) name.erase(name.begin());
  while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
  if (name.empty()) return "A name, please";
  // What no folder can have on one of the systems: a reel may move to another computer.
  const bool control = std::ranges::any_of(name, [](unsigned char c) { return c < 0x20; });
  if (control || name.find_first_of("/\\:*?\"<>|") != std::string::npos || name.front() == '.')
    return "No / \\ : * ? \" < > | or leading dot, please";
  if (name == reelName_) return {};
  if (recording_) return "Not while recording";
  if (exporting_.valid() || livePass_.active()) return "Not while exporting";  // its files go into this folder
  // A different name only in upper/lower case is the same folder on macOS: allowed.
  const auto from = reelsDir_ / reelName_, to = reelsDir_ / name;
  std::error_code ec;
  const bool caseOnly = std::filesystem::exists(to, ec) && std::filesystem::equivalent(from, to, ec);
  if (std::filesystem::exists(to, ec) && !caseOnly) return "That name is taken";
  saveNow();
  if (std::filesystem::exists(from, ec)) {
    std::filesystem::rename(from, to, ec);
    if (ec) return ec.message();
  }
  reelName_ = name;
  return {};
}

std::string RecorderView::trashReel(const std::filesystem::path& dir) {
  const bool current = dir.filename().string() == reelName_;
  if (current && !deck_) return "No recorder";
  if (current && recording_) return "Not while recording";
  if (current && (exporting_.valid() || livePass_.active())) return "Not while exporting";
  std::error_code ec;
  // Gone: what couldn't be saved isn't saved again (it would bring the reel back) and doesn't keep
  // the next one from opening.
  auto letGo = [&] { deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { savedVersion_ = tape.version(); }); };
  if (current) {
    // Saved as it is (so what's in the Trash is whole), and the tape stopped, before it goes.
    (void)stopAndSave();  // not written (a full disk): it may go all the same, that is how room is made
    if (!std::filesystem::exists(dir, ec)) {  // never saved: nothing to move, a new reel instead
      letGo();
      newReel();
      return {};
    }
  }
  if (auto why = moveToTrash(dir.string()); !why.empty()) return why;
  if (current) {
    letGo();
    if (const auto reels = midi::listReels(reelsDir_); !reels.empty()) {
      openReel(reels.front());
    } else {
      newReel();
    }
  }
  // Said: the new reel after the last one may well have the same name ("Reel 1").
  return std::format("\"{}\" is in the {}", dir.filename().string(), kTrashName);
}

void RecorderView::drawEditTools() {
  const std::array<std::tuple<const char*, ui::Icon, Tool, const char*>, 2> tools{
      {{"##ptr", ui::Icon::Pointer, Tool::Select, "Select: click a clip on the top lane to select it, drag it to move it\n(in time or to another track). In the take lanes: drag a take by its tag\n(left end) to move it, also to another lane or track; drag its edge to trim it.\nDrag anywhere else in a take lane: a segment (Cmd+drag: one more; Cmd+click: in or out;\nShift+click: a range). Cmd+C, Cmd+X, Cmd+V: copy, cut, paste at the playhead.\nEdges snap to other takes, the markers and the playhead (hold Cmd: no snapping)"},
       {"##razor", ui::Icon::Razor, Tool::Razor, "Cut: click a take to cut it there\n(C cuts at the playhead)"}}};
  for (std::size_t i = 0; i < tools.size(); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const auto& [id, icon, tool, tip] = tools[i];
    if (ui::iconSegment(id, icon, tool_ == tool, theme::kControlOn, segPos(i, tools.size()))) tool_ = tool;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", forKeyboard(tip).c_str());
  }
  ImGui::SameLine(0, 6);
  const bool oneClip = segmentsClip().second != 0;
  ImGui::BeginDisabled(!oneClip);
  if (ui::iconSegment("##combine", ui::Icon::Combine, false, theme::kControlOn, ui::Seg::First)) combineSegments();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", forKeyboard(oneClip ? "Combine: the selected segments become the clip's comp, its one take.\nIts takes are deleted, and what was outside the segments with them"
                              : "Combine: select segments in one clip's take lanes first\n(drag in a take lane; Cmd+drag for one more)").c_str());
  ImGui::SameLine(0, 1);
  const bool segs = anySegmentSelected();
  ImGui::BeginDisabled(!selTake_ && !selClip_ && !segs);
  if (ui::iconSegment("##del", ui::Icon::Trash, false, theme::kControlOn, ui::Seg::Middle)) deleteSelected();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(segs ? "Delete the notes in the selected segments  (Backspace)" : "Delete the selected clip or take  (Backspace)");
  ImGui::SameLine(0, 1);
  ImGui::BeginDisabled(!canUndo_);
  if (ui::iconSegment("##undo", ui::Icon::Undo, false, theme::kControlOn, ui::Seg::Middle)) undo();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", forKeyboard("Undo the last take or edit  (Cmd+Z)").c_str());
  ImGui::SameLine(0, 1);
  ImGui::BeginDisabled(!canRedo_);
  if (ui::iconSegment("##redo", ui::Icon::Redo, false, theme::kControlOn, ui::Seg::Last)) redo();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", forKeyboard("Redo  (Cmd+Shift+Z)").c_str());
}

// ---------- the toolbar ----------

void RecorderView::drawReelMenu() {
  const float w = 128.0f;
  if (ui::dropButton("##reel", reelName_.empty() ? std::string("Reel") : reelName_, w, {.icon = ui::Icon::Tape}))
    ImGui::OpenPopup("##reels");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The reel: what's on the tape, saved by itself.\nNew, open, export, undo the last take; its name and tempo in project settings");
  Toolbar::popupBelowItem();
  if (ImGui::BeginPopup("##reels")) {
    if (ImGui::MenuItem("New reel")) newReel();
    if (ImGui::MenuItem("Undo the last take", menuKey("Cmd+Z").c_str(), false, canUndo_)) undo();
    if (ImGui::MenuItem(std::format("Show in {}", kFileManager).c_str(), nullptr, false, std::filesystem::exists(reelsDir_ / reelName_))) {
      saveNow();
      showInFinder((reelsDir_ / reelName_).string(), false);
    }
    if (ImGui::MenuItem("Export...", menuKey("Cmd+E").c_str(), false, !recording_)) showExport_ = true;
    if (ImGui::MenuItem("Project settings...", "name, tempo, click")) openProject("reel");
    if (ImGui::MenuItem(std::format("Move to {}", kTrashName).c_str(), nullptr, false, !recording_ && !exporting_.valid() && !livePass_.active()))
      note(trashReel(reelsDir_ / reelName_));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("This reel's folder goes to the %s (put it back from there);\nthe newest other reel opens", kTrashName);
    const auto reels = midi::listReels(reelsDir_);
    if (!reels.empty()) {
      ImGui::Separator();
      ImGui::TextDisabled("Open");
      std::optional<std::filesystem::path> trash;
      for (const auto& r : reels) {
        const auto name = r.filename().string();
        const bool current = name == reelName_;
        ImGui::PushID(name.c_str());
        const float rowY = ImGui::GetCursorPosY(), rowEnd = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::MenuItem(name.c_str(), nullptr, current) && !current) {
          openReel(r);
        }
        // A trash can at the row's end while the mouse is on the row: the open reel's too (the
        // last one left has no other row; trashReel() opens the newest other, or a new one).
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem) && (!current || (!recording_ && !exporting_.valid() && !livePass_.active()))) {
          const float h = ImGui::GetTextLineHeight() + 2.0f;
          ImGui::SameLine(rowEnd - h);
          ImGui::SetCursorPosY(rowY - 1.0f);
          const ImVec2 a = ImGui::GetCursorScreenPos();
          if (ImGui::InvisibleButton("##trash", ImVec2(h, h))) trash = r;
          const bool hot = ImGui::IsItemHovered();
          ui::drawIcon(ImGui::GetWindowDrawList(), ui::Icon::Trash, ImVec2(a.x + h * 0.5f, a.y + h * 0.5f), h,
                       hot ? theme::kStateWarning : ImGui::GetColorU32(ImGuiCol_TextDisabled));
          if (hot)
            ImGui::SetTooltip(current ? "Move \"%s\" to the %s; the newest other reel opens (or a new one)" : "Move \"%s\" to the %s", name.c_str(),
                              kTrashName);
        }
        ImGui::PopID();
      }
      if (trash) note(trashReel(*trash));
    }
    ImGui::EndPopup();
  }
}

void RecorderView::drawToolbar(Toolbar& tb) {
  const Drawing drawing(*this);
  tb.beginGroup("REEL", 128.0f + ui::iconSegmentWidth() + 4.0f);
  drawReelMenu();
  ImGui::SameLine(0, 4);
  ImGui::BeginDisabled(recording_);
  if (ui::iconSegment("##export", ui::Icon::Export, false, theme::kControlOn, ui::Seg::Only)) showExport_ = true;
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", forKeyboard("Export  (Cmd+E)\nThe MIDI tracks as a MIDI file, or the audio as a mix or stems:\nWAV, FLAC, MP3 or OGG").c_str());
  tb.endGroup();
  const float seg = ui::iconSegmentWidth();
  tb.beginGroup("TRANSPORT", seg * 6 + 5);
  struct Btn {
    const char* id;
    ui::Icon icon;
    bool on;
    ImU32 onColor;
    const char* tip;
  };
  const Btn buttons[] = {
      {"##rew", ui::Icon::Rewind, false, theme::kControlOn,
       tempo_.bars ? "Back a bar  (,)\nHold: faster and faster\nShift: to the start  ·  Option: the marker before"
                   : "Wind back 5 s  (,)\nHold: faster and faster\nShift: to the start  ·  Option: the marker before"},
      {"##fwd", ui::Icon::Forward, false, theme::kControlOn,
       tempo_.bars ? "Forward a bar  (.)\nHold: faster and faster\nShift: to the end (the last note)  ·  Option: the next marker"
                   : "Wind forward 5 s  (.)\nHold: faster and faster\nShift: to the end (the last note)  ·  Option: the next marker"},
      {"##stop", ui::Icon::Stop, false, theme::kControlOn, "Stop  (Space)\nWhen stopped: back to the start  (Home)"},
      {"##play", ui::Icon::Play, playing_ && !recording_, theme::kStateOn, "Play; again: pause  (Space)"},
      {"##rec", ui::Icon::Record, recording_, theme::kStateRecord, "Record on the tracks marked with the red dot  (R)"},
      {"##loop", ui::Icon::Loop, markers_.loop, theme::kSurfaceMark,
       "Loop: play and record go round between the left and right markers  (L)\n"
       "Markers: I = left, O = right (X-Touch: MARKER, Shift+MARKER), or drag them on the ruler.\n"
       "Recording in a loop makes a take each time round."},
  };
  for (std::size_t i = 0; i < std::size(buttons); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const auto& b = buttons[i];
    const bool clicked = ui::iconSegment(b.id, b.icon, b.on, b.onColor, segPos(i, std::size(buttons)));
    if (i < 2) {  // << >>: on press, repeating while held
      const auto& io = ImGui::GetIO();
      if (ImGui::IsItemActivated())
        windPress(i == 0 ? -1 : 1, io.KeyShift ? WindTo::End : io.KeyAlt ? WindTo::Marker : WindTo::Step);
      if (ImGui::IsItemDeactivated()) windRelease();
    } else if (clicked) {
      switch (i) {
        case 2: stop(); break;
        case 3: playStop(); break;
        case 4: record(); break;
        default: toggleLoop(); break;
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", b.tip);
  }
  tb.endGroup();

  // How recording starts: the click and tempo, the pre-roll, ARMED (icons, their values beside).
  const std::string armedValue = std::format("{:.0f}", armedSeconds_);
  const std::string countValue = preRollBars_ > 0 ? std::format("{} bar{}", preRollBars_, preRollBars_ == 1 ? "" : "s")
                                 : preRoll_ > 0  ? std::format("{:.0f}", preRoll_)
                                                 : std::string();
  tb.beginGroup("TEMPO", ui::iconSegmentWidth() + 1.0f + tempoValueWidth() + 6.0f + ui::iconSegmentWidth(armedValue.c_str()) +
                             (countValue.empty() ? ui::iconSegmentWidth() : ui::iconSegmentWidth(countValue.c_str())) + 6.0f);
  drawTempo();
  ImGui::SameLine(0, 6);
  if (ui::iconSegment("##preroll", ui::Icon::PreRoll, countValue.c_str(), countdown_ > 0, theme::kStateRecord, ui::Seg::Only))
    ImGui::OpenPopup("##preroll");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(preRollBars_ > 0 ? "Pre-roll: a count-in of %.1f seconds (bars at the tempo; the click counts it).\n\n"
                                         "Record with the tape stopped starts the tape this long before the playhead\n"
                                         "and punches in at the playhead. Notes you play before are kept as the take's start."
                      : preRoll_ > 0 ? "Pre-roll: %.0f seconds.  Click to change.\n\n"
                                     "Record with the tape stopped starts the tape this long before the playhead\n"
                                     "and punches in at the playhead. Notes you play before are kept as the take's start."
                                   : "Pre-roll: off.  Click to set it.\n\n"
                                     "Record with the tape stopped starts the tape some seconds before the playhead\n"
                                     "and punches in at the playhead. Notes you play before are kept as the take's start.",
                      preRoll_);
  Toolbar::popupBelowItem();
  if (ImGui::BeginPopup("##preroll")) {
    for (const int bars : {1, 2})  // a count-in, in time with the click
      if (ImGui::MenuItem(std::format("{} bar{} ({:.1f} s at {:g} BPM)", bars, bars == 1 ? "" : "s", bars * tempo_.barSeconds(std::max(0.0, playhead_)), tempo_.at(std::max(0.0, playhead_)).bpm).c_str(),
                          nullptr, preRollBars_ == bars)) {
        preRollBars_ = bars;
        preRoll_ = bars * tempo_.barSeconds(std::max(0.0, playhead_));
        saveSettings();
      }
    ImGui::Separator();
    for (const double v : {0.0, 1.0, 2.0, 3.0, 4.0, 6.0, 8.0})
      if (ImGui::MenuItem(v > 0 ? std::format("{:.0f} seconds", v).c_str() : "Off", nullptr, preRollBars_ == 0 && preRoll_ == v)) {
        preRollBars_ = 0;
        preRoll_ = v;
        saveSettings();
      }
    ImGui::EndPopup();
  }
  ImGui::SameLine(0, 6);
  if (ui::iconSegment("##armed", ui::Icon::Armed, armedValue.c_str(), armed_, theme::kStateArmed, ui::Seg::Only)) toggleArmed();
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##armedlen");
  if (ImGui::BeginPopup("##armedlen")) {
    ImGui::TextDisabled("ARMED keeps the last");
    for (const double v : {10.0, 15.0, 30.0, 60.0, 120.0})
      if (ImGui::MenuItem(std::format("{:.0f} seconds", v).c_str(), nullptr, armedSeconds_ == v)) {
        armedSeconds_ = v;
        saveSettings();
      }
    ImGui::EndPopup();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("ARMED (%s): Tormix keeps the last %.0f seconds of every MIDI track\n"
                      "and of every audio track marked to record.\n"
                      "Record then starts %.0f seconds back; Record and Stop keeps what you just played.  (Shift+R)\n"
                      "Right-click: how many seconds",
                      armed_ ? "on" : "off", armedSeconds_, armedSeconds_);
  // Recording over takes: replace (as tape) or overdub.
  ImGui::SameLine(0, 6);
  if (ui::iconSegment("##overdub", ui::Icon::Overdub, overdub_, theme::kControlOn, ui::Seg::Only)) {
    overdub_ = !overdub_;
    saveSettings();
    note(overdub_ ? "Overdub: a recording over takes silences them only where you play"
                  : "Replace: a recording over takes silences them from Record to Stop, as tape");
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(overdub_ ? "Overdub (on): recording over takes silences them only where you play.\nClick: replace"
                               : "Replace (overdub off): recording over takes silences them from Record to Stop, as tape.\nClick: overdub");
  tb.endGroup();

  // The counter, like a tape machine's: minutes, seconds, tenths; in bars: bar.beat.16th.
  // Clicking it switches the reel between free (seconds) and bars.
  const float cw = ImGui::CalcTextSize("00:00.0").x * 1.4f + 12.0f;
  const float zw = ui::segmentWidth(" - ") * 2 + 1;
  tb.beginGroup("TIME", cw + 6.0f + zw);
  {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + cw, p.y + h), theme::kSurfaceWell, theme::kRadiusFrame);
    // In a pre-roll, the time to the punch-in, running smoothly up to it.
    std::string text;
    if (countdown_ > 0) {
      text = std::format("-{:.1f}", countdown_);
    } else if (tempo_.bars) {
      const double at = std::max(0.0, playhead_);
      const auto [bar, beat] = tempo_.barBeat(at);
      const int subs = std::max(1, 16 / tempo_.at(at).unit);
      const double b = tempo_.beatAt(at);
      text = std::format("{}.{}.{}", bar, beat, static_cast<int>(std::max(0.0, b - std::floor(b + 1e-9)) * subs) + 1);
    } else {
      text = clock(std::max(0.0, playhead_));
    }
    ImFont* f = ImGui::GetFont();
    const float size = ImGui::GetFontSize() * 1.25f;
    const ImVec2 ts = f->CalcTextSizeA(size, FLT_MAX, 0, text.c_str());
    dl->AddText(f, size, ImVec2(p.x + (cw - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f),
                recording_ ? theme::kStateRecord : playing_ ? theme::kStateOnText : theme::kText, text.c_str());
    if (ImGui::InvisibleButton("##counter", ImVec2(cw, h))) toggleBars();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", tempo_.bars ? std::format("Where the tape is: bar, beat, 16th ({})\nClick: free, in seconds", clock(std::max(0.0, playhead_))).c_str()
                                          : "Where the tape is: minutes, seconds, tenths\nClick: bars and beats (the tempo's grid)");
  }
  ImGui::SameLine(0, 6);
  if (ui::segment(" - ##zo", false, theme::kControlOn, ui::Seg::First)) zoomBy(1.0 / 1.5);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom out (mouse wheel over the tracks; on the X-Touch: ZOOM, then the jog wheel)");
  ImGui::SameLine(0, 1);
  if (ui::segment(" + ##zi", false, theme::kControlOn, ui::Seg::Last)) zoomBy(1.5);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom in (mouse wheel over the tracks; on the X-Touch: ZOOM, then the jog wheel)");
  tb.endGroup();

  tb.beginGroup("EDIT", ui::iconSegmentWidth() * 5 + 10);
  drawEditTools();
  tb.endGroup();
}

}  // namespace tormix::desktop
