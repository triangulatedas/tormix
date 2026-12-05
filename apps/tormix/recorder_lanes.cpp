// The recorder view's lanes: waveforms, takes and editing them, the ruler with its markers
// and tempo marks, the track headers, control lanes, and the body that holds them with the
// lower dock.
#include "recorder_view.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include "tormix/platform/levels.hpp"
#include "recorder_view_parts.hpp"
#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

using namespace recorder_ui;

std::vector<float> RecorderView::audioPeaks(const midi::TapeTrack& tt) const {
  // What plays, as flatten() works it out, from each take file's waveform; where a file hasn't
  // loaded yet (just recorded), the waveform drawn from the meter while it was recorded.
  std::vector<float> out;
  const auto live = live_.find(tt.id);
  const auto liveAt = [&](std::ptrdiff_t i) -> float {
    if (live == live_.end()) return 0.0f;
    const auto j = i - static_cast<std::ptrdiff_t>(std::lround(liveStart_ * kPeakRate));
    return j >= 0 && j < static_cast<std::ptrdiff_t>(live->second.size()) ? live->second[static_cast<std::size_t>(j)] : 0.0f;
  };
  auto put = [&](std::ptrdiff_t i, float v) {
    if (i < 0) return;
    if (static_cast<std::size_t>(i) >= out.size()) out.resize(static_cast<std::size_t>(i) + 1, 0.0f);
    out[static_cast<std::size_t>(i)] = v;
  };
  for (const auto& piece : midi::audioPieces(tt)) {
    const auto* p = audio.peaks ? audio.peaks(piece.file) : nullptr;
    const auto i0 = static_cast<std::ptrdiff_t>(std::lround(piece.from * kPeakRate));
    const auto i1 = static_cast<std::ptrdiff_t>(std::lround(piece.to * kPeakRate));
    const auto first = static_cast<std::ptrdiff_t>(std::lround(piece.fileStart * kPeakRate));
    for (auto i = i0; i < i1; ++i) {
      if (!p) {
        put(i, liveAt(i));
        continue;
      }
      const auto j = i - first;
      put(i, j >= 0 && j < static_cast<std::ptrdiff_t>(p->size()) ? (*p)[static_cast<std::size_t>(j)] : 0.0f);
    }
  }
  // Being recorded: the take so far, on top.
  if (live != live_.end() && std::ranges::contains(recAudio_, tt.id)) {
    const auto first = static_cast<std::ptrdiff_t>(std::lround(liveStart_ * kPeakRate));
    for (std::size_t j = 0; j < live->second.size(); ++j) put(first + static_cast<std::ptrdiff_t>(j), live->second[j]);
  }
  return out;
}

bool RecorderView::drawWave(ImDrawList* dl, const std::string& file, double fileStart, double x, double y, double shift, float y0,
                            float y1, ImU32 c, float x0, float clipA, float clipB) const {
  if (zoom_ < kWaveZoom || !audio.samples) return false;
  const auto s = audio.samples(file);
  if (!s.data || s.frames == 0) return false;
  // The samples themselves on the peaks' dB scale (so zooming in doesn't change the height):
  // each pixel column from its lowest to its highest sample (all channels); closer than a
  // sample a pixel, a line through the samples.
  const float mid = (y0 + y1) * 0.5f, half = (y1 - y0) * 0.5f;
  const float xa = std::max(clipA, timeToX(x + shift, x0)), xb = std::min(clipB, timeToX(y + shift, x0));
  const auto ch = static_cast<std::size_t>(std::max(1, s.channels));
  auto frameAt = [&](double tapeTime) { return (tapeTime - shift - fileStart) * s.rate; };
  auto value = [&](std::size_t f) {
    float v = 0;
    for (std::size_t k = 0; k < ch; ++k) v += s.data[f * ch + k];
    return v / static_cast<float>(ch);
  };
  const double perPixel = s.rate / zoom_;
  if (perPixel < 1.0) {
    ImVec2 last{};
    bool have = false;
    for (float px = xa; px <= xb + 1.0f; px += 1.0f) {
      const double f = frameAt(xToTime(px, x0));
      if (f < 0 || f >= static_cast<double>(s.frames - 1)) {
        have = false;
        continue;
      }
      const auto i = static_cast<std::size_t>(f);
      const float frac = static_cast<float>(f - static_cast<double>(i));
      const float v = std::clamp(value(i) + (value(i + 1) - value(i)) * frac, -1.0f, 1.0f);
      const ImVec2 p(px, mid - waveY(v) * half);
      if (have) dl->AddLine(last, p, c, 1.5f);
      last = p;
      have = true;
    }
    return true;
  }
  for (float px = xa; px < xb; px += 1.0f) {
    const double f0 = frameAt(xToTime(px, x0)), f1 = frameAt(xToTime(px + 1.0f, x0));
    if (f1 <= 0 || f0 >= static_cast<double>(s.frames)) continue;
    const auto i0 = static_cast<std::size_t>(std::max(0.0, f0));
    const auto i1 = std::min(s.frames, static_cast<std::size_t>(std::max(f0 + 1.0, f1)));
    float lo = 1.0f, hi = -1.0f;
    for (auto i = i0; i < i1; ++i)
      for (std::size_t k = 0; k < ch; ++k) {
        const float v = s.data[i * ch + k];
        lo = std::min(lo, v);
        hi = std::max(hi, v);
      }
    if (hi < lo) continue;
    lo = std::clamp(lo, -1.0f, 1.0f), hi = std::clamp(hi, -1.0f, 1.0f);
    dl->AddLine(ImVec2(px, mid - waveY(hi) * half), ImVec2(px, mid - waveY(lo) * half + 1.0f), c);
  }
  return true;
}

float RecorderView::laneHeight(const Track& t) const {
  return kLaneHeight + (expanded_.contains(t.id) && t.takes.size() > 1 ? kTakeRow * static_cast<float>(t.takes.size()) : 0.0f) +
         controlHeight(t);
}

float RecorderView::controlHeight(const Track& t) const {
  return t.kind == Track::Kind::Midi && t.controlLane ? kControlLane : 0.0f;
}

const RecorderView::Track::Box* RecorderView::takeAt(const Track& t, double time, float y, ImVec2 a) const {
  if (y < a.y + kLaneHeight) {  // the lane itself: the take on top there
    for (auto it = t.takes.rbegin(); it != t.takes.rend(); ++it)
      if (time >= it->begin && time < it->end) return &*it;
    return nullptr;
  }
  const auto row = static_cast<std::size_t>((y - a.y - kLaneHeight) / kTakeRow);  // a take's own row
  if (row < t.takes.size() && time >= t.takes[row].begin && time < t.takes[row].end) return &t.takes[row];
  return nullptr;
}

