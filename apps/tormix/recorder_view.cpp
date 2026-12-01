#include "recorder_view.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>

#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {
namespace {

constexpr float kHeaderWidth = 200.0f;
constexpr float kRulerHeight = 24.0f;
constexpr float kLaneHeight = 54.0f;
constexpr float kSplitter = 6.0f;
constexpr float kVelocityHeight = 46.0f;

ImU32 withAlpha(ImU32 c, float a) {
  const auto alpha = static_cast<ImU32>(std::clamp(a, 0.0f, 1.0f) * static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF));
  return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

std::string clock(double t, bool tenths = true) {
  t = std::max(0.0, t);
  const int m = static_cast<int>(t / 60.0);
  const double s = t - m * 60.0;
  return tenths ? std::format("{:02}:{:04.1f}", m, s) : std::format("{}:{:02}", m, static_cast<int>(s));
}

std::string noteName(int pitch) {
  static constexpr const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::format("{}{}", kNames[pitch % 12], pitch / 12 - 1);  // C4 = 60, as Cubase and Roland
}

bool blackKey(int pitch) {
  const int k = pitch % 12;
  return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
}

// A small, repeatable random sequence per track, so the made-up reel looks the same each frame.
struct Rng {
  std::uint32_t s;
  explicit Rng(std::uint32_t seed) : s(seed ? seed : 1) {}
  float next() {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<float>(s & 0xFFFFFF) / static_cast<float>(0x1000000);
  }
};

}  // namespace

// ---------- the made-up reel ----------

void RecorderView::makeDemoNotes(Track& t, std::size_t index) {
  Rng r(static_cast<std::uint32_t>(std::hash<std::string>{}(t.id)));
  t.notes.clear();
  // Played, not on a grid: phrases with gaps, timing that drifts a little.
  const int style = static_cast<int>(index % 3);
  double time = 2.0 + r.next() * 3.0;
  while (time < 170.0) {
    const double phrase = 12.0 + r.next() * 20.0;
    const double end = std::min(170.0, time + phrase);
    while (time < end) {
      if (style == 0) {  // piano: a chord in the left hand, a few notes on top
        const int root = 48 + static_cast<int>(r.next() * 7.0f);
        const double len = 0.9 + r.next() * 1.2;
        for (const int iv : {0, 4, 7})
          t.notes.push_back({time + r.next() * 0.02, len, root + iv, 60 + static_cast<int>(r.next() * 40.0f)});
        for (int i = 0; i < 3; ++i)
          t.notes.push_back({time + i * len / 3.0 + r.next() * 0.05, len / 3.2, 67 + static_cast<int>(r.next() * 12.0f),
                             70 + static_cast<int>(r.next() * 50.0f)});
        time += len + r.next() * 0.2;
      } else if (style == 1) {  // pad: long held chords
        const int root = 55 + static_cast<int>(r.next() * 5.0f);
        const double len = 3.5 + r.next() * 3.0;
        for (const int iv : {0, 3, 7, 10}) t.notes.push_back({time, len, root + iv, 50 + static_cast<int>(r.next() * 30.0f)});
        time += len + 0.1;
      } else {  // bass: single notes, low
        const double len = 0.25 + r.next() * 0.5;
        t.notes.push_back({time, len, 33 + static_cast<int>(r.next() * 12.0f), 80 + static_cast<int>(r.next() * 40.0f)});
        time += len + r.next() * 0.3;
      }
    }
    time += 4.0 + r.next() * 10.0;  // a pause between phrases
  }
  t.lowPitch = 127;
  t.highPitch = 0;
  for (const auto& n : t.notes) {
    t.lowPitch = std::min(t.lowPitch, n.pitch);
    t.highPitch = std::max(t.highPitch, n.pitch);
  }
  if (t.notes.empty()) t.lowPitch = 48, t.highPitch = 72;
}

