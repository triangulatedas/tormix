// The recorder view's mixer, in the lower dock: a strip per track and the tape's master.
#include "recorder_view.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include "tormix/mixer/taper.hpp"
#include "tormix/platform/levels.hpp"
#include "recorder_view_parts.hpp"
#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

using namespace recorder_ui;

void RecorderView::setMasterDb(double db) {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { tape.setMasterDb(std::clamp(db, -60.0, 6.0)); });
  sync();
}

void RecorderView::drawMixer(ImVec2 a, ImVec2 b) {
  // A strip per track, as the lanes go (MIDI tracks: the MIDI view's volume and pan; audio
  // tracks: their playback volume and pan), and the tape's master at the right.
  // Strips are kStripW wide while they fit, then narrower together down to kStripMin (the
  // source then only in the tooltip, values shorter); past that the row scrolls.
  constexpr float kStripW = 84.0f, kStripMin = 52.0f, kGap = 6.0f, kHeader = 40.0f;
  auto* dl = ImGui::GetWindowDrawList();
  const float top = a.y + 8.0f;
  const float valueH = ImGui::GetTextLineHeight() + 6.0f;
  const double now = ImGui::GetTime();
  auto meterOf = [](float level) {
    const float db = platform::gainToDb(level);
    return ui::MeterView{db, db};
  };
  const float audioDetent = static_cast<float>(dbToFader(0.0));
  auto audioFader = [](double db) { return db <= -60.0 ? 0.0f : static_cast<float>(dbToFader(db)); };
  auto audioDb = [](float v) { return v <= 0.0f ? -60.0 : std::clamp(faderToDb(v), -60.0, 6.0); };
  auto dbText = [](double db) { return db <= -60.0 ? std::string("off") : std::format("{:+.1f} dB", db); };

  // One strip: header (name, source; click selects), pan, M and record, fader with its meter.
  struct Strip {
    std::string id, name, caption;
    ImU32 color;
    bool selected, mute, record, lit;
    std::optional<float> pan, fader;
    float detent;
    std::vector<ui::MeterView> meters;
    std::string value, tip;
    bool buttons = true;  // mute and record (not on the master)
  };
  struct Result {
    bool select = false, mute = false, record = false;
    std::optional<float> pan, fader;
  };
  auto strip = [&](const Strip& st, ImVec2 p, float bottom, float w) {
    Result r;
    ImGui::PushID(st.id.c_str());
    const bool narrow = w < 70.0f;
    auto* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(p, ImVec2(p.x + w, bottom), st.selected ? theme::kControlRow : theme::kSurfaceFloating, theme::kRadiusFrame);
    d->AddRectFilled(p, ImVec2(p.x + w, p.y + kHeader), withAlpha(st.color, 0.85f), theme::kRadiusFrame);
    d->PushClipRect(p, ImVec2(p.x + w - 2.0f, p.y + kHeader), true);
    const ImVec2 ns = ImGui::CalcTextSize(st.name.c_str());
    d->AddText(ImVec2(p.x + std::max(4.0f, (w - ns.x) * 0.5f), p.y + (narrow ? (kHeader - ns.y) * 0.5f : 3.0f)), theme::kTextOnLit,
               st.name.c_str());
    if (!narrow) {
      const ImVec2 cs = ImGui::CalcTextSize(st.caption.c_str());
      d->AddText(ImVec2(p.x + std::max(4.0f, (w - cs.x) * 0.5f), p.y + 21.0f), withAlpha(theme::kTextOnLit, 0.75f), st.caption.c_str());
    }
    d->PopClipRect();
    if (st.lit) d->AddCircleFilled(ImVec2(p.x + w - 7.0f, p.y + 7.0f), 3.5f, theme::kStateOn);
    ImGui::SetCursorScreenPos(p);
    if (ImGui::InvisibleButton("##hdr", ImVec2(w, kHeader))) r.select = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", st.tip.c_str());
    float y = p.y + kHeader + 8.0f;
    // Pan.
    ImGui::SetCursorScreenPos(ImVec2(p.x + 6.0f, y));
    if (st.pan) {
      float v = *st.pan;
      if (ui::pan("##pan", &v, w - 12.0f)) r.pan = v;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pan (double-click: middle)");
    }
    y += ImGui::GetFrameHeight() * 0.6f + 8.0f;
    // Mute and record, half each.
    if (st.buttons) {
      const float bw = (w - 12.0f - 4.0f) * 0.5f, bh = ImGui::GetFrameHeight();
      ImGui::SetCursorScreenPos(ImVec2(p.x + 6.0f, y));
      if (ui::iconToggle("##m", ui::Icon::Mute, st.mute, ImVec2(bw, bh), theme::kStateMute)) r.mute = true;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip(st.mute ? "Muted on playback (click: unmute)" : "Mute on playback");
      ImGui::SetCursorScreenPos(ImVec2(p.x + 10.0f + bw, y));
      if (ImGui::InvisibleButton("##rec", ImVec2(bw, bh))) r.record = true;
      const bool rh = ImGui::IsItemHovered();
      if (rh) ImGui::SetTooltip(st.record ? "Records when you press Record (click: no longer)" : "Click to record on this track");
      {
        const ImVec2 c(p.x + 10.0f + bw * 1.5f, y + bh * 0.5f);
        d->AddRectFilled(ImVec2(p.x + 10.0f + bw, y), ImVec2(p.x + 10.0f + 2 * bw, y + bh),
                         rh ? theme::kControlButtonHover : theme::kControlButton, theme::kRadiusFrame);
        if (st.record) d->AddCircleFilled(c, bh * 0.28f, recording_ ? theme::kStateRecord : withAlpha(theme::kStateRecord, 0.8f), 16);
        else d->AddCircle(c, bh * 0.28f, theme::kTextMuted, 16, 1.5f);
      }
    }
    y += ImGui::GetFrameHeight() + 8.0f;  // also without them: faders line up
    // Fader, and its value.
    const float fh = std::max(40.0f, bottom - y - valueH - 4.0f);
    ImGui::SetCursorScreenPos(ImVec2(p.x + 6.0f, y));
    if (st.fader) {
      float v = *st.fader;
      if (ui::fader("##f", &v, ImVec2(w - 12.0f, fh), st.color, st.meters, st.detent, st.record)) r.fader = v;
    } else {
      ImGui::Dummy(ImVec2(w - 12.0f, fh));
    }
    std::string value = st.value;
    if (narrow && value.ends_with(" dB")) value.resize(value.size() - 3);
    const ImVec2 vs = ImGui::CalcTextSize(value.c_str());
    d->AddText(ImVec2(p.x + (w - vs.x) * 0.5f, y + fh + 3.0f), theme::kTextCaption, value.c_str());
    ImGui::PopID();
    return r;
  };

  // The tracks, scrolling sideways when they don't fit; the master stays at the right.
  const float masterX = b.x - kStripW - 12.0f;
  const ImVec2 areaA(a.x + 8.0f, top), areaB(masterX - 14.0f, b.y - 6.0f);
  if (areaB.x - areaA.x < kStripW || areaB.y - areaA.y < 120.0f) return;
  ImGui::SetCursorScreenPos(areaA);
  ImGui::BeginChild("##mixerstrips", ImVec2(areaB.x - areaA.x, areaB.y - areaA.y), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground);
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const float n = static_cast<float>(std::max<std::size_t>(1, tracks_.size()));
  const float stripW = std::clamp(std::floor((areaB.x - areaA.x - (n - 1.0f) * kGap) / n), kStripMin, kStripW);
  const float scrollbar = ImGui::GetScrollMaxX() > 0 ? ImGui::GetStyle().ScrollbarSize : 0.0f;
  const float stripBottom = o.y + ImGui::GetContentRegionAvail().y - scrollbar;
  float x = o.x;
  std::vector<std::pair<std::string, Result>> results;
  for (const auto& t : tracks_) {
    const bool audioTrack = t.kind == Track::Kind::Audio;
    Strip st;
    st.id = t.id;
    st.name = t.name;
    st.caption = audioTrack ? t.source : std::string("MIDI");
    st.color = t.color ? fromRgb(t.color) : audioTrack ? theme::kKindAnalog : theme::kTrackDefault;
    st.selected = t.id == selected_;
    st.mute = t.mute;
    st.record = t.record;
    st.lit = false;
    if (audioTrack) {
      st.pan = static_cast<float>((t.pan + 1.0) * 0.5);
      st.fader = audioFader(t.volumeDb);
      st.detent = audioDetent;
      st.value = dbText(t.volumeDb);
      // Playing back: what it plays, after its fader; else (and while it records) its input.
      const bool fromTape = playing_ && !std::ranges::contains(recAudio_, t.id);
      const float level = fromTape ? (audio.playLevel ? audio.playLevel(t.id) : 0.0f) : (meters_.contains(t.id) ? meters_[t.id] : 0.0f);
      st.meters = {meterOf(level)};
      st.tip = std::format("{}: {}\nThe meter: {}. Click: show its lane", t.name, t.source,
                           fromTape ? "what it plays back, after its fader" : "its input");
    } else {
      const auto mix = midiSide.mix ? midiSide.mix(t.id) : std::nullopt;
      if (mix && mix->pan) st.pan = static_cast<float>(*mix->pan) / 127.0f;
      if (mix && mix->volume) {
        st.fader = static_cast<float>(*mix->volume) / 127.0f;
        st.value = std::to_string(*mix->volume);
      } else {
        st.value = "-";
      }
      st.detent = 100.0f / 127.0f;
      if (midiSide.activity) {
        auto& [count, at] = activity_[t.id];
        if (const auto c = midiSide.activity(t.id); c != count) count = c, at = now;
        st.lit = now - at < 0.15;
      }
      st.tip = std::format("{}: {}\nVolume and pan are the MIDI track's (the same as in the MIDI view).\n"
                           "The light: it sends MIDI. Click: show its lane",
                           t.name, t.source);
    }
    results.emplace_back(t.id, strip(st, ImVec2(x, o.y), stripBottom, stripW));
    x += stripW + kGap;
  }
  ImGui::SetCursorScreenPos(ImVec2(x, o.y));
  ImGui::Dummy(ImVec2(1, 1));
  if (tracks_.empty()) dl->AddText(ImVec2(o.x, o.y + 4.0f), theme::kTextCaption, "No tracks on the tape yet");
  ImGui::EndChild();

  // The tape's master: every audio track's sound before it goes to the instruments' pair.
  dl->AddLine(ImVec2(masterX - 8.0f, top), ImVec2(masterX - 8.0f, b.y - 6.0f), theme::kBorderDivider);
  Strip m;
  m.id = "##master";
  m.name = "Tape";
  m.caption = "master";
  m.color = theme::kMasterText;
  m.selected = m.mute = m.record = m.lit = false;
  m.buttons = false;
  m.fader = audioFader(masterDb_);
  m.detent = audioDetent;
  m.value = dbText(masterDb_);
  m.meters = {meterOf(audio.masterLevel ? audio.masterLevel() : 0.0f)};
  m.tip = "The tape's master: all audio tracks, after their faders, as they go out\n"
          "(into the same pair as the software instruments; that strip on the mixer is the overall level)";
  const Result mr = strip(m, ImVec2(masterX, top), stripBottom, kStripW);  // level with the tracks' strips
  if (mr.fader) setMasterDb(audioDb(*mr.fader));

  // Carry out what was clicked (after drawing: these change the tracks).
  for (const auto& [id, r] : results) {
    const auto it = std::ranges::find(tracks_, id, &Track::id);
    if (it == tracks_.end()) continue;
    const bool audioTrack = it->kind == Track::Kind::Audio;
    if (r.select) selected_ = id;
    if (r.mute) toggleMute(id);
    if (r.record) toggleRecordMark(id);
    if (r.pan) {
      if (audioTrack) setPan(id, *r.pan * 2.0 - 1.0);
      else if (midiSide.setPan) midiSide.setPan(id, static_cast<int>(std::lround(*r.pan * 127.0f)));
    }
    if (r.fader) {
      if (audioTrack) setVolume(id, audioDb(*r.fader));
      else if (midiSide.setVolume) midiSide.setVolume(id, static_cast<int>(std::lround(*r.fader * 127.0f)));
    }
  }
}

}  // namespace tormix::desktop