void RecorderView::drawTakes(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b) {
  const ImU32 col = t.color ? fromRgb(t.color) : t.kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
  dl->PushClipRect(a, b, true);
  // Where a take shows: as stored, or where it goes while dragged. Also how far moving shifts it.
  struct Span {
    double begin, end, shift;
  };
  auto spanOf = [&](const Track::Box& k) {
    Span s{k.begin, k.end, 0.0};
    if (drag_ && drag_->track == t.id && drag_->take == k.id) {
      const double d = drag_->now - drag_->grabbedAt;
      if (drag_->kind == Drag::Kind::Move) s.begin = std::max(0.0, k.begin + d), s.end = s.begin + (k.end - k.begin), s.shift = s.begin - k.begin;
      else if (drag_->kind == Drag::Kind::TrimBegin) s.begin = std::clamp(k.begin + d, 0.0, k.end - 0.05);
      else s.end = std::max(k.begin + 0.05, k.end + d);
    }
    return s;
  };
  // An audio take's waveform from tape time x to y (shifted while dragged), between y0 and y1.
  auto wave = [&](const Track::Box& k, double x, double y, double shift, float y0, float y1, ImU32 c) {
    if (k.file.empty() || drawWave(dl, k.file, k.fileStart, x - shift, y - shift, shift, y0, y1, c, a.x, a.x, b.x)) return;
    const auto* p = !audio.peaks ? nullptr : audio.peaks(k.file);
    if (!p || p->empty()) return;
    const float mid = (y0 + y1) * 0.5f, half = (y1 - y0) * 0.5f;
    const float xa = std::max(a.x, timeToX(x, a.x)), xb = std::min(b.x, timeToX(y, a.x));
    for (float px = xa; px < xb; px += 1.0f) {
      const double t0 = xToTime(px, a.x) - shift - k.fileStart, t1 = xToTime(px + 1.0f, a.x) - shift - k.fileStart;
      auto i0 = std::max<std::ptrdiff_t>(0, static_cast<std::ptrdiff_t>(t0 * kPeakRate));
      auto i1 = std::min<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(p->size()), static_cast<std::ptrdiff_t>(t1 * kPeakRate) + 1);
      float v = 0.0f;
      for (auto i = i0; i < i1; ++i) v = std::max(v, (*p)[static_cast<std::size_t>(i)]);
      if (const float h = waveHeight(v); h > 0.01f) dl->AddLine(ImVec2(px, mid - h * half), ImVec2(px, mid + h * half), c);
    }
  };
  // What a take recorded but trimming hides: dark, nearly grey, with its notes, so you can see
  // there's more to drag back out. On the top row only where no take shows.
  const ImU32 dim = ghost(col);
  auto hidden = [&](const Track::Box& k, float y0, float y1, float pad, bool top) {
    const Span s = spanOf(k);
    std::vector<std::pair<double, double>> parts;
    if (k.from + s.shift < s.begin - 0.01) parts.emplace_back(k.from + s.shift, s.begin);
    if (k.to + s.shift > s.end + 0.01) parts.emplace_back(s.end, k.to + s.shift);
    if (top)
      for (const auto& o : t.takes) {  // the takes that show cover it
        const Span os = spanOf(o);
        parts = midi::subtractSpan(parts, os.begin, os.end);
      }
    const float rowH = (y1 - y0 - 2.0f * pad) / static_cast<float>(t.highPitch - t.lowPitch + 1);
    for (const auto& [x, y] : parts) {
      const float xa = timeToX(x, a.x), xb = timeToX(y, a.x);
      if (xb < a.x || xa > b.x || xb - xa < 0.5f) continue;
      dl->AddRectFilled(ImVec2(xa, y0 + 1), ImVec2(xb, y1 - 1), withAlpha(dim, 0.35f), 3.0f);
      wave(k, x, y, s.shift, y0 + pad, y1 - pad, dim);
      dl->PushClipRect(ImVec2(std::max(xa, a.x), y0), ImVec2(std::min(xb, b.x), y1), true);
      for (const auto& n : k.notes) {
        const double ns = n.start + s.shift, ne = ns + n.length;
        if (ne < x || ns > y) continue;
        const float nx0 = timeToX(ns, a.x), nx1 = std::max(nx0 + 1.5f, timeToX(ne, a.x));
        const float yb = y1 - pad - static_cast<float>(n.pitch - t.lowPitch) * rowH;
        dl->AddRectFilled(ImVec2(nx0, yb - std::max(1.5f, rowH - 1.0f)), ImVec2(nx1, yb), dim, 1.0f);
      }
      dl->PopClipRect();
    }
  };
  for (const auto& k : t.takes) hidden(k, a.y, a.y + kLaneHeight - 1.0f, 6.0f, true);
  auto box = [&](const Track::Box& k, float y0, float y1, bool top) {
    const Span s = spanOf(k);
    const double begin = s.begin, end = s.end;
    const float xa = timeToX(begin, a.x), xb = timeToX(end, a.x);
    if (xb < a.x || xa > b.x) return;
    dl->AddRectFilled(ImVec2(xa, y0 + 1), ImVec2(xb, y1 - 1), withAlpha(col, top ? 0.26f : 0.16f), 3.0f);
    // The pre-recording (ARMED's caught seconds): hatched.
    if (k.pre > k.begin + 0.01) {
      const float xp = timeToX(std::min(k.pre, end), a.x);
      dl->PushClipRect(ImVec2(std::max(xa, a.x), y0), ImVec2(std::min(xp, b.x), y1), true);
      for (float x = xa - (y1 - y0); x < xp; x += 7.0f)
        dl->AddLine(ImVec2(x, y1), ImVec2(x + (y1 - y0), y0), withAlpha(theme::kStateArmed, 0.45f), 1.0f);
      dl->PopClipRect();
    }
    const bool sel = selTrack_ == t.id && selTake_ == k.id;
    dl->AddRect(ImVec2(xa, y0 + 1), ImVec2(xb, y1 - 1), sel ? theme::kSelectPrimary : col, 3.0f, 0, sel ? 2.0f : 1.0f);
  };
  for (const auto& k : t.takes) box(k, a.y, a.y + kLaneHeight, true);
  // The takes, one on each row (when shown), with their own notes.
  if (expanded_.contains(t.id) && t.takes.size() > 1) {
    for (std::size_t i = 0; i < t.takes.size(); ++i) {
      const auto& k = t.takes[i];
      const float y0 = a.y + kLaneHeight + kTakeRow * static_cast<float>(i), y1 = y0 + kTakeRow;
      dl->AddRectFilled(ImVec2(a.x, y0), ImVec2(b.x, y1), theme::kSurfaceWell);
      hidden(k, y0, y1, 3.0f, false);
      box(k, y0, y1, false);
      {
        const Span sp = spanOf(k);
        wave(k, sp.begin, sp.end, sp.shift, y0 + 3.0f, y1 - 3.0f, withAlpha(col, 0.7f));
      }
      const float rowH = (kTakeRow - 6.0f) / static_cast<float>(t.highPitch - t.lowPitch + 1);
      for (const auto& n : k.notes) {
        if (n.start + n.length < k.begin || n.start > k.end) continue;
        const float x0 = timeToX(std::max(n.start, k.begin), a.x), x1 = std::max(x0 + 1.5f, timeToX(std::min(n.start + n.length, k.end), a.x));
        const float yb = y1 - 3.0f - static_cast<float>(n.pitch - t.lowPitch) * rowH;
        dl->AddRectFilled(ImVec2(x0, yb - std::max(1.5f, rowH)), ImVec2(x1, yb), withAlpha(col, 0.55f));
      }
      dl->AddText(ImVec2(std::max(a.x, timeToX(k.begin, a.x)) + 4.0f, y0 + 2.0f), theme::kTextCaption,
                  std::format("Take {}", i + 1).c_str());
    }
  }
  dl->PopClipRect();
}

// Where a dragged take goes, with its edge snapped to another take's edge (on any track), a
// marker, the playhead or 0:00 when within a few pixels. Cmd held: no snapping.
double RecorderView::snapDrag(const Drag& d, double mouse) {
  snapLine_.reset();
  const auto& io = ImGui::GetIO();
  if (io.KeySuper || io.KeyCtrl) return mouse;
  const double by = mouse - d.grabbedAt;
  std::vector<double> edges;  // the dragged take's edges where the mouse puts them
  if (d.kind != Drag::Kind::TrimEnd) edges.push_back(d.begin + by);
  if (d.kind != Drag::Kind::TrimBegin) edges.push_back(d.end + by);
  std::vector<double> targets{0.0, playhead_};
  if (markers_.left > 0 || markers_.range()) targets.push_back(markers_.left);
  if (markers_.right > 0) targets.push_back(markers_.right);
  for (const auto& t : tracks_)
    for (const auto& k : t.takes) {
      if (t.id == d.track && k.id == d.take) continue;
      targets.push_back(k.begin);
      targets.push_back(k.end);
    }
  if (tempo_.bars)  // the grid: the beats near each edge (bars when beats are closer than 12 px)
    for (const double e : edges) {
      if (tempo_.beatSeconds(e) * zoom_ >= 12.0) {
        targets.push_back(tempo_.timeOfBeat(std::round(tempo_.beatAt(e))));
      } else {
        const auto [bar, beat] = tempo_.barBeat(e);
        const double a = tempo_.timeOfBar(bar), b = tempo_.timeOfBar(bar + 1);
        targets.push_back(e - a < b - e ? a : b);
      }
    }
  const double reach = 8.0 / zoom_;  // 8 pixels
  double best = reach, shift = 0;
  for (const double e : edges)
    for (const double g : targets)
      if (std::abs(g - e) < best) best = std::abs(g - e), shift = g - e, snapLine_ = g;
  return mouse + shift;
}