void RecorderView::setMidiTracks(const std::vector<MidiTrackRef>& refs) {
  // The MIDI view decides the MIDI tracks: follow it, keeping what each lane holds.
  std::vector<Track> next;
  std::size_t i = 0;
  for (const auto& ref : refs) {
    auto it = std::ranges::find_if(tracks_, [&](const Track& t) { return t.kind == Track::Kind::Midi && t.id == ref.id; });
    Track t;
    if (it != tracks_.end()) t = std::move(*it);
    else {
      t.id = ref.id;
      t.record = i == 0;
      makeDemoNotes(t, i);
    }
    t.name = ref.name;
    t.source = ref.output.empty() ? std::string("MIDI") : ref.output;
    t.color = ref.color;
    next.push_back(std::move(t));
    ++i;
  }
  for (auto& t : tracks_)
    if (t.kind == Track::Kind::Audio) next.push_back(std::move(t));
  tracks_ = std::move(next);
  if (!selectedTrack() && !tracks_.empty()) selected_ = tracks_.front().id;
}

RecorderView::Track* RecorderView::selectedTrack() {
  auto it = std::ranges::find(tracks_, selected_, &Track::id);
  return it == tracks_.end() ? nullptr : &*it;
}

// ---------- transport ----------

void RecorderView::playStop() {
  if (playing_) {
    playing_ = recording_ = false;
  } else {
    playing_ = true;
  }
}

void RecorderView::stop() {
  if (playing_) playing_ = recording_ = false;
  else home();
}

bool RecorderView::recordMarked(const std::string& id) const {
  const auto it = std::ranges::find(tracks_, id, &Track::id);
  return it != tracks_.end() && it->record;
}

void RecorderView::toggleRecordMark(const std::string& id) {
  if (auto it = std::ranges::find(tracks_, id, &Track::id); it != tracks_.end()) it->record = !it->record;
}

bool RecorderView::onTape(const std::string& id) const { return std::ranges::contains(tracks_, id, &Track::id); }

double RecorderView::recordedSeconds(const Track& t) {
  if (t.kind == Track::Kind::Audio) return static_cast<double>(t.peaks.size()) / kPeakRate;
  double end = 0;
  for (const auto& n : t.notes) end = std::max(end, n.start + n.length);
  return end;
}

bool RecorderView::hasRecording(const std::string& id) const {
  const auto it = std::ranges::find(tracks_, id, &Track::id);
  return it != tracks_.end() && recordedSeconds(*it) > 0;
}

void RecorderView::addAudio(const std::string& id, const std::string& name, const std::string& source) {
  if (onTape(id)) return;
  Track t;
  t.kind = Track::Kind::Audio;
  t.id = id;
  t.name = name;
  t.source = source;
  tracks_.push_back(std::move(t));
}

void RecorderView::removeTrack(const std::string& id) {
  const auto it = std::ranges::find(tracks_, id, &Track::id);
  if (it == tracks_.end() || it->kind != Track::Kind::Audio) return;
  if (selected_ == id) selected_.clear();
  tracks_.erase(it);
}

void RecorderView::renameAudio(const std::string& id, const std::string& name) {
  if (auto it = std::ranges::find(tracks_, id, &Track::id); it != tracks_.end()) it->name = name;
}

void RecorderView::record() {
  if (recording_) {
    recording_ = false;  // REC again: stop recording, keep playing (punch out)
    return;
  }
  recording_ = playing_ = true;
}

void RecorderView::toggleArmed() { armed_ = !armed_; }

void RecorderView::home() {
  playhead_ = 0;
  scroll_ = 0;
}

void RecorderView::wind(double seconds) { playhead_ = std::clamp(playhead_ + seconds, 0.0, length_); }

void RecorderView::update(double dt) {
  if (!playing_) return;
  playhead_ += dt;
  if (recording_) length_ = std::max(length_, playhead_);
  else if (playhead_ >= length_) {
    playhead_ = length_;
    playing_ = false;
  }
}

// ---------- drawing ----------

void RecorderView::drawToolbar(Toolbar& tb) {
  const float seg = ui::iconSegmentWidth();
  tb.beginGroup("TRANSPORT", seg * 5 + 4);
  struct Btn {
    const char* id;
    ui::Icon icon;
    bool on;
    ImU32 onColor;
    const char* tip;
  };
  const Btn buttons[] = {
      {"##rew", ui::Icon::Rewind, false, theme::kControlOn, "Wind back 5 s  (,)"},
      {"##fwd", ui::Icon::Forward, false, theme::kControlOn, "Wind forward 5 s  (.)"},
      {"##stop", ui::Icon::Stop, false, theme::kControlOn, "Stop  (Space)\nWhen stopped: back to the start  (Home)"},
      {"##play", ui::Icon::Play, playing_ && !recording_, theme::kStateOn, "Play; again: pause  (Space)"},
      {"##rec", ui::Icon::Record, recording_, theme::kStateRecord, "Record on the tracks marked with the red dot  (R)"},
  };
  for (std::size_t i = 0; i < std::size(buttons); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const auto& b = buttons[i];
    if (ui::iconSegment(b.id, b.icon, b.on, b.onColor, segPos(i, std::size(buttons)))) {
      switch (i) {
        case 0: wind(-5); break;
        case 1: wind(5); break;
        case 2: stop(); break;
        case 3: playStop(); break;
        default: record(); break;
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", b.tip);
  }
  tb.endGroup();

  const std::string armedLabel = std::format("ARMED {:.0f} s", armedSeconds_);
  tb.beginGroup("ARMED", ui::segmentWidth(armedLabel.c_str()));
  if (ui::segment(armedLabel.c_str(), armed_, theme::kStateArmed, ui::Seg::Only)) toggleArmed();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("ARMED: Tormix keeps the last %.0f seconds of every MIDI track.\n"
                      "Record then starts %.0f seconds back; Record and Stop keeps what you just played.  (Shift+R)",
                      armedSeconds_, armedSeconds_);
  tb.endGroup();

  // The counter, like a tape machine's: minutes, seconds, tenths.
  const float cw = ImGui::CalcTextSize("00:00.0").x * 1.6f + 16.0f;
  tb.beginGroup("TIME", cw);
  {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + cw, p.y + h), theme::kSurfaceWell, theme::kRadiusFrame);
    const auto text = clock(playhead_);
    ImFont* f = ImGui::GetFont();
    const float size = ImGui::GetFontSize() * 1.25f;
    const ImVec2 ts = f->CalcTextSizeA(size, FLT_MAX, 0, text.c_str());
    dl->AddText(f, size, ImVec2(p.x + (cw - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f),
                recording_ ? theme::kStateRecord : playing_ ? theme::kStateOnText : theme::kText, text.c_str());
    ImGui::Dummy(ImVec2(cw, h));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Where the tape is: minutes, seconds, tenths");
  }
  tb.endGroup();

  tb.beginGroup("ZOOM", ui::segmentWidth(" - ") * 2 + 1);
  if (ui::segment(" - ##zo", false, theme::kControlOn, ui::Seg::First)) zoom_ = std::max(1.0, zoom_ / 1.5);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom out (Cmd + mouse wheel over the tracks)");
  ImGui::SameLine(0, 1);
  if (ui::segment(" + ##zi", false, theme::kControlOn, ui::Seg::Last)) zoom_ = std::min(400.0, zoom_ * 1.5);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom in (Cmd + mouse wheel over the tracks)");
  tb.endGroup();
}

void RecorderView::zoomAround(float factor, float mouseX, float x0) {
  const double at = xToTime(mouseX, x0);
  zoom_ = std::clamp(zoom_ * factor, 1.0, 400.0);
  scroll_ = std::max(0.0, at - (mouseX - x0) / zoom_);
}

void RecorderView::handleTimeArea(const char* id, ImVec2 a, ImVec2 b, float x0, Track* lane) {
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
  if (ImGui::IsItemActive()) {  // click or drag: the playhead follows the mouse
    playhead_ = std::clamp(xToTime(ImGui::GetIO().MousePos.x, x0), 0.0, length_);
    if (lane) selected_ = lane->id;
  }
  if (ImGui::IsItemHovered()) {
    const auto& io = ImGui::GetIO();
    if ((io.KeySuper || io.KeyCtrl) && io.MouseWheel != 0.0f) zoomAround(io.MouseWheel > 0 ? 1.15f : 1.0f / 1.15f, io.MousePos.x, x0);
    else if (io.MouseWheelH != 0.0f || (io.KeyShift && io.MouseWheel != 0.0f))
      scroll_ = std::max(0.0, scroll_ - (io.MouseWheelH != 0.0f ? io.MouseWheelH : io.MouseWheel) * 40.0 / zoom_);
  }
}

void RecorderView::drawRuler(ImDrawList* dl, ImVec2 a, ImVec2 b) {
  dl->AddRectFilled(a, b, theme::kSurfacePanel);
  // A label every `step` seconds, at least ~70 px apart; minor ticks between.
  static constexpr double kSteps[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
  double step = kSteps[std::size(kSteps) - 1];
  for (const double s : kSteps)
    if (s * zoom_ >= 70.0) {
      step = s;
      break;
    }
  const double minor = step >= 60 ? step / 4 : step / 5;
  const double t0 = std::floor(scroll_ / minor) * minor;
  dl->PushClipRect(a, b, true);
  for (double t = t0; timeToX(t, a.x) < b.x; t += minor) {
    const float x = timeToX(t, a.x);
    const bool major = std::fmod(t + 1e-6, step) < 1e-3;
    dl->AddLine(ImVec2(x, b.y - (major ? 9.0f : 4.0f)), ImVec2(x, b.y), major ? theme::kTextCaption : theme::kBorderDivider);
    if (major) dl->AddText(ImVec2(x + 3, a.y + 3), theme::kTextCaption, clock(t, false).c_str());
  }
  dl->PopClipRect();
}

void RecorderView::drawLaneContent(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b, bool large) {
  const ImU32 col = t.color ? fromRgb(t.color) : t.kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
  const float alpha = t.mute ? 0.35f : 1.0f;
  dl->PushClipRect(a, b, true);
  if (t.kind == Track::Kind::Midi) {
    const float velH = large ? kVelocityHeight : 0.0f;
    const float pad = large ? 0.0f : 6.0f;
    const int low = t.lowPitch - (large ? 2 : 0), high = t.highPitch + (large ? 2 : 0);
    const float rows = static_cast<float>(high - low + 1);
    const float top = a.y + pad, bottom = b.y - pad - velH;
    const float rowH = (bottom - top) / rows;
    if (large) {
      // A row per key, darker for the black keys; a line at every C.
      for (int p = low; p <= high; ++p) {
        const float y1 = bottom - static_cast<float>(p - low) * rowH, y0 = y1 - rowH;
        if (blackKey(p)) dl->AddRectFilled(ImVec2(a.x, y0), ImVec2(b.x, y1), theme::kSurfaceSlot);
        if (p % 12 == 0) dl->AddLine(ImVec2(a.x, y1), ImVec2(b.x, y1), theme::kBorderDivider);
      }
      dl->AddRectFilled(ImVec2(a.x, b.y - velH), b, theme::kSurfaceSlot);
      dl->AddLine(ImVec2(a.x, b.y - velH), ImVec2(b.x, b.y - velH), theme::kBorderDivider);
    }
    for (const auto& n : t.notes) {
      const float x0 = timeToX(n.start, a.x), x1 = std::max(x0 + 2.0f, timeToX(n.start + n.length, a.x));
      if (x1 < a.x || x0 > b.x) continue;
      const float y1 = bottom - static_cast<float>(n.pitch - low) * rowH;
      const float y0 = y1 - std::max(2.0f, rowH - (large ? 1.0f : 0.0f));
      const float v = 0.45f + 0.55f * static_cast<float>(n.velocity) / 127.0f;
      dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), withAlpha(col, v * alpha), large ? 2.0f : 1.0f);
      if (large) {
        const float vh = (velH - 6.0f) * static_cast<float>(n.velocity) / 127.0f;
        dl->AddRectFilled(ImVec2(x0, b.y - 2.0f - vh), ImVec2(x0 + 3.0f, b.y - 2.0f), withAlpha(col, v * alpha));
      }
    }
  } else {
    // The waveform: the loudest level in each pixel column, mirrored around the middle.
    const float mid = (a.y + b.y) * 0.5f, half = (b.y - a.y) * 0.5f - (large ? 8.0f : 4.0f);
    if (large)
      for (const float db : {-6.0f, -12.0f}) {
        const float h = half * std::pow(10.0f, db / 20.0f);
        dl->AddLine(ImVec2(a.x, mid - h), ImVec2(b.x, mid - h), theme::kSurfaceSlot);
        dl->AddLine(ImVec2(a.x, mid + h), ImVec2(b.x, mid + h), theme::kSurfaceSlot);
      }
    dl->AddLine(ImVec2(a.x, mid), ImVec2(b.x, mid), theme::kBorderDivider);
    if (t.peaks.empty()) dl->AddText(ImVec2(a.x + 12.0f, mid - ImGui::GetFontSize() - 4.0f), theme::kTextCaption, "Nothing recorded yet");
    const auto n = t.peaks.size();
    for (float x = a.x; x < b.x; x += 1.0f) {
      const double t0 = xToTime(x, a.x), t1 = xToTime(x + 1.0f, a.x);
      auto i0 = static_cast<std::ptrdiff_t>(t0 * kPeakRate), i1 = static_cast<std::ptrdiff_t>(t1 * kPeakRate) + 1;
      i0 = std::max<std::ptrdiff_t>(0, i0);
      i1 = std::min<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(n), i1);
      float p = 0.0f;
      for (auto i = i0; i < i1; ++i) p = std::max(p, t.peaks[static_cast<std::size_t>(i)]);
      if (p > 0.004f) dl->AddLine(ImVec2(x, mid - p * half), ImVec2(x, mid + p * half), withAlpha(col, alpha));
    }
  }
  dl->PopClipRect();
}