void RecorderView::handleLane(Track& t, ImVec2 a, ImVec2 b, float x0) {
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##lane", ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
  const auto& io = ImGui::GetIO();
  const double tm = std::max(0.0, xToTime(io.MousePos.x, x0));
  const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
  const Track::Box* box = hovered || active ? takeAt(t, tm, io.MousePos.y, a) : nullptr;
  auto* dl = ImGui::GetWindowDrawList();
  auto nearEdge = [&](const Track::Box& k) -> std::optional<Drag::Kind> {
    if (std::abs(io.MousePos.x - timeToX(k.begin, x0)) < 6.0f) return Drag::Kind::TrimBegin;
    if (std::abs(io.MousePos.x - timeToX(k.end, x0)) < 6.0f) return Drag::Kind::TrimEnd;
    return std::nullopt;
  };
  if (hovered && !drag_) {
    if (tool_ == Tool::Razor) {
      dl->AddLine(ImVec2(io.MousePos.x, a.y), ImVec2(io.MousePos.x, b.y), theme::kStateRecord, 1.5f);
      if (box) ImGui::SetTooltip("Click to cut the take here");
    } else if (box) {
      ImGui::SetMouseCursor(nearEdge(*box) ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_Hand);
    }
  }
  if (ImGui::IsItemActivated()) {
    selected_ = t.id;
    scrubbing_ = false;
    if (tool_ == Tool::Razor) {
      if (box) editTape([&](midi::Tape& tape) { return tape.cutTake(t.id, box->id, tm); });
    } else if (box) {
      selTrack_ = t.id;
      selTake_ = box->id;
      drag_ = Drag{nearEdge(*box).value_or(Drag::Kind::Move), t.id, box->id, tm, box->begin, box->end, tm, {}};
    } else {
      selTake_ = 0;
      scrubbing_ = true;
    }
  }
  if (active) {
    if (drag_ && drag_->track == t.id) {
      drag_->now = snapDrag(*drag_, tm);
      const double d = drag_->now - drag_->grabbedAt;
      // Up or down onto another track of the same kind: it goes there.
      drag_->over.clear();
      if (drag_->kind == Drag::Kind::Move)
        for (const auto& s : laneSpans_)
          if (io.MousePos.y >= s.y0 && io.MousePos.y < s.y1 && s.id != t.id && s.audio == (t.kind == Track::Kind::Audio))
            drag_->over = s.id;
      if (!drag_->over.empty()) {
        const auto to = std::ranges::find(tracks_, drag_->over, &Track::id);
        const std::string name = to == tracks_.end() ? drag_->over : to->name;
        ImGui::SetTooltip("%s", std::format("This take to {} (its notes and control data)", name).c_str());
      } else if (std::abs(d) > 0.005) {
        ImGui::SetTooltip("%s%.2f s", d > 0 ? "+" : "", d);
      }
    } else if (scrubbing_ && std::abs(tm - playhead_) > 1e-3) {
      locate(tm);
    }
  }
  if (ImGui::IsItemDeactivated() && drag_ && drag_->track == t.id) {
    const Drag d = *drag_;
    drag_.reset();
    snapLine_.reset();
    const double by = d.now - d.grabbedAt;
    if (!d.over.empty()) {  // to another track: the take grabbed (the selected one), with its control data
      bool moved = false;
      editTape([&](midi::Tape& tape) { return moved = tape.moveTakesTo(d.track, d.take, d.over, std::abs(by) > 0.005 ? by : 0.0); });
      if (moved) selected_ = selTrack_ = d.over;
    } else if (std::abs(by) > 0.005) {
      editTape([&](midi::Tape& tape) {
        switch (d.kind) {
          case Drag::Kind::Move: return tape.moveTake(d.track, d.take, by);
          case Drag::Kind::TrimBegin: return tape.trimTake(d.track, d.take, std::min(d.begin + by, d.end - 0.05), d.end);
          default: return tape.trimTake(d.track, d.take, d.begin, std::max(d.end + by, d.begin + 0.05));
        }
      });
    }
  }
  // Right-click a take: what can be done with it.
  if (hovered && box && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    selTrack_ = t.id;
    selTake_ = box->id;
    ImGui::OpenPopup("##takemenu");
  }
  if (ImGui::BeginPopup("##takemenu")) {
    const auto it = std::ranges::find(t.takes, selTake_, &Track::Box::id);
    if (it == t.takes.end()) ImGui::CloseCurrentPopup();
    else {
      if (ImGui::MenuItem("Cut at the playhead", "C", false, playhead_ > it->begin && playhead_ < it->end))
        editTape([&](midi::Tape& tape) { return tape.cutTake(t.id, it->id, playhead_); });
      if (ImGui::MenuItem("Delete the pre-recording", nullptr, false, it->pre > it->begin + 0.01))
        editTape([&](midi::Tape& tape) { return tape.deletePre(t.id, it->id); });
      if (ImGui::MenuItem("Delete the take", "Backspace")) deleteSelected();
    }
    ImGui::EndPopup();
  }
  if (hovered) {  // zoom and scroll, as over the ruler
    wheelOverTime(x0);
  }
}

// The mouse wheel over the tracks or the ruler: zoom around the mouse; sideways (or with
// Shift) along the tape. Cmd + wheel scrolls the tracks up and down (the lanes' own scrolling).
void RecorderView::wheelOverTime(float x0) {
  const auto& io = ImGui::GetIO();
  if (io.KeySuper || io.KeyCtrl) return;
  if (io.MouseWheelH != 0.0f || (io.KeyShift && io.MouseWheel != 0.0f))
    scroll_ = std::max(0.0, scroll_ - (io.MouseWheelH != 0.0f ? io.MouseWheelH : io.MouseWheel) * 40.0 / zoom_);
  else if (io.MouseWheel != 0.0f)
    zoomAround(static_cast<float>(std::pow(1.15, io.MouseWheel)), io.MousePos.x, x0);
}

double RecorderView::tapeExtent() const { return std::max(length_, playhead_) + 5.0; }

double RecorderView::minZoom() const {
  return lanesWidth_ > 0 ? std::clamp(lanesWidth_ / std::max(30.0, tapeExtent() * 1.25), kZoomMin, kZoomMax) : kZoomMin;
}

void RecorderView::zoomBy(double factor) {
  const double before = zoom_;
  zoom_ = std::clamp(zoom_ * factor, minZoom(), kZoomMax);
  // Keep the playhead where it is on screen (or put it a fifth in, when off screen).
  const double off = playhead_ - scroll_;
  const double width = lanesWidth_ > 0 ? lanesWidth_ / before : 0.0;
  const double keep = off >= 0 && off <= width ? off * before : lanesWidth_ * 0.2;
  scroll_ = std::max(0.0, playhead_ - keep / zoom_);
}

// The scrollbar along the tape: drag the thumb, click beside it to page, double-click to see
// the whole reel.
void RecorderView::drawTimeBar(ImVec2 a, ImVec2 b) {
  auto* dl = ImGui::GetWindowDrawList();
  const auto& io = ImGui::GetIO();
  const double w = b.x - a.x, visible = w / zoom_;
  const double range = std::max(tapeExtent(), scroll_ + visible);
  dl->AddRectFilled(ImVec2(a.x - kHeaderWidth, a.y), b, theme::kSurfaceToolbar);
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##timebar", ImVec2(static_cast<float>(w), b.y - a.y));
  const float tw = std::max(24.0f, static_cast<float>(visible / range * w));
  const double travel = std::max(1.0, w - tw), span = std::max(1e-6, range - visible);  // thumb pixels, seconds
  const float tx = a.x + static_cast<float>(std::min(1.0, scroll_ / span) * travel);
  const bool overThumb = io.MousePos.x >= tx && io.MousePos.x <= tx + tw;
  if (ImGui::IsItemActivated() && !overThumb)  // beside the thumb: a page that way
    scroll_ = std::max(0.0, scroll_ + (io.MousePos.x < tx ? -visible : visible) * 0.9);
  else if (ImGui::IsItemActive() && io.MouseDelta.x != 0.0f)
    scroll_ = std::max(0.0, scroll_ + io.MouseDelta.x * span / travel);
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    zoom_ = minZoom();
    scroll_ = 0.0;
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Drag to move along the tape.  Double-click: the whole reel");
  // A groove with a handle in it, like the faders' slot and cap: plainly something to drag.
  const bool lit = ImGui::IsItemHovered() || ImGui::IsItemActive();
  const float r = (b.y - a.y) * 0.5f;
  dl->AddRectFilled(ImVec2(a.x, a.y + 2.0f), ImVec2(b.x, b.y - 2.0f), theme::kSurfaceWell, r);
  dl->AddRect(ImVec2(a.x, a.y + 2.0f), ImVec2(b.x, b.y - 2.0f), theme::kBorderDivider, r);
  dl->AddRectFilled(ImVec2(tx + 1.0f, a.y + 3.0f), ImVec2(tx + tw - 1.0f, b.y - 3.0f),
                    ImGui::IsItemActive() ? theme::kSliderGrabActive : lit ? theme::kFaderCapHot : theme::kSliderGrab, r);
}

void RecorderView::zoomAround(float factor, float mouseX, float x0) {
  const double at = xToTime(mouseX, x0);
  zoom_ = std::clamp(zoom_ * factor, minZoom(), kZoomMax);
  scroll_ = std::max(0.0, at - (mouseX - x0) / zoom_);
}

void RecorderView::handleTimeArea(const char* id, ImVec2 a, ImVec2 b, float x0, Track* lane) {
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
  if (ImGui::IsItemActive()) {  // click or drag: the playhead follows the mouse
    const double t = std::max(0.0, xToTime(ImGui::GetIO().MousePos.x, x0));
    if (std::abs(t - playhead_) > 1e-3) locate(t);
    if (lane) selected_ = lane->id;
  }
  if (ImGui::IsItemHovered()) {
    wheelOverTime(x0);
  }
}

// The left and right markers on the ruler: flags to drag, and the range between them as a
// bar along the ruler's foot (blue while looping).
void RecorderView::drawMarkers(ImDrawList* dl, ImVec2 a, ImVec2 b) {
  const float x0 = a.x;
  const auto& io = ImGui::GetIO();
  const bool any = markers_.left > 0 || markers_.right > 0;
  if (!any) return;
  const ImU32 col = markers_.loop ? theme::kSurfaceMark : theme::kTextCaption;
  if (markers_.range()) {
    const float la = std::max(a.x, timeToX(markers_.left, x0)), lb = std::min(b.x, timeToX(markers_.right, x0));
    if (lb > la) dl->AddRectFilled(ImVec2(la, b.y - 5.0f), ImVec2(lb, b.y), withAlpha(col, markers_.loop ? 0.8f : 0.45f));
  }
  const float fh = b.y - a.y - 6.0f, fw = 13.0f;
  auto flag = [&](const char* id, double t, bool left, MarkerDrag kind) {
    const float x = timeToX(t, x0);
    if (x < a.x - fw || x > b.x + fw) return;
    // The flag: a pole at the marker and a pennant pointing into the range, with L or R on it.
    const float px = left ? x : x - fw;
    ImGui::SetCursorScreenPos(ImVec2(px, b.y - fh * 0.6f));
    ImGui::InvisibleButton(id, ImVec2(fw, fh * 0.6f));
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    if (ImGui::IsItemActivated()) markerDrag_ = kind;
    if (ImGui::IsItemActive() && markerDrag_ == kind && io.MouseDelta.x != 0.0f) {
      const double to = std::max(0.0, xToTime(io.MousePos.x, x0));
      if (left) setLeft(to);
      else setRight(to);
    }
    if (ImGui::IsItemDeactivated()) markerDrag_ = MarkerDrag::None;
    if (hot) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      ImGui::SetTooltip(left ? "Left marker %s: drag to move  (I: here)" : "Right marker %s: drag to move  (O: here)", clock(t).c_str());
    }
    const ImU32 c = hot ? theme::kText : col;
    dl->AddLine(ImVec2(x, a.y + 2.0f), ImVec2(x, b.y), c, 1.5f);
    // Low on the ruler, just above the range bar, so the time labels stay readable.
    const ImVec2 p0(left ? x : x - fw, b.y - 5.0f - 15.0f), p1(left ? x + fw : x, b.y - 5.0f);
    dl->AddRectFilled(p0, p1, c, 2.0f, left ? ImDrawFlags_RoundCornersRight : ImDrawFlags_RoundCornersLeft);
    const char* letter = left ? "L" : "R";
    const ImVec2 ts = ImGui::CalcTextSize(letter);
    dl->AddText(ImVec2((p0.x + p1.x - ts.x) * 0.5f, (p0.y + p1.y - ts.y) * 0.5f), theme::kTextOnLit, letter);
  };
  if (markers_.left > 0 || markers_.range()) flag("##markL", markers_.left, true, MarkerDrag::Left);
  if (markers_.right > 0) flag("##markR", markers_.right, false, MarkerDrag::Right);
}

// Where the bar lines are in view: every `step` bars (at least ~44 px apart), and beat ticks
// when beats are at least 8 px apart.
void RecorderView::forEachBar(double from, double to, const std::function<void(double t, int bar, bool labelled)>& f,
                              const std::function<void(double t)>& beat) const {
  // Every `step` bars (at least ~44 px apart, by the shortest bar in view), and beat ticks when
  // beats are at least 8 px apart; section by section along the tempo map.
  const auto secs = tempo_.sections();
  double shortest = 1e9;
  for (std::size_t i = 0; i < secs.size(); ++i) {
    const double end = i + 1 < secs.size() ? secs[i + 1].start : 1e18;
    if (end >= from && secs[i].start <= to) shortest = std::min(shortest, secs[i].mark.beatSeconds() * secs[i].mark.beats);
  }
  int step = 1;
  while (shortest * zoom_ * step < 44.0 && step < 1024) step *= 2;
  int bar = tempo_.barBeat(from).first - 1;
  for (;; ++bar) {
    const double t = tempo_.timeOfBar(bar);
    if (t > to) break;
    const auto m = tempo_.atBar(bar);
    if (t + m.beatSeconds() * m.beats < from) continue;
    f(t, bar, (((bar - 1) % step) + step) % step == 0);
    if (beat && m.beatSeconds() * zoom_ >= 8.0)
      for (int k = 1; k < m.beats; ++k) beat(t + k * m.beatSeconds());
  }
}

// Tempo markers on the bar row: a chip at each marker's bar ("96 3/4"; bar 1's is the start).
// Drag a chip along the bars, click it to change or remove it; double-click the row to add one.
void RecorderView::drawTempoMarks(ImDrawList* dl, ImVec2 a, ImVec2 b) {
  const auto& io = ImGui::GetIO();
  auto t = tempo_;
  bool anyHot = false;
  dl->PushClipRect(a, b, true);
  const auto sections = t.sections();
  for (std::size_t i = 0; i < sections.size(); ++i) {
    const auto& sec = sections[i];
    const float x = timeToX(sec.start, a.x);
    const std::string text = chipText(sec.mark);
    const float fs = ImGui::GetFontSize() * 0.85f, w = chipWidth(sec.mark);
    if (x + w < a.x || x > b.x) continue;
    ImGui::SetCursorScreenPos(ImVec2(x, a.y));
    // By its place among the markers, not its bar: the bar changes while it is dragged (the
    // drag keeps it between its neighbours), and the button must stay the same one.
    ImGui::InvisibleButton(std::format("##tm{}", i).c_str(), ImVec2(w, b.y - a.y));
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    anyHot = anyHot || ImGui::IsItemHovered();
    if (ImGui::IsItemActivated()) markDrag_ = sec.mark.bar, markMoved_ = false;
    if (ImGui::IsItemActive() && markDrag_ == sec.mark.bar && sec.mark.bar > 1 && io.MouseDelta.x != 0.0f) {
      // To the nearest bar under the mouse, between the markers either side.
      const double at = xToTime(io.MousePos.x, a.x);
      const auto [bar, beat] = t.barBeat(at);
      const int target = at - t.timeOfBar(bar) < t.timeOfBar(bar + 1) - at ? bar : bar + 1;
      int prev = 1, next = 10000;
      for (const auto& c : t.changes) {
        if (c.bar < sec.mark.bar) prev = c.bar;
        if (c.bar > sec.mark.bar && next == 10000) next = c.bar;
      }
      const int to = std::clamp(target, prev + 1, next - 1);
      if (to != sec.mark.bar) {
        for (auto& c : t.changes)
          if (c.bar == sec.mark.bar) c.bar = to;
        markDrag_ = to;
        markMoved_ = true;
      }
    }
    if (ImGui::IsItemDeactivated()) {
      if (!markMoved_) {
        markEdit_ = markDrag_;
        ImGui::OpenPopup("##markpop");
      }
      markDrag_ = 0;
    }
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
      ImGui::SetTooltip(sec.mark.bar == 1 ? "The starting tempo and time signature.  Click to change"
                                          : "Tempo marker at bar %d.  Drag along the bars to move it; click to change or remove", sec.mark.bar);
    if (hot && sec.mark.bar > 1) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    const ImU32 bg = sec.mark.bar == 1 ? withAlpha(theme::kBrandElectric, hot ? 0.9f : 0.55f) : withAlpha(theme::kBrandSpark, hot ? 1.0f : 0.75f);
    dl->AddRectFilled(ImVec2(x, a.y + 1.0f), ImVec2(x + w, b.y - 1.0f), bg, 3.0f, ImDrawFlags_RoundCornersRight);
    dl->AddText(ImGui::GetFont(), fs, ImVec2(x + 5.0f, a.y + (b.y - a.y - fs) * 0.5f), theme::kTextOnLit, text.c_str());
  }
  dl->PopClipRect();
  // Double-click on the row, off the chips: a marker at the nearest bar.
  if (!anyHot && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    const double at = xToTime(io.MousePos.x, a.x);
    const auto [bar, beat] = t.barBeat(std::max(0.0, at));
    const int target = at - t.timeOfBar(bar) < t.timeOfBar(bar + 1) - at ? bar : bar + 1;
    if (target >= 2 && std::ranges::none_of(t.changes, [&](const midi::TempoMark& c) { return c.bar == target; })) {
      auto m = t.atBar(target);
      m.bar = target;
      t.set(m);
      markEdit_ = target;
      ImGui::OpenPopup("##markpop");
    }
  }
  if (ImGui::BeginPopup("##markpop")) {
    auto m = t.atBar(markEdit_);
    m.bar = markEdit_;
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "%s",
                       markEdit_ <= 1 ? std::string("At the start").c_str()
                                      : std::format("From bar {}  ·  {}", markEdit_, clock(t.timeOfBar(markEdit_))).c_str());
    bool changed = bpmField("##mpbpm", m.bpm, ImVec2(120.0f, ImGui::GetFrameHeight()), false);
    ImGui::SameLine(0, 10);
    changed = signatureDrops("##mpsig", m.beats, m.unit) || changed;
    if (changed) t.set(m);
    if (markEdit_ > 1) {
      ImGui::SameLine(0, 10);
      if (ui::iconSegment("##mpdel", ui::Icon::Trash, false, theme::kControlOn, ui::Seg::Only)) {
        t.remove(markEdit_);
        ImGui::CloseCurrentPopup();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove this marker");
    }
    ImGui::EndPopup();
  }
  if (t != tempo_) setTempo(t);
}