void RecorderView::drawPianoKeys(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b) {
  const int low = t.lowPitch - 2, high = t.highPitch + 2;
  const float bottom = b.y - kVelocityHeight;
  const float rowH = (bottom - a.y) / static_cast<float>(high - low + 1);
  const float keyX = b.x - 46.0f;
  dl->PushClipRect(a, b, true);
  for (int p = low; p <= high; ++p) {
    const float y1 = bottom - static_cast<float>(p - low) * rowH, y0 = y1 - rowH;
    // Like a keyboard turned on its side: white keys full width, black keys shorter.
    dl->AddRectFilled(ImVec2(keyX, y0), ImVec2(b.x, y1), theme::kKeyWhite);
    if (blackKey(p)) dl->AddRectFilled(ImVec2(keyX, y0), ImVec2(keyX + (b.x - keyX) * 0.6f, y1), theme::kKeyBlack);
    else if (p % 12 == 0 || p % 12 == 5) dl->AddLine(ImVec2(keyX, y1), ImVec2(b.x, y1), theme::kKeyOutline);  // B|C, E|F
    if (p % 12 == 0) {
      const auto name = noteName(p);
      dl->AddText(ImVec2(keyX - ImGui::CalcTextSize(name.c_str()).x - 6.0f, y1 - ImGui::GetFontSize() * 0.5f - rowH * 0.5f),
                  theme::kTextCaption, name.c_str());
    }
  }
  dl->AddText(ImVec2(a.x + 8.0f, b.y - kVelocityHeight + 6.0f), theme::kTextCaption, "Velocity");
  dl->PopClipRect();
}

void RecorderView::drawTrackHeader(Track& t, ImVec2 a, ImVec2 b) {
  auto* dl = ImGui::GetWindowDrawList();
  const bool sel = t.id == selected_;
  dl->AddRectFilled(a, b, sel ? theme::kSurfaceFloating : theme::kSurfacePanel);
  const ImU32 col = t.color ? fromRgb(t.color) : t.kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
  dl->AddRectFilled(a, ImVec2(a.x + 4.0f, b.y), col);
  const float pad = 10.0f;
  dl->AddText(ImVec2(a.x + pad + 2.0f, a.y + 8.0f), t.mute ? theme::kTextMuted : theme::kText, t.name.c_str());
  const std::string src = std::format("{}  {}", t.kind == Track::Kind::Midi ? "MIDI" : "Audio", t.source);
  dl->PushClipRect(a, ImVec2(b.x - 60.0f, b.y), true);
  dl->AddText(ImVec2(a.x + pad + 2.0f, a.y + 28.0f), theme::kTextCaption, src.c_str());
  dl->PopClipRect();
  // Record (red dot) and Mute, at the right. Submitted before the header's own click area,
  // which would otherwise take their clicks.
  const float bs = 22.0f, y = (a.y + b.y) * 0.5f - bs * 0.5f;
  const std::string id = t.id;
  ImGui::SetCursorScreenPos(ImVec2(b.x - 2 * bs - 12.0f, y));
  const bool recClicked = ImGui::InvisibleButton("##rec", ImVec2(bs, bs));
  const bool recHover = ImGui::IsItemHovered();
  if (recHover)
    ImGui::SetTooltip(t.record ? "Records when you press Record (click: no longer)" : "Click to record on this track when you press Record");
  {
    const ImVec2 c(b.x - 1.5f * bs - 12.0f, y + bs * 0.5f);
    dl->AddCircleFilled(c, bs * 0.5f, recHover ? theme::kControlButtonHover : theme::kControlButton, 20);
    if (t.record) dl->AddCircleFilled(c, bs * 0.3f, recording_ ? theme::kStateRecord : withAlpha(theme::kStateRecord, 0.8f), 16);
    else dl->AddCircle(c, bs * 0.3f, theme::kTextMuted, 16, 1.5f);
  }
  ImGui::SetCursorScreenPos(ImVec2(b.x - bs - 6.0f, y));
  if (ImGui::InvisibleButton("##mute", ImVec2(bs, bs))) t.mute = !t.mute;
  const bool muteHover = ImGui::IsItemHovered();
  if (muteHover) ImGui::SetTooltip(t.mute ? "Muted when playing back (click: unmute)" : "Mute when playing back");
  {
    const ImVec2 p0(b.x - bs - 6.0f, y), p1(b.x - 6.0f, y + bs);
    dl->AddRectFilled(p0, p1, t.mute ? theme::kStateMute : muteHover ? theme::kControlButtonHover : theme::kControlButton,
                      theme::kRadiusFrame);
    const ImVec2 ts = ImGui::CalcTextSize("M");
    dl->AddText(ImVec2((p0.x + p1.x - ts.x) * 0.5f, (p0.y + p1.y - ts.y) * 0.5f), t.mute ? theme::kTextOnLit : theme::kText, "M");
  }
  // The rest of the header: select the track; right-click for its menu.
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##hdr", ImVec2(b.x - a.x, b.y - a.y));
  if (ImGui::IsItemClicked()) selected_ = id;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: show it below.  Right-click: more");
  if (ImGui::BeginPopupContextItem("##hdrmenu")) {
    ImGui::TextDisabled("%s", t.name.c_str());
    if (t.kind == Track::Kind::Midi) {
      ImGui::TextDisabled("A MIDI track: it is here while it is in the MIDI view");
    } else if (ImGui::MenuItem("Remove from the recorder")) {
      if (recordedSeconds(t) > 0) removeAsk_ = id;  // it holds a recording: ask first
      else removeTrack(id);
    }
    ImGui::EndPopup();
  }
  if (sel) dl->AddRect(a, b, theme::kSelectPrimary, 0.0f, 0, 1.5f);
  // Last: toggling may remove this track (an empty audio track), so `t` is not used after.
  if (recClicked) toggleRecordMark(id);
}