void RecorderView::drawRuler(ImDrawList* dl, ImVec2 a, ImVec2 b) {
  dl->AddRectFilled(a, b, theme::kSurfacePanel);
  if (tempo_.bars) {  // the bars below the time, next to the tracks: a line and its number, beat ticks between
    const float y0 = b.y - kRulerBars, y1 = b.y;
    // Bar numbers under a tempo marker's chip are left out (the chip is at a bar line).
    std::vector<std::pair<float, float>> chips;
    for (const auto& sec : tempo_.sections()) {
      const float x = timeToX(sec.start, a.x);
      chips.emplace_back(x - 2.0f, x + chipWidth(sec.mark) + 2.0f);
    }
    dl->PushClipRect(ImVec2(a.x, y0), ImVec2(b.x, y1), true);
    forEachBar(
        scroll_, scroll_ + (b.x - a.x) / zoom_,
        [&](double t, int bar, bool labelled) {
          const float x = timeToX(t, a.x);
          dl->AddLine(ImVec2(x, y0 + (labelled ? 1.0f : 8.0f)), ImVec2(x, y1), labelled ? theme::kBrandElectric : theme::kBorderDivider);
          const float lw = ImGui::CalcTextSize(std::to_string(bar).c_str()).x * 0.85f + 3.0f;
          const bool covered = std::ranges::any_of(chips, [&](const auto& c) { return x + lw > c.first && x < c.second; });
          if (labelled && !covered) dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.85f, ImVec2(x + 3.0f, y0 + 1.0f), theme::kBrandElectric,
                                    std::to_string(bar).c_str());
        },
        [&](double t) {
          const float x = timeToX(t, a.x);
          dl->AddLine(ImVec2(x, y1 - 4.0f), ImVec2(x, y1), theme::kBorderDivider);
        });
    dl->PopClipRect();
    dl->AddLine(ImVec2(a.x, y0), ImVec2(b.x, y0), theme::kBorderDivider);
    b.y = y0;  // the time above
  }
  // A label every `step` seconds, at least ~70 px apart; minor ticks between.
  static constexpr double kSteps[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
  double step = kSteps[std::size(kSteps) - 1];
  for (const double s : kSteps)
    if (s * zoom_ >= 70.0) {
      step = s;
      break;
    }
  const int per = step >= 60 ? 4 : 5;  // minor ticks per label
  const double minor = step / per;
  // Counted in ticks, not added up, so 4 s doesn't become 3.999 (and read "0:03").
  const auto first = static_cast<long long>(std::floor(scroll_ / minor));
  auto label = [&](double t) {
    if (step >= 1) return clock(std::round(t), false);
    const int digits = step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3;
    const int m = static_cast<int>(t / 60.0);
    return std::format("{}:{:0{}.{}f}", m, t - m * 60.0, digits + 3, digits);
  };
  dl->PushClipRect(a, b, true);
  for (long long i = first;; ++i) {
    const double t = static_cast<double>(i) * minor;
    const float x = timeToX(t, a.x);
    if (x >= b.x) break;
    const bool major = i % per == 0;
    dl->AddLine(ImVec2(x, b.y - (major ? 9.0f : 4.0f)), ImVec2(x, b.y), major ? theme::kTextCaption : theme::kBorderDivider);
    if (major) {
      // Not under a marker's flag (the flags sit low on the ruler, but a label is tall).
      const std::string text = label(t);
      const float lx0 = x + 3.0f, lx1 = lx0 + ImGui::CalcTextSize(text.c_str()).x;
      auto under = [&](double m, bool left) {
        const float fx = timeToX(m, a.x), f0 = left ? fx : fx - 13.0f, f1 = left ? fx + 13.0f : fx;
        return lx1 > f0 - 2.0f && lx0 < f1 + 2.0f;
      };
      const bool hidden = ((markers_.left > 0 || markers_.range()) && under(markers_.left, true)) ||
                          (markers_.right > 0 && under(markers_.right, false));
      if (!hidden) dl->AddText(ImVec2(lx0, a.y + 3), theme::kTextCaption, text.c_str());
    }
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
      for (const float db : {-6.0f, -18.0f, -30.0f}) {
        const float h = half * waveHeight(platform::dbToGain(db));
        dl->AddLine(ImVec2(a.x, mid - h), ImVec2(b.x, mid - h), theme::kSurfaceSlot);
        dl->AddLine(ImVec2(a.x, mid + h), ImVec2(b.x, mid + h), theme::kSurfaceSlot);
      }
    dl->AddLine(ImVec2(a.x, mid), ImVec2(b.x, mid), theme::kBorderDivider);
    if (t.peaks.empty()) dl->AddText(ImVec2(a.x + 12.0f, mid - ImGui::GetFontSize() - 4.0f), theme::kTextCaption, "Nothing recorded yet");
    bool drawn = !t.pieces.empty();
    for (const auto& piece : t.pieces)
      drawn = drawWave(dl, piece.file, piece.fileStart, piece.from, piece.to, 0.0, mid - half, mid + half, withAlpha(col, alpha), a.x, a.x, b.x) && drawn;
    const auto n = drawn ? 0 : t.peaks.size();
    for (float x = a.x; x < b.x; x += 1.0f) {
      const double t0 = xToTime(x, a.x), t1 = xToTime(x + 1.0f, a.x);
      auto i0 = static_cast<std::ptrdiff_t>(t0 * kPeakRate), i1 = static_cast<std::ptrdiff_t>(t1 * kPeakRate) + 1;
      i0 = std::max<std::ptrdiff_t>(0, i0);
      i1 = std::min<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(n), i1);
      float p = 0.0f;
      for (auto i = i0; i < i1; ++i) p = std::max(p, t.peaks[static_cast<std::size_t>(i)]);
      if (const float h = waveHeight(p); h > 0.01f) dl->AddLine(ImVec2(x, mid - h * half), ImVec2(x, mid + h * half), withAlpha(col, alpha));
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
      const auto name = midi::noteName(p);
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
  dl->AddRectFilled(a, b, sel ? theme::kControlRow : theme::kSurfaceFloating);
  const ImU32 col = t.color ? fromRgb(t.color) : t.kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
  dl->AddRectFilled(a, ImVec2(a.x + 4.0f, b.y), col);
  const float pad = 10.0f;
  const float buttons = (t.takes.size() > 1 ? 100.0f : 60.0f) + (t.kind == Track::Kind::Midi ? 26.0f : 0.0f);
  dl->PushClipRect(a, ImVec2(b.x - buttons, a.y + kLaneHeight), true);
  dl->AddText(ImVec2(a.x + pad + 2.0f, a.y + 8.0f), t.mute ? theme::kTextMuted : theme::kText, t.name.c_str());
  dl->PopClipRect();
  const std::string src = std::format("{}  {}", t.kind == Track::Kind::Midi ? "MIDI" : "Audio", t.source);
  dl->PushClipRect(a, ImVec2(b.x - buttons, a.y + kLaneHeight), true);
  dl->AddText(ImVec2(a.x + pad + 2.0f, a.y + 28.0f), theme::kTextCaption, src.c_str());
  dl->PopClipRect();
  if (t.kind == Track::Kind::Audio) {
    // Along the header's foot: its input level, to set record levels by (its playback
    // volume is in the mixer, under the lanes).
    const float level = meters_.contains(t.id) ? meters_[t.id] : 0.0f;
    const ImVec2 m0(a.x + pad + 2.0f, b.y - 8.0f), m1(b.x - 2 * 22.0f - 18.0f - (t.takes.size() > 1 ? 40.0f : 0.0f), b.y - 5.0f);
    dl->AddRectFilled(m0, m1, theme::kSurfaceWell, 1.0f);
    const float db = platform::gainToDb(level, ui::kMeterFloorDb);
    const float f = std::clamp((db - ui::kMeterFloorDb) / -ui::kMeterFloorDb, 0.0f, 1.0f);
    if (f > 0.0f)
      dl->AddRectFilled(m0, ImVec2(m0.x + (m1.x - m0.x) * f, m1.y),
                        db > -1.0f ? theme::kMeterRed : db > -12.0f ? theme::kMeterYellow : theme::kMeterGreen, 1.0f);
    if (ImGui::IsMouseHoveringRect(ImVec2(m0.x, m0.y - 3.0f), ImVec2(m1.x, m1.y + 3.0f)))
      ImGui::SetTooltip("Input level: what records (set it on the mixer or the source)");
    // Why it can't record: a warning mark, the reason on hover.
    if (const auto why = audio.problem ? audio.problem(t.id) : std::string{}; !why.empty()) {
      const float r = 7.0f;
      const ImVec2 c(b.x - 2 * 22.0f - 30.0f - (t.takes.size() > 1 ? 40.0f : 0.0f), a.y + 15.0f);
      dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x - r, c.y + r * 0.8f), ImVec2(c.x + r, c.y + r * 0.8f), theme::kStateWarning);
      dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.25f), theme::kSurfaceWell, 1.6f);
      dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.55f), 1.0f, theme::kSurfaceWell);
      if (ImGui::IsMouseHoveringRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r))) ImGui::SetTooltip("%s", why.c_str());
    }
  }
  // Record (red dot) and Mute, at the right. Submitted before the header's own click area,
  // which would otherwise take their clicks.
  const float bs = 22.0f, y = a.y + kLaneHeight * 0.5f - bs * 0.5f;
  const std::string id = t.id;
  // More than one take: a button that opens them, one row each (lit while open).
  bool takesClicked = false;
  if (t.takes.size() > 1) {
    const bool open = expanded_.contains(id);
    const std::string count = std::to_string(t.takes.size());
    const float w = 26.0f + ImGui::CalcTextSize(count.c_str()).x;
    const ImVec2 p0(b.x - 2 * bs - 18.0f - w, y), p1(p0.x + w, y + bs);
    ImGui::SetCursorScreenPos(p0);
    takesClicked = ImGui::InvisibleButton("##takes", ImVec2(w, bs));
    const bool hover = ImGui::IsItemHovered();
    if (hover)
      ImGui::SetTooltip(open ? "Takes: %zu, one row each.\nClick to stack them again"
                             : "Takes: %zu, stacked (the newest plays on top).\nClick to open them, one row each",
                        t.takes.size());
    dl->AddRectFilled(p0, p1, open ? theme::kControlOn : hover ? theme::kControlButtonHover : theme::kControlButton, theme::kRadiusFrame);
    const ImU32 ink = open ? theme::kTextOnLit : theme::kText;
    // The icon: three takes, offset like a stack of tape strips.
    for (int i = 0; i < 3; ++i) {
      const float x = p0.x + 5.0f + static_cast<float>(i) * 2.0f, yy = y + 6.0f + static_cast<float>(i) * 4.0f;
      dl->AddRectFilled(ImVec2(x, yy), ImVec2(x + 10.0f, yy + 2.5f), ink, 1.0f);
    }
    dl->AddText(ImVec2(p0.x + 21.0f, y + (bs - ImGui::GetTextLineHeight()) * 0.5f), ink, count.c_str());
  }
  // MIDI: the control lane's button (a dot when the track holds control data), and the lane's
  // picker under the notes.
  bool laneClicked = false;
  if (t.kind == Track::Kind::Midi) {
    const float takesW = t.takes.size() > 1 ? 26.0f + ImGui::CalcTextSize(std::to_string(t.takes.size()).c_str()).x + 4.0f : 0.0f;
    const ImVec2 p0(b.x - 2 * bs - 18.0f - takesW - bs - 4.0f, y), p1(p0.x + bs, y + bs);
    ImGui::SetCursorScreenPos(p0);
    laneClicked = ImGui::InvisibleButton("##ctllane", ImVec2(bs, bs));
    const bool hover = ImGui::IsItemHovered();
    if (hover) {
      std::string tip = t.controlLane ? "Control lane shown: click to hide it" : "Show the control lane: controllers, pedals, bend, program changes";
      if (t.kinds.empty()) tip += "\n(nothing recorded on this track yet)";
      else {
        tip += "\nThis track holds:";
        for (const auto& k : t.kinds) tip += "\n  " + midi::controlName(k);
      }
      ImGui::SetTooltip("%s", tip.c_str());
    }
    // Dark either way: shown in the logo's colours, hidden dimmed.
    dl->AddRectFilled(p0, p1, hover ? theme::kControlButtonHover : theme::kControlButton, theme::kRadiusFrame);
    ui::drawIcon(dl, ui::Icon::Lane, ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f), bs * 0.9f,
                 t.controlLane ? theme::kBrandElectric : theme::kTextMuted, t.controlLane ? theme::kBrandSpark : theme::kTextMuted);
    if (!t.kinds.empty()) dl->AddCircleFilled(ImVec2(p1.x - 2.0f, p0.y + 2.0f), 3.5f, theme::kBrandSpark, 12);
    if (t.controlLane) drawControlPicker(t, ImVec2(a.x, b.y - kControlLane), b);
  }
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
  const bool muteClicked = ImGui::InvisibleButton("##mute", ImVec2(bs, bs));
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
  if (ImGui::BeginPopupContextItem("##hdrmenu")) {
    ImGui::TextDisabled("%s", t.name.c_str());
    if (t.kind == Track::Kind::Midi) {
      if (ImGui::MenuItem("Hide in the recorder")) editTrack(id, [](midi::TapeTrack& x) { x.hidden = true; });
      ImGui::TextDisabled("It still records when marked, and ARMED still listens to it.\n"
                          "It comes back by itself when it gets a recording.");
    }
    if (t.kind == Track::Kind::Audio && ImGui::MenuItem("Remove from the recorder", nullptr, false, !(recording_ && t.record))) {
      if (recordedSeconds(t) > 0) removeAsk_ = id;  // it holds a recording: ask first
      else removeTrack(id);
    }
    ImGui::EndPopup();
  }
  if (sel) dl->AddRect(a, b, theme::kSelectPrimary, 0.0f, 0, 1.5f);
  // Last: these edit the tape, which the lanes are rebuilt from, so `t` is not used after.
  if (takesClicked) {
    if (!expanded_.erase(id)) expanded_.insert(id);
  }
  if (recClicked) toggleRecordMark(id);
  if (muteClicked) editTrack(id, [](midi::TapeTrack& x) { x.mute = !x.mute; });
  if (laneClicked) editTrack(id, [](midi::TapeTrack& x) { x.controlLane = !x.controlLane; });
}

void RecorderView::drawControlPicker(Track& t, ImVec2 a, ImVec2 b) {
  // What the lane shows: a dropdown of what the track holds.
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddLine(ImVec2(a.x + 6.0f, a.y), ImVec2(b.x, a.y), theme::kBorderDivider);
  const float w = b.x - a.x - 22.0f;
  ImGui::SetCursorScreenPos(ImVec2(a.x + 14.0f, a.y + 8.0f));
  ImGui::SetNextItemWidth(w);
  const std::string shown = t.kinds.empty() ? std::string("Nothing yet") : midi::controlName(t.controlShow);
  if (t.kinds.empty()) ImGui::BeginDisabled();
  if (ImGui::BeginCombo("##ctlshow", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
    for (const auto& k : t.kinds) {
      const bool current = k == t.controlShow;
      if (ImGui::Selectable(midi::controlName(k).c_str(), current)) {
        editTrack(t.id, [k](midi::TapeTrack& x) { x.controlShow = k; });
        controlSel_.reset();
      }
      if (current) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  if (t.kinds.empty()) ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(t.kinds.empty() ? "Controllers, pedals, bend and program changes show here once the track has some"
                                      : "What the control lane shows: what this track holds");
  // How to use it, small, under the dropdown.
  if (b.y - a.y > 44.0f && !t.kinds.empty())
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.8f, ImVec2(a.x + 14.0f, a.y + ImGui::GetFrameHeight() + 12.0f),
                theme::kTextCaption, "drag: select  Del: delete");
}

void RecorderView::drawControlLane(ImDrawList* dl, Track& t, ImVec2 a, ImVec2 b, float x0) {
  dl->AddRectFilled(a, b, theme::kSurfaceWell);
  dl->AddLine(a, ImVec2(b.x, a.y), theme::kBorderDivider);
  const ImU32 col = t.color ? fromRgb(t.color) : theme::kTrackDefault;
  const float alpha = t.mute ? 0.35f : 1.0f;
  const float top = a.y + 6.0f, bottom = b.y - 5.0f;
  const auto& k = t.controlShow;
  using CT = midi::ControlKind::Type;
  dl->PushClipRect(a, b, true);
  // The selected range, under the data.
  if (controlSel_ && controlSel_->track == t.id) {
    const float sa = std::max(a.x, timeToX(controlSel_->from, x0)), sb = std::min(b.x, timeToX(controlSel_->to, x0));
    if (sb > sa) {
      dl->AddRectFilled(ImVec2(sa, a.y + 1.0f), ImVec2(sb, b.y), withAlpha(theme::kSelectPrimary, 0.18f));
      dl->AddRect(ImVec2(sa, a.y + 1.0f), ImVec2(sb, b.y), withAlpha(theme::kSelectPrimary, 0.6f));
    }
  }
  if (t.kinds.empty()) {
    dl->AddText(ImVec2(a.x + 12.0f, (a.y + b.y - ImGui::GetFontSize()) * 0.5f), theme::kTextCaption,
                "No controllers, pedal, bend or program changes on this track yet");
  } else if (k.type == CT::Program) {
    // Flags: a line down and the sound's name.
    int msb = -1, lsb = -1;
    float lastEnd = -1e9f;
    for (const auto& e : t.controls) {
      const auto& m = e.msg;
      if (m.type() == midi::Type::ControlChange && m.controller() == 0) msb = m.value();
      else if (m.type() == midi::Type::ControlChange && m.controller() == 32) lsb = m.value();
      if (m.type() != midi::Type::ProgramChange) continue;
      const float x = timeToX(e.time, x0);
      if (x > b.x) break;
      const std::string name = midiSide.programName ? midiSide.programName(t.id, msb, lsb, m.program())
                                                    : std::format("Prog {}", m.program() + 1);
      const ImVec2 ts = ImGui::CalcTextSize(name.c_str());
      dl->AddLine(ImVec2(x, top), ImVec2(x, bottom), withAlpha(col, alpha), 2.0f);
      if (x + ts.x + 10.0f < a.x) continue;
      const float fy = x < lastEnd ? top + ts.y + 6.0f : top;  // a second row when they'd overlap
      dl->AddRectFilled(ImVec2(x, fy), ImVec2(x + ts.x + 10.0f, fy + ts.y + 4.0f), withAlpha(col, 0.85f * alpha), 3.0f,
                        ImDrawFlags_RoundCornersRight);
      dl->AddText(ImVec2(x + 5.0f, fy + 2.0f), theme::kTextOnLit, name.c_str());
      lastEnd = std::max(lastEnd, x + ts.x + 14.0f);
    }
  } else {
    // A line that steps from value to value (on/off blocks for a pedal); bend around the middle.
    const bool bend = k.type == CT::PitchBend;
    auto norm = [&](const midi::Message& m) {
      if (bend) return (static_cast<float>(m.pitchBend()) + 8192.0f) / 16383.0f;
      if (k.type == CT::Pressure) return static_cast<float>(m.data1()) / 127.0f;
      return static_cast<float>(m.value()) / 127.0f;
    };
    auto yOf = [&](float v) { return bottom - (bottom - top) * std::clamp(v, 0.0f, 1.0f); };
    const float mid = yOf(0.5f);
    if (bend) dl->AddLine(ImVec2(a.x, mid), ImVec2(b.x, mid), theme::kBorderDivider);
    std::optional<std::pair<float, float>> last;  // x, value
    auto segment = [&](float xa, float xb, float v) {
      if (xb < a.x || xa > b.x) return;
      if (k.isSwitch()) {
        if (v >= 0.5f) dl->AddRectFilled(ImVec2(xa, top + 6.0f), ImVec2(xb, bottom), withAlpha(col, 0.75f * alpha), 2.0f);
        return;
      }
      const float y = yOf(v), base = bend ? mid : bottom;
      dl->AddRectFilled(ImVec2(xa, std::min(y, base)), ImVec2(xb, std::max(y, base)), withAlpha(col, 0.22f * alpha));
      dl->AddLine(ImVec2(xa, y), ImVec2(xb, y), withAlpha(col, alpha), 1.5f);
    };
    for (const auto& e : t.controls) {
      if (!k.matches(e.msg)) continue;
      const float x = timeToX(e.time, x0), v = norm(e.msg);
      if (last) {
        segment(last->first, x, last->second);
        if (!k.isSwitch() && x >= a.x && x <= b.x) dl->AddLine(ImVec2(x, yOf(last->second)), ImVec2(x, yOf(v)), withAlpha(col, alpha), 1.5f);
      }
      last = {x, v};
      if (x > b.x) break;
    }
    if (last) segment(last->first, b.x, last->second);
    // The value under the mouse.
    if (ImGui::IsMouseHoveringRect(a, b) && !controlDragging_) {
      const double tm = xToTime(ImGui::GetIO().MousePos.x, x0);
      std::optional<midi::Message> at;
      for (const auto& e : t.controls) {
        if (e.time > tm) break;
        if (k.matches(e.msg)) at = e.msg;
      }
      if (at) {
        const std::string v = bend ? std::format("{:+}", at->pitchBend()) : k.isSwitch() ? (at->value() >= 64 ? "down" : "up")
                            : std::to_string(k.type == CT::Pressure ? at->data1() : at->value());
        ImGui::SetTooltip("%s: %s", midi::controlName(k).c_str(), v.c_str());
      }
    }
  }
  dl->PopClipRect();

  // Drag to select a range; a click (no drag) moves the playhead; Delete removes the range.
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##ctl", ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
  const auto& io = ImGui::GetIO();
  const double tm = std::max(0.0, xToTime(io.MousePos.x, x0));
  if (ImGui::IsItemActivated()) {
    selected_ = t.id;
    controlAnchor_ = tm;
    controlDragging_ = false;
  }
  if (ImGui::IsItemActive() && std::abs(io.MousePos.x - io.MouseClickedPos[0].x) > 3.0f) {
    controlDragging_ = true;
    controlSel_ = ControlRange{t.id, std::min(controlAnchor_, tm), std::max(controlAnchor_, tm)};
  }
  if (ImGui::IsItemDeactivated()) {
    if (!controlDragging_) {
      controlSel_.reset();
      locate(tm);
    }
    controlDragging_ = false;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    wheelOverTime(x0);
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && controlSel_ && controlSel_->track == t.id) ImGui::OpenPopup("##ctlmenu");
  if (ImGui::BeginPopup("##ctlmenu")) {
    if (controlSel_ && ImGui::MenuItem(std::format("Delete {} here", midi::controlName(t.controlShow)).c_str(), "Del"))
      deleteControlRange();
    ImGui::EndPopup();
  }
}

void RecorderView::deleteControlRange() {
  if (!controlSel_) return;
  const auto it = std::ranges::find(tracks_, controlSel_->track, &Track::id);
  if (it == tracks_.end() || it->kinds.empty()) return;
  const auto sel = *controlSel_;
  const auto kind = it->controlShow;
  editTape([&](midi::Tape& tape) { return tape.deleteControls(sel.track, kind, sel.from, sel.to); });
  status_ = std::format("Deleted {} from {} to {}", midi::controlName(kind), clock(sel.from), clock(sel.to));
  controlSel_.reset();
}

void RecorderView::drawAddAudio(ImVec2 a, ImVec2 b) {
  ImGui::SetCursorScreenPos(ImVec2(b.x - ui::iconSegmentWidth() - 8.0f, a.y + 1.0f));
  if (ui::iconSegment("##addaudio", ui::Icon::Plus, false, theme::kControlOn, ui::Seg::Only)) ImGui::OpenPopup("##addaudio");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add an audio track: put a mixer channel on the tape");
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
    ImGui::Text("Remove %s and its recording (%s) from the reel?", it->name.c_str(), clock(recordedSeconds(*it), false).c_str());
    ImGui::TextDisabled("Undo brings it back; its sound files stay in the reel's folder.");
    if (ImGui::Button("Remove")) {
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
  // The windows first (not inside the toolbar: a window ending there throws off its layout).
  drawExportWindow();
  drawProjectWindow();
  if (!ImGui::GetIO().WantTextInput) {
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) undo();  // ImGuiMod_Ctrl = Cmd on the Mac
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_E) && !recording_) showExport_ = true;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) redo();
    if (ImGui::IsKeyChordPressed(ImGuiKey_C)) cutAtPlayhead();
    if (ImGui::IsKeyChordPressed(ImGuiKey_Backspace) || ImGui::IsKeyChordPressed(ImGuiKey_Delete)) deleteSelected();
  }
  // Two docks, each in a frame: the tape's lanes on top, under them the selected track's
  // sound or the mixer (its title and tabs on its frame). The content sits inset in each.
  const ImVec2 outer = ImGui::GetCursorScreenPos();
  const float outerW = ImGui::GetContentRegionAvail().x;
  auto* dl = ImGui::GetWindowDrawList();
  editorHeight_ = std::clamp(editorHeight_, 140.0f, std::max(140.0f, height - rulerHeight() - kLaneHeight * 2 - kSplitter));
  const float topFrameH = height - editorHeight_ - kSplitter;
  const ImVec2 topA = outer, topB(outer.x + outerW, outer.y + topFrameH);
  const ImVec2 lowA(outer.x, outer.y + topFrameH + kSplitter), lowB(outer.x + outerW, outer.y + height);
  const float lowLine = lowA.y + kDockTitle * 0.5f;  // the lower frame's top edge, through its title
  dl->AddRectFilled(topA, topB, theme::kSurfacePanel, theme::kRadiusPanel);
  dl->AddRectFilled(ImVec2(lowA.x, lowLine), lowB, theme::kSurfacePanel, theme::kRadiusPanel);
  const ImVec2 origin(outer.x + kDockPad, outer.y + kDockPad);
  const float width = outerW - 2.0f * kDockPad;
  const float x0 = origin.x + kHeaderWidth;  // where time starts
  const float x1 = origin.x + width;
  lanesWidth_ = x1 - x0;
  const float topH = topFrameH - 2.0f * kDockPad;
  // Keep the playhead in view while the tape runs, and when it is moved (wind, jog) off screen.
  if (playing_ && timeToX(playhead_, x0) > x1 - 40.0f) scroll_ = playhead_ - (x1 - x0) * 0.1 / zoom_;
  if (!playing_ && playhead_ != shownPlayhead_ && (timeToX(playhead_, x0) < x0 || timeToX(playhead_, x0) > x1 - 40.0f))
    scroll_ = std::max(0.0, playhead_ - (x1 - x0) * 0.2 / zoom_);
  shownPlayhead_ = playhead_;
  // The tape never leaves the view: its end stays at least halfway in.
  const double visible = (x1 - x0) / zoom_;
  scroll_ = std::clamp(scroll_, 0.0, std::max(0.0, tapeExtent() - visible * 0.5));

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
  dl->AddRectFilled(origin, ImVec2(x0, origin.y + rulerHeight()), theme::kSurfacePanel);
  if (hiddenCount_ > 0) {
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 8.0f, origin.y + 1.0f));
    if (ImGui::SmallButton(std::format("{} hidden", hiddenCount_).c_str()))
      for (const auto& t : tape_)
        if (t.hidden) editTrack(t.id, [](midi::TapeTrack& x) { x.hidden = false; });
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("MIDI tracks hidden in the recorder: click to show them again");
  } else {
    dl->AddText(ImVec2(origin.x + 10.0f, origin.y + 4.0f), theme::kTextCaption, std::format("{} tracks", tracks_.size()).c_str());
  }
  drawAddAudio(origin, ImVec2(x0, origin.y + rulerHeight()));
  drawRuler(dl, ImVec2(x0, origin.y), ImVec2(x1, origin.y + rulerHeight()));
  // The L/R flags on the time row; the tempo markers on the bar row below it, next to the tracks.
  const float timeBottom = origin.y + rulerHeight() - (tempo_.bars ? kRulerBars : 0.0f);
  drawMarkers(dl, ImVec2(x0, origin.y), ImVec2(x1, timeBottom));
  if (tempo_.bars) drawTempoMarks(dl, ImVec2(x0, timeBottom), ImVec2(x1, origin.y + rulerHeight()));
  handleTimeArea("##ruler", ImVec2(x0, origin.y), ImVec2(x1, origin.y + rulerHeight()), x0, nullptr);
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
    rulerMenuAt_ = std::max(0.0, xToTime(ImGui::GetIO().MousePos.x, x0));
    ImGui::OpenPopup("##rulermenu");
  }
  if (ImGui::BeginPopup("##rulermenu")) {
    ImGui::TextDisabled("At %s", clock(rulerMenuAt_).c_str());
    if (ImGui::MenuItem("Left marker here", "I at the playhead")) setLeft(rulerMenuAt_);
    if (ImGui::MenuItem("Right marker here", "O at the playhead")) setRight(rulerMenuAt_);
    if (ImGui::MenuItem("Loop between the markers", "L", markers_.loop)) toggleLoop();
    ImGui::EndPopup();
  }
  armedBand(dl, origin.y, origin.y + rulerHeight());
  playheadLine(dl, origin.y, origin.y + rulerHeight());
  if (countdown_ > 0)  // the pre-roll's punch-in: a red mark on the ruler and down the lanes
    if (const float x = timeToX(playhead_ + countdown_, x0); x >= x0 && x <= x1) {
      dl->AddRectFilled(ImVec2(x - 1.5f, origin.y + 2.0f), ImVec2(x + 1.5f, origin.y + topH), withAlpha(theme::kStateRecord, 0.7f));
      dl->AddText(ImVec2(x + 5.0f, origin.y + 3.0f), theme::kStateRecord, "punch in");
    }
  if (const float x = timeToX(playhead_, x0); x >= x0 && x <= x1)
    dl->AddTriangleFilled(ImVec2(x - 6, origin.y + rulerHeight() - 8), ImVec2(x + 6, origin.y + rulerHeight() - 8),
                          ImVec2(x, origin.y + rulerHeight()), recording_ ? theme::kStateRecord : theme::kText);

  // The lanes: a header, then what's on the tape.
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + rulerHeight()));
  const auto& io = ImGui::GetIO();
  ImGui::BeginChild("##lanes", ImVec2(width, topH - rulerHeight() - kTimeBar), ImGuiChildFlags_None,
                    (io.KeySuper || io.KeyCtrl) ? 0 : ImGuiWindowFlags_NoScrollWithMouse);
  {
    auto* ldl = ImGui::GetWindowDrawList();
    const ImVec2 lo = ImGui::GetCursorScreenPos();
    float y = lo.y;
    laneSpans_.clear();
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
      auto& t = tracks_[i];
      ImGui::PushID(t.id.c_str());
      const float h = laneHeight(t), ch = controlHeight(t);
      laneSpans_.push_back({t.id, t.kind == Track::Kind::Audio, y, y + h});
      const ImVec2 la(x0, y), lb(x1, y + kLaneHeight - 1.0f), all(x1, y + h - 1.0f - ch);
      ldl->AddRectFilled(la, all, i % 2 ? theme::kSurfaceWell : theme::kSurfaceSlot);
      drawTakes(ldl, t, la, all);
      drawLaneContent(ldl, t, la, lb, false);
      handleLane(t, la, all, x0);
      if (ch > 0) drawControlLane(ldl, t, ImVec2(x0, y + h - ch), ImVec2(x1, y + h - 2.0f), x0);
      if (drag_ && drag_->over == t.id)  // a take dragged here goes onto this track
        ldl->AddRect(ImVec2(x0 + 1.0f, y + 1.0f), ImVec2(x1 - 1.0f, y + h - 3.0f), theme::kSelectPrimary, 3.0f, 0, 2.0f);
      drawTrackHeader(t, ImVec2(origin.x, y), ImVec2(x0 - 1.0f, y + h - 1.0f));
      // A line under each track, header and lane, so the tracks don't run together.
      ldl->AddRectFilled(ImVec2(origin.x, y + h - 2.0f), ImVec2(x1, y + h), theme::kBorderDivider);
      ImGui::PopID();
      y += h;
    }
    const float bottom = y;
    // Over the track headers the wheel scrolls the tracks (over the lanes it zooms).
    if (ImGui::IsWindowHovered() && io.MousePos.x < x0 && io.MouseWheel != 0.0f && !(io.KeySuper || io.KeyCtrl))
      ImGui::SetScrollY(std::max(0.0f, ImGui::GetScrollY() - io.MouseWheel * kLaneHeight * 0.5f));
    ImGui::SetCursorScreenPos(ImVec2(lo.x, bottom));
    ImGui::Dummy(ImVec2(1, 1));
    const float yA = ImGui::GetWindowPos().y, yB = std::min(bottom, yA + ImGui::GetWindowHeight());
    armedBand(ldl, yA, yB);
    if (snapLine_ && drag_)  // a dragged edge snapped here
      if (const float sx = timeToX(*snapLine_, x0); sx >= x0 && sx <= x1)
        ldl->AddLine(ImVec2(sx, yA), ImVec2(sx, yB), theme::kSelectPrimary, 1.0f);
    if (tempo_.bars)  // the bars down the lanes, faintly (beats fainter still)
      forEachBar(
          scroll_, scroll_ + (x1 - x0) / zoom_,
          [&](double t, int, bool) {
            if (const float x = timeToX(t, x0); x >= x0 && x <= x1) ldl->AddLine(ImVec2(x, yA), ImVec2(x, yB), withAlpha(theme::kBrandElectric, 0.16f));
          },
          [&](double t) {
            if (const float x = timeToX(t, x0); x >= x0 && x <= x1) ldl->AddLine(ImVec2(x, yA), ImVec2(x, yB), withAlpha(theme::kBorderDivider, 0.35f));
          });
    if (markers_.range()) {  // the loop's range down the lanes: its edges, and a tint when looping
      const float la = timeToX(markers_.left, x0), lb = timeToX(markers_.right, x0);
      const ImU32 edge = withAlpha(markers_.loop ? theme::kSurfaceMark : theme::kTextCaption, markers_.loop ? 0.55f : 0.3f);
      if (markers_.loop) ldl->AddRectFilled(ImVec2(std::max(x0, la), yA), ImVec2(std::min(x1, lb), yB), withAlpha(theme::kSurfaceMark, 0.05f));
      for (const float x : {la, lb})
        if (x >= x0 && x <= x1) ldl->AddLine(ImVec2(x, yA), ImVec2(x, yB), edge, 1.0f);
    }
    playheadLine(ldl, yA, yB);
    if (tracks_.empty())
      ldl->AddText(ImVec2(x0 + 12.0f, lo.y + 12.0f), theme::kTextCaption, "No tracks yet: MIDI tracks come from the MIDI view");
  }
  ImGui::EndChild();
  drawTimeBar(ImVec2(x0, origin.y + topH - kTimeBar), ImVec2(x1, origin.y + topH));

  // The splitter, between the docks: drag to give the lower one more or less room.
  const float sy = topB.y;
  ImGui::SetCursorScreenPos(ImVec2(origin.x, sy));
  ImGui::InvisibleButton("##split", ImVec2(width, kSplitter));
  if (ImGui::IsItemActive()) editorHeight_ -= io.MouseDelta.y;
  const bool splitHot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  if (splitHot) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  dl->AddLine(ImVec2(origin.x + width * 0.5f - 16.0f, sy + kSplitter * 0.5f), ImVec2(origin.x + width * 0.5f + 16.0f, sy + kSplitter * 0.5f),
              splitHot ? theme::kText : theme::kBorderFloating, 2.0f);

  // The lower dock: the header column at the left (room for effects later), the content from
  // where the lanes start.
  const float ey = lowA.y + kDockTitle, eb = lowB.y - kDockPad;
  dl->AddRectFilled(ImVec2(x0, ey), ImVec2(x1, eb), theme::kSurfaceWell);
  if (lower_ == Lower::Mixer) {
    drawMixer(ImVec2(x0, ey), ImVec2(x1, eb));  // the strips start where the lanes do
  } else if (auto* t = selectedTrack()) {
    if (t->kind == Track::Kind::Midi) drawPianoKeys(dl, *t, ImVec2(origin.x, ey), ImVec2(x0, eb));
    const ImVec2 ea(x0, ey), eb2(x1, eb);
    drawLaneContent(dl, *t, ea, eb2, true);
    handleTimeArea("##editor", ImVec2(x0, ey), eb2, x0, nullptr);
    armedBand(dl, ey, eb);
    playheadLine(dl, ey, eb);
  } else {
    dl->AddText(ImVec2(x0 + 12.0f, ey + 12.0f), theme::kTextCaption, "Click a track to see it here");
  }
  // The frames, over the docks' edges: a border, lit along its top.
  ui::dockFrame(dl, topA, topB);
  ui::dockFrame(dl, ImVec2(lowA.x, lowLine), lowB);
  // The lower dock's title on its frame: what it shows, in the track's colour.
  {
    std::string title = "Mixer";
    ImU32 dot = 0;
    if (lower_ == Lower::Sound) {
      const auto* t = selectedTrack();
      title = t ? t->name : std::string("Sound");
      if (t) dot = t->color ? fromRgb(t->color) : t->kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
    }
    const ImVec2 ts = ImGui::CalcTextSize(title.c_str());
    const float tx = origin.x + 14.0f + (dot ? 14.0f : 0.0f);
    dl->AddRectFilled(ImVec2(origin.x + 6.0f, lowLine - ts.y * 0.5f - 1.0f), ImVec2(tx + ts.x + 8.0f, lowLine + ts.y * 0.5f + 1.0f),
                      theme::kSurfaceWindow, theme::kRadiusFrame);
    if (dot) dl->AddCircleFilled(ImVec2(origin.x + 18.0f, lowLine), 4.5f, dot, 16);
    dl->AddText(ImVec2(tx, lowLine - ts.y * 0.5f), theme::kText, title.c_str());
  }
  // Its tabs, small, on the frame's top right corner.
  {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 1.0f));
    const float h = ImGui::GetFrameHeight(), w = ui::iconSegmentWidth();
    const float tx = x1 - 2.0f * w - 1.0f - 10.0f;
    dl->AddRectFilled(ImVec2(tx - 5.0f, lowLine - h * 0.5f - 2.0f), ImVec2(x1 - 5.0f, lowLine + h * 0.5f + 2.0f), theme::kSurfaceWindow,
                      theme::kRadiusFrame);
    ImGui::SetCursorScreenPos(ImVec2(tx, lowLine - h * 0.5f));
    if (ui::iconSegment("##lowerSound", ui::Icon::Wave, lower_ == Lower::Sound, theme::kControlOn, ui::Seg::First) && lower_ != Lower::Sound) {
      lower_ = Lower::Sound;
      saveSettings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sound: the selected track, larger (its notes or its waveform)");
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##lowerMixer", ui::Icon::Mixer, lower_ == Lower::Mixer, theme::kControlOn, ui::Seg::Last) && lower_ != Lower::Mixer) {
      lower_ = Lower::Mixer;
      saveSettings();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mixer: a strip per track and the tape's master");
    ImGui::PopStyleVar();
  }
  drawRemoveAsk();
  ImGui::SetCursorScreenPos(ImVec2(outer.x, outer.y + height));
}

}  // namespace tormix::desktop