void RecorderView::drawAddAudio(ImVec2 a, ImVec2 b) {
  ImGui::SetCursorScreenPos(ImVec2(b.x - 112.0f, a.y + 1.0f));
  if (ImGui::SmallButton("+ Audio track")) ImGui::OpenPopup("##addaudio");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Put a mixer channel on the tape, as an audio track");
  if (ImGui::BeginPopup("##addaudio")) {
    ImGui::TextDisabled("Mixer channels");
    const auto choices = audioChoices ? audioChoices() : std::vector<AudioChoice>{};
    if (choices.empty()) ImGui::TextDisabled("No mixer connected");
    for (const auto& c : choices) {
      const bool here = onTape(c.id);
      if (ImGui::MenuItem(c.name.c_str(), c.source.c_str(), here, !here)) addAudio(c.id, c.name, c.source);
    }
    ImGui::EndPopup();
  }
}

void RecorderView::drawRemoveAsk() {
  if (removeAsk_.empty()) return;
  const auto it = std::ranges::find(tracks_, removeAsk_, &Track::id);
  if (it == tracks_.end()) {
    removeAsk_.clear();
    return;
  }
  if (!ImGui::IsPopupOpen("##removeask")) ImGui::OpenPopup("##removeask");
  if (ImGui::BeginPopupModal("##removeask", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
    ImGui::Text("Remove %s and delete its recording (%s)?", it->name.c_str(), clock(recordedSeconds(*it), false).c_str());
    ImGui::TextDisabled("This can't be undone.");
    if (ImGui::Button("Remove and delete")) {
      removeTrack(removeAsk_);
      removeAsk_.clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Keep it") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      removeAsk_.clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void RecorderView::drawBody(float height) {
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x;
  const float x0 = origin.x + kHeaderWidth;  // where time starts
  const float x1 = origin.x + width;
  auto* dl = ImGui::GetWindowDrawList();
  editorHeight_ = std::clamp(editorHeight_, 140.0f, std::max(140.0f, height - kRulerHeight - kLaneHeight * 2 - kSplitter));
  const float topH = height - editorHeight_ - kSplitter;
  // Keep the playhead in view while the tape runs.
  if (playing_ && timeToX(playhead_, x0) > x1 - 40.0f) scroll_ = playhead_ - (x1 - x0) * 0.1 / zoom_;

  auto playheadLine = [&](ImDrawList* d, float yA, float yB) {
    const float x = timeToX(playhead_, x0);
    if (x < x0 || x > x1) return;
    d->AddLine(ImVec2(x, yA), ImVec2(x, yB), recording_ ? theme::kStateRecord : theme::kText, 1.5f);
  };
  auto armedBand = [&](ImDrawList* d, float yA, float yB) {
    if (!armed_) return;
    const float a = std::max(x0, timeToX(playhead_ - armedSeconds_, x0)), b = std::min(x1, timeToX(playhead_, x0));
    if (b > a) d->AddRectFilled(ImVec2(a, yA), ImVec2(b, yB), withAlpha(theme::kStateArmed, 0.22f));
  };

  // The ruler, over the lanes.
  dl->AddRectFilled(origin, ImVec2(x0, origin.y + kRulerHeight), theme::kSurfacePanel);
  dl->AddText(ImVec2(origin.x + 10.0f, origin.y + 4.0f), theme::kTextCaption,
              std::format("{} tracks", tracks_.size()).c_str());
  drawAddAudio(origin, ImVec2(x0, origin.y + kRulerHeight));
  drawRuler(dl, ImVec2(x0, origin.y), ImVec2(x1, origin.y + kRulerHeight));
  handleTimeArea("##ruler", ImVec2(x0, origin.y), ImVec2(x1, origin.y + kRulerHeight), x0, nullptr);
  armedBand(dl, origin.y, origin.y + kRulerHeight);
  playheadLine(dl, origin.y, origin.y + kRulerHeight);
  if (const float x = timeToX(playhead_, x0); x >= x0 && x <= x1)
    dl->AddTriangleFilled(ImVec2(x - 6, origin.y + kRulerHeight - 8), ImVec2(x + 6, origin.y + kRulerHeight - 8),
                          ImVec2(x, origin.y + kRulerHeight), recording_ ? theme::kStateRecord : theme::kText);

  // The lanes: a header, then what's on the tape.
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + kRulerHeight));
  const auto& io = ImGui::GetIO();
  ImGui::BeginChild("##lanes", ImVec2(width, topH - kRulerHeight), ImGuiChildFlags_None,
                    (io.KeySuper || io.KeyCtrl || io.KeyShift) ? ImGuiWindowFlags_NoScrollWithMouse : 0);
  {
    auto* ldl = ImGui::GetWindowDrawList();
    const ImVec2 lo = ImGui::GetCursorScreenPos();
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
      auto& t = tracks_[i];
      ImGui::PushID(t.id.c_str());
      const float y = lo.y + static_cast<float>(i) * kLaneHeight;
      const ImVec2 la(x0, y), lb(x1, y + kLaneHeight - 1.0f);
      ldl->AddRectFilled(la, lb, i % 2 ? theme::kSurfaceWell : theme::kSurfaceSlot);
      drawLaneContent(ldl, t, la, lb, false);
      handleTimeArea("##lane", la, lb, x0, &t);
      drawTrackHeader(t, ImVec2(origin.x, y), ImVec2(x0 - 1.0f, y + kLaneHeight - 1.0f));
      ImGui::PopID();
    }
    const float bottom = lo.y + static_cast<float>(tracks_.size()) * kLaneHeight;
    ImGui::SetCursorScreenPos(ImVec2(lo.x, bottom));
    ImGui::Dummy(ImVec2(1, 1));
    const float yA = ImGui::GetWindowPos().y, yB = std::min(bottom, yA + ImGui::GetWindowHeight());
    armedBand(ldl, yA, yB);
    playheadLine(ldl, yA, yB);
    if (tracks_.empty())
      ldl->AddText(ImVec2(x0 + 12.0f, lo.y + 12.0f), theme::kTextCaption, "No tracks yet: MIDI tracks come from the MIDI view");
  }
  ImGui::EndChild();

  // The splitter: drag to give the editor more or less room.
  const float sy = origin.y + topH;
  ImGui::SetCursorScreenPos(ImVec2(origin.x, sy));
  ImGui::InvisibleButton("##split", ImVec2(width, kSplitter));
  if (ImGui::IsItemActive()) editorHeight_ -= io.MouseDelta.y;
  if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  dl->AddRectFilled(ImVec2(origin.x, sy), ImVec2(x1, sy + kSplitter), theme::kSurfaceToolbar);
  dl->AddLine(ImVec2(origin.x + width * 0.5f - 16.0f, sy + kSplitter * 0.5f), ImVec2(origin.x + width * 0.5f + 16.0f, sy + kSplitter * 0.5f),
              theme::kBorderFloating, 2.0f);

  // The editor: the selected track, larger.
  const float ey = sy + kSplitter, eb = origin.y + height;
  dl->AddRectFilled(ImVec2(origin.x, ey), ImVec2(x0, eb), theme::kSurfacePanel);
  dl->AddRectFilled(ImVec2(x0, ey), ImVec2(x1, eb), theme::kSurfaceWell);
  if (auto* t = selectedTrack()) {
    dl->AddText(ImVec2(origin.x + 10.0f, ey + 8.0f), theme::kText, t->name.c_str());
    dl->AddText(ImVec2(origin.x + 10.0f, ey + 28.0f), theme::kTextCaption,
                t->kind == Track::Kind::Midi ? std::format("{} notes", t->notes.size()).c_str() : "Waveform");
    if (t->kind == Track::Kind::Midi) drawPianoKeys(dl, *t, ImVec2(origin.x, ey), ImVec2(x0, eb));
    const ImVec2 ea(x0, ey), eb2(x1, eb);
    drawLaneContent(dl, *t, ea, eb2, true);
    handleTimeArea("##editor", ImVec2(x0, ey), eb2, x0, nullptr);
    armedBand(dl, ey, eb);
    playheadLine(dl, ey, eb);
  } else {
    dl->AddText(ImVec2(x0 + 12.0f, ey + 12.0f), theme::kTextCaption, "Click a track to see it here");
  }
  drawRemoveAsk();
  ImGui::SetCursorScreenPos(ImVec2(origin.x, eb));
}

}  // namespace tormix::desktop
