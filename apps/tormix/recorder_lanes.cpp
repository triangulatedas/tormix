// The recorder view's lanes: waveforms, takes and editing them, the ruler with its markers
// and tempo marks, the track headers, control lanes, and the body that holds them with the
// lower dock.
#include "recorder_view.hpp"

#include "key_bindings.hpp"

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
  return kLaneHeight + (takeLanesShown(t) ? kTakeRow * static_cast<float>(t.lanes) : 0.0f) + controlHeight(t);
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
  const int lane = static_cast<int>((y - a.y - kLaneHeight) / kTakeRow) + 1;  // a take lane: its takes there
  for (auto it = t.takes.rbegin(); it != t.takes.rend(); ++it)
    if (it->lane == lane && time >= it->begin && time < it->end) return &*it;
  return nullptr;
}

const RecorderView::Track::Clip* RecorderView::clipAt(const Track& t, double time) const {
  for (auto it = t.clips.rbegin(); it != t.clips.rend(); ++it)
    if (time >= it->begin && time < it->end) return &*it;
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
    const bool moved = drag_ && drag_->track == t.id &&
                       (drag_->kind == Drag::Kind::MoveClip ? drag_->clip == k.clip : drag_->take == k.id);
    if (moved) {
      const double d = drag_->now - drag_->grabbedAt;
      if (drag_->kind == Drag::Kind::Move || drag_->kind == Drag::Kind::MoveClip) s.begin = std::max(0.0, k.begin + d), s.end = s.begin + (k.end - k.begin), s.shift = s.begin - k.begin;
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
    if (top) {
      dl->AddRect(ImVec2(xa, y0 + 1), ImVec2(xb, y1 - 1), withAlpha(col, 0.5f), 3.0f);
      return;
    }
    const bool sel = selTrack_ == t.id && selTake_ == k.id;
    dl->AddRect(ImVec2(xa, y0 + 1), ImVec2(xb, y1 - 1), sel ? theme::kSelectPrimary : col, 3.0f, 0, sel ? 2.0f : 1.0f);
    // Its tag at the left end: grab it there to move the take (to another lane or track too).
    if (xb - xa > 20.0f) {
      const float gx = std::max(xa, a.x) + 4.0f, gy0 = y0 + kTakeRow * 0.35f, gy1 = y1 - kTakeRow * 0.2f;
      for (int i = 0; i < 3; ++i) dl->AddLine(ImVec2(gx + 2.5f * static_cast<float>(i), gy0), ImVec2(gx + 2.5f * static_cast<float>(i), gy1), withAlpha(theme::kText, 0.55f), 1.0f);
    }
  };
  for (const auto& k : t.takes) box(k, a.y, a.y + kLaneHeight, true);
  // The clips on the top lane: one box each around all their takes (white when selected).
  for (const auto& c : t.clips) {
    double cb = 1e300, ce = -1e300;
    for (const auto& k : t.takes)
      if (k.clip == c.id) {
        const Span s = spanOf(k);
        cb = std::min(cb, s.begin), ce = std::max(ce, s.end);
      }
    const float xa = timeToX(cb, a.x), xb = timeToX(ce, a.x);
    if (xb < a.x || xa > b.x) continue;
    const bool sel = selTrack_ == t.id && selClip_ == c.id;
    dl->AddRect(ImVec2(xa, a.y + 1), ImVec2(xb, a.y + kLaneHeight - 1), sel ? theme::kSelectPrimary : col, 3.0f, 0, sel ? 2.0f : 1.0f);
  }
  // The take lanes (when shown): lane N is take N of every clip, with its own notes.
  if (takeLanesShown(t)) {
    for (int lane = 1; lane <= t.lanes; ++lane) {
      const float y0 = a.y + kLaneHeight + kTakeRow * static_cast<float>(lane - 1);
      dl->AddRectFilled(ImVec2(a.x, y0), ImVec2(b.x, y0 + kTakeRow), theme::kSurfaceWell);
      if (drag_ && drag_->kind == Drag::Kind::Move && drag_->lane == lane && (drag_->over.empty() ? drag_->track == t.id : drag_->over == t.id))
        dl->AddRect(ImVec2(a.x + 1.0f, y0 + 1.0f), ImVec2(b.x - 1.0f, y0 + kTakeRow - 1.0f), theme::kSelectPrimary, 3.0f, 0, 2.0f);
    }
    for (const auto& k : t.takes) {
      const float y0 = a.y + kLaneHeight + kTakeRow * static_cast<float>(k.lane - 1), y1 = y0 + kTakeRow;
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
      dl->AddText(ImVec2(std::max(a.x, timeToX(k.begin, a.x)) + 14.0f, y0 + 2.0f), theme::kTextCaption,
                  std::format("Take {}", k.lane).c_str());
    }
    // The segments: white boxes (selected: filled, a solid edge; the others: a faint edge).
    auto rowOf = [&](int lane) { return a.y + kLaneHeight + kTakeRow * static_cast<float>(lane - 1); };
    for (const auto& sg : segments_) {
      if (sg.track != t.id || sg.lane > t.lanes) continue;
      const float y0 = rowOf(sg.lane), xa = timeToX(sg.from, a.x), xb = timeToX(sg.to, a.x);
      if (xb < a.x || xa > b.x) continue;
      if (sg.selected) dl->AddRectFilled(ImVec2(xa, y0 + 1.0f), ImVec2(xb, y0 + kTakeRow - 1.0f), theme::kSegmentFill, 2.0f);
      dl->AddRect(ImVec2(xa, y0 + 1.0f), ImVec2(xb, y0 + kTakeRow - 1.0f), sg.selected ? theme::kSegmentEdgeSelected : theme::kSegmentEdge,
                  2.0f, 0, sg.selected ? 1.5f : 1.0f);
    }
    // A segment being dragged out: over every lane from where it was pressed to the mouse.
    if (segDrag_ && segDrag_->track == t.id && segDrag_->kind == SegDrag::Kind::New && segDrag_->moved) {
      const int l0 = std::min(segDrag_->lane0, segDrag_->lane1), l1 = std::max(segDrag_->lane0, segDrag_->lane1);
      const float xa = timeToX(std::min(segDrag_->anchor, segDrag_->now), a.x), xb = timeToX(std::max(segDrag_->anchor, segDrag_->now), a.x);
      for (int lane = l0; lane <= l1; ++lane) {
        const float y0 = rowOf(lane);
        dl->AddRectFilled(ImVec2(xa, y0 + 1.0f), ImVec2(xb, y0 + kTakeRow - 1.0f), theme::kSegmentFill, 2.0f);
        dl->AddRect(ImVec2(xa, y0 + 1.0f), ImVec2(xb, y0 + kTakeRow - 1.0f), theme::kSegmentEdgeSelected, 2.0f, 0, 1.5f);
      }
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
  auto targets = snapTargets();
  for (const auto& t : tracks_)
    for (const auto& k : t.takes) {
      if (t.id == d.track && (k.id == d.take || (d.kind == Drag::Kind::MoveClip && k.clip == d.clip))) continue;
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

// The take lane (1 the first) at the mouse's height, in a track whose lane starts at `a`.
int RecorderView::takeLaneAt(const Track& t, ImVec2 a) {
  return std::clamp(static_cast<int>((ImGui::GetIO().MousePos.y - a.y - kLaneHeight) / kTakeRow) + 1, 1, t.lanes);
}

RecorderView::LaneMouse RecorderView::laneMouse(const Track& t, ImVec2 a, float x0, bool over) const {
  const auto& io = ImGui::GetIO();
  LaneMouse m;
  m.tm = std::max(0.0, xToTime(io.MousePos.x, x0));
  m.onTop = io.MousePos.y < a.y + kLaneHeight;
  if (over) m.box = takeAt(t, m.tm, io.MousePos.y, a);
  if (m.box) {
    const float xa = timeToX(m.box->begin, x0);
    if (std::abs(io.MousePos.x - xa) < 6.0f) m.edge = Drag::Kind::TrimBegin;
    else if (std::abs(io.MousePos.x - timeToX(m.box->end, x0)) < 6.0f) m.edge = Drag::Kind::TrimEnd;
    m.onTag = io.MousePos.x >= xa + 3.0f && io.MousePos.x < xa + 16.0f;
  }
  if (m.onTop && m.box) {
    const auto it = std::ranges::find(t.clips, m.box->clip, &Track::Clip::id);
    m.clip = it == t.clips.end() ? nullptr : &*it;
  } else if (m.onTop) {
    m.clip = clipAt(t, m.tm);
  }
  if (!m.onTop && takeLanesShown(t)) m.lane = takeLaneAt(t, a);
  if (m.lane > 0 && tool_ == Tool::Select)
    for (int i = 0; i < static_cast<int>(segments_.size()); ++i) {
      const auto& sg = segments_[static_cast<std::size_t>(i)];
      if (sg.track != t.id || sg.lane != m.lane) continue;
      const float xa = timeToX(sg.from, x0), xb = timeToX(sg.to, x0);
      if (io.MousePos.x < xa - 5.0f || io.MousePos.x > xb + 5.0f) continue;
      m.segUnder = i;
      if (std::abs(io.MousePos.x - xa) < 5.0f) m.segEdge = SegDrag::Kind::Begin;
      else if (std::abs(io.MousePos.x - xb) < 5.0f) m.segEdge = SegDrag::Kind::End;
    }
  return m;
}

// The mouse pointer and tooltip that say what a press does.
void RecorderView::laneHover(const LaneMouse& m, ImVec2 a, ImVec2 b) const {
  const auto& io = ImGui::GetIO();
  if (m.segEdge) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    ImGui::SetTooltip("Drag to change the segment's range");
  } else if (tool_ == Tool::Razor) {
    ImGui::GetWindowDrawList()->AddLine(ImVec2(io.MousePos.x, a.y), ImVec2(io.MousePos.x, b.y), theme::kStateRecord, 1.5f);
    if (m.box) ImGui::SetTooltip("Click to cut the take here");
  } else if (m.onTop && m.clip) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  } else if (m.box) {
    ImGui::SetMouseCursor(m.edge ? ImGuiMouseCursor_ResizeEW : m.onTag ? ImGuiMouseCursor_Hand : ImGuiMouseCursor_Arrow);
    if (m.onTag) ImGui::SetTooltip("Drag to move this take: in time, to another take lane, or to another track");
  }
}

void RecorderView::lanePress(const Track& t, const LaneMouse& m) {
  const auto& io = ImGui::GetIO();
  const bool takeGrip = m.box && !m.onTop && (m.edge || m.onTag);
  const bool segmentPress = m.lane > 0 && tool_ == Tool::Select && (m.segEdge || !takeGrip);
  selected_ = t.id;
  scrubbing_ = false;
  if (tool_ == Tool::Razor) {
    if (m.box) editTape([&](midi::Tape& tape) { return tape.cutTake(t.id, m.box->id, m.tm); });
  } else if (segmentPress) {  // a segment: a new one, or its edge, or a click on it
    controlSel_.reset();
    SegDrag d;
    d.track = t.id;
    d.pressX = io.MousePos.x, d.pressY = io.MousePos.y;
    d.add = io.KeySuper || io.KeyCtrl;
    d.range = io.KeyShift;
    if (m.segEdge) {
      d.kind = *m.segEdge;
      d.index = m.segUnder;
    } else {
      d.index = m.segUnder;
      d.lane0 = d.lane1 = m.lane;
      d.anchor = d.now = snapSegment(m.tm);
      d.take = m.box ? m.box->id : 0;
    }
    segDrag_ = d;
  } else if (m.onTop && m.clip) {  // the clip: all its takes, in time or to another track
    segments_.clear();
    selTrack_ = t.id;
    selClip_ = m.clip->id;
    selTake_ = 0;
    drag_ = Drag{Drag::Kind::MoveClip, t.id, 0, m.tm, m.clip->begin, m.clip->end, m.tm, {}, m.clip->id, 0};
  } else if (m.box) {
    if (!(io.KeySuper || io.KeyCtrl)) segments_.clear();
    selTrack_ = t.id;
    selTake_ = m.box->id;
    selClip_ = 0;
    if (m.edge) drag_ = Drag{*m.edge, t.id, m.box->id, m.tm, m.box->begin, m.box->end, m.tm, {}, 0, 0};
    else if (m.onTag) drag_ = Drag{Drag::Kind::Move, t.id, m.box->id, m.tm, m.box->begin, m.box->end, m.tm, {}, 0, 0};
  } else {
    selTake_ = selClip_ = 0;
    segments_.clear();
    scrubbing_ = true;
  }
}

void RecorderView::dragSegment(const Track& t, double tm, ImVec2 a) {
  const auto& io = ImGui::GetIO();
  auto& d = *segDrag_;
  d.moved |= std::abs(io.MousePos.x - d.pressX) > 3.0f || std::abs(io.MousePos.y - d.pressY) > 3.0f;
  const double at = snapSegment(tm);
  if (d.kind == SegDrag::Kind::New) {
    d.now = at;
    if (takeLanesShown(t)) d.lane1 = takeLaneAt(t, a);
    if (d.moved) {
      const int lanes = std::abs(d.lane1 - d.lane0) + 1;
      ImGui::SetTooltip("%s", std::format("{}: {} to {}{}", lanes > 1 ? std::format("{} segments", lanes) : std::string("A segment"),
                                          clock(std::min(d.anchor, d.now)), clock(std::max(d.anchor, d.now)),
                                          d.add ? "  (one more)" : "").c_str());
    }
  } else if (d.index >= 0 && d.index < static_cast<int>(segments_.size())) {
    auto& sg = segments_[static_cast<std::size_t>(d.index)];
    if (d.kind == SegDrag::Kind::Begin) sg.from = std::min(at, sg.to - 0.01);
    else sg.to = std::max(at, sg.from + 0.01);
  }
}

void RecorderView::dragTake(const Track& t, double tm) {
  const auto& io = ImGui::GetIO();
  drag_->now = snapDrag(*drag_, tm);
  const double d = drag_->now - drag_->grabbedAt;
  // Where it goes: another track of the same kind, and (a take) the take lane the mouse is over.
  drag_->over.clear();
  drag_->lane = 0;
  const bool moving = drag_->kind == Drag::Kind::Move || drag_->kind == Drag::Kind::MoveClip;
  if (moving)
    for (const auto& s : laneSpans_) {
      if (io.MousePos.y < s.y0 || io.MousePos.y >= s.y1 || s.audio != (t.kind == Track::Kind::Audio)) continue;
      if (s.id != t.id) drag_->over = s.id;
      if (drag_->kind == Drag::Kind::Move && s.lanes > 0) {
        const int lane = static_cast<int>((io.MousePos.y - s.y0 - kLaneHeight) / kTakeRow) + 1;
        if (io.MousePos.y >= s.y0 + kLaneHeight && lane <= s.lanes) drag_->lane = lane;
      }
    }
  const std::string what = drag_->kind == Drag::Kind::MoveClip ? "The clip (all its takes)" : "This take";
  std::string where;
  if (!drag_->over.empty()) {
    const auto to = std::ranges::find(tracks_, drag_->over, &Track::id);
    where = " to " + (to == tracks_.end() ? drag_->over : to->name);
  }
  if (drag_->lane > 0) where += std::format("{}take lane {}", where.empty() ? " to " : ", ", drag_->lane);
  if (std::abs(d) > 0.005) where += std::format("{}{:+.2f} s", where.empty() ? " " : ", ", d);
  if (moving && !where.empty()) ImGui::SetTooltip("%s", (what + where).c_str());
  else if (std::abs(d) > 0.005) ImGui::SetTooltip("%s%.2f s", d > 0 ? "+" : "", d);
}

// A click on a segment: only it, or (Cmd) in or out, or (Shift) the range from the last one.
void RecorderView::clickSegment(const Track& t, const SegDrag& d) {
  auto& sg = segments_[static_cast<std::size_t>(d.index)];  // not after segments_ changes below
  int take = sg.take;
  const bool anchorOk = segAnchor_ >= 0 && segAnchor_ < static_cast<int>(segments_.size()) &&
                        segments_[static_cast<std::size_t>(segAnchor_)].track == sg.track;
  if (d.add) {  // in or out (a take's box: gone when out)
    sg.selected = !sg.selected;
    segAnchor_ = d.index;
    if (!sg.selected) take = 0;
    if (!sg.selected && sg.take) segments_.erase(segments_.begin() + d.index), segAnchor_ = -1;
  } else if (d.range && anchorOk) {  // the range from the last one clicked: in time, and the lanes between
    const auto& an = segments_[static_cast<std::size_t>(segAnchor_)];
    const double from = std::min(an.from, sg.from), to = std::max(an.to, sg.to);
    const int l0 = std::min(an.lane, sg.lane), l1 = std::max(an.lane, sg.lane);
    const std::string track = sg.track;
    for (auto& o : segments_)
      o.selected = o.track == track && o.lane >= l0 && o.lane <= l1 && o.from < to && from < o.to;
  } else {  // only it: other takes' boxes go, drawn segments stay (not selected)
    const Segment keep = sg;
    std::erase_if(segments_, [&](const Segment& o) { return o.take && !(o.track == keep.track && o.take == keep.take); });
    for (auto& o : segments_) o.selected = o.track == keep.track && o.lane == keep.lane && o.from == keep.from && o.to == keep.to;
    segAnchor_ = static_cast<int>(std::ranges::find_if(segments_, &Segment::selected) - segments_.begin());
  }
  selTake_ = take;
  selClip_ = 0;
  selTrack_ = t.id;
}

void RecorderView::clickTake(const Track& t, const SegDrag& d, const Track::Box& take) {
  // A click on a take: what it shows is selected, as a segment (Cmd: one more; Shift: a range).
  Segment seg{t.id, take.lane, take.begin, take.end, true, take.id};
  if (d.add) {
    addSegment(seg);
  } else if (d.range && segAnchor_ >= 0 && segAnchor_ < static_cast<int>(segments_.size()) &&
             segments_[static_cast<std::size_t>(segAnchor_)].track == t.id) {
    const auto an = segments_[static_cast<std::size_t>(segAnchor_)];
    const double from = std::min(an.from, seg.from), to = std::max(an.to, seg.to);
    const int l0 = std::min(an.lane, seg.lane), l1 = std::max(an.lane, seg.lane);
    for (const auto& o : t.takes)  // every take in the range is selected
      if (o.lane >= l0 && o.lane <= l1 && o.begin < to && from < o.end) addSegment({t.id, o.lane, o.begin, o.end, true, o.id});
    for (auto& o : segments_) o.selected = o.track == t.id && o.lane >= l0 && o.lane <= l1 && o.from < to && from < o.to;
  } else {
    segments_.clear();
    addSegment(seg);
  }
  if (!d.range) segAnchor_ = static_cast<int>(segments_.size()) - 1;
  selTrack_ = t.id;
  selTake_ = d.take;
  selClip_ = 0;
}

void RecorderView::releaseSegment(const Track& t) {
  const SegDrag d = *segDrag_;
  segDrag_.reset();
  const bool valid = d.index >= 0 && d.index < static_cast<int>(segments_.size());
  if (d.kind != SegDrag::Kind::New) {
    if (valid) {  // its new range: joined with any it now overlaps
      Segment sg = segments_[static_cast<std::size_t>(d.index)];
      segments_.erase(segments_.begin() + d.index);
      addSegment(std::move(sg));
      segAnchor_ = static_cast<int>(segments_.size()) - 1;
    }
  } else if (d.moved) {  // dragged out: a segment on each lane it crossed
    if (!d.add) segments_.clear();
    const double from = std::min(d.anchor, d.now), to = std::max(d.anchor, d.now);
    for (int lane = std::min(d.lane0, d.lane1); lane <= std::max(d.lane0, d.lane1); ++lane) addSegment({t.id, lane, from, to, true});
    segAnchor_ = segments_.empty() ? -1 : static_cast<int>(segments_.size()) - 1;
    selTake_ = selClip_ = 0;
    selTrack_ = t.id;
  } else if (valid) {  // a click on a segment
    clickSegment(t, d);
  } else if (const auto k = std::ranges::find(t.takes, d.take, &Track::Box::id); d.take && k != t.takes.end()) {
    clickTake(t, d, *k);
  } else {  // empty space: no segments
    if (!d.add) segments_.clear(), segAnchor_ = -1;
    selTrack_ = t.id;
    selTake_ = selClip_ = 0;
  }
}

void RecorderView::releaseTake() {
  const Drag d = *drag_;
  drag_.reset();
  snapLine_.reset();
  const double by = std::abs(d.now - d.grabbedAt) > 0.005 ? d.now - d.grabbedAt : 0.0;
  const std::string to = d.over.empty() ? d.track : d.over;
  bool moved = false;
  switch (d.kind) {
    case Drag::Kind::MoveClip:
      editTape([&](midi::Tape& tape) { return moved = tape.moveClip(d.track, d.clip, to, by); });
      if (moved && to != d.track) selected_ = selTrack_ = to, selClip_ = 0;
      break;
    case Drag::Kind::Move:
      editTape([&](midi::Tape& tape) { return moved = tape.moveTakeTo(d.track, d.take, to, d.lane, by); });
      if (moved) selected_ = selTrack_ = to;
      break;
    case Drag::Kind::TrimBegin:
      if (by != 0) editTape([&](midi::Tape& tape) { return tape.trimTake(d.track, d.take, std::min(d.begin + by, d.end - 0.05), d.end); });
      break;
    case Drag::Kind::TrimEnd:
      if (by != 0) editTape([&](midi::Tape& tape) { return tape.trimTake(d.track, d.take, d.begin, std::max(d.end + by, d.begin + 0.05)); });
      break;
  }
}

// Right-click: a segment, a clip on the top lane, or a take in its lane: what can be done with it.
void RecorderView::openLaneMenu(const Track& t, const LaneMouse& m) {
  menuTrack_ = t.id;  // Paste here: this track, where the mouse is
  menuAt_ = snapSegment(m.tm);
  if (m.segUnder >= 0) {  // a segment: it joins the selection (only it, when it wasn't in it)
    auto& sg = segments_[static_cast<std::size_t>(m.segUnder)];
    if (!sg.selected) {
      for (auto& o : segments_) o.selected = false;
      sg.selected = true;
      segAnchor_ = m.segUnder;
    }
    selTake_ = selClip_ = 0;
    ImGui::OpenPopup("##segmenu");
  } else if (m.onTop && m.clip) {
    selTrack_ = t.id;
    selClip_ = m.clip->id;
    selTake_ = 0;
    ImGui::OpenPopup("##clipmenu");
  } else if (m.box) {
    selTrack_ = t.id;
    selTake_ = m.box->id;
    selClip_ = 0;
    if (!m.onTop) {  // a take: selected as by a click (its box), for Copy
      segments_.clear();
      addSegment({t.id, m.box->lane, m.box->begin, m.box->end, true, m.box->id});
      segAnchor_ = 0;
    }
    ImGui::OpenPopup("##takemenu");
  } else {
    ImGui::OpenPopup("##lanemenu");  // empty space: paste
  }
}

void RecorderView::segmentMenu(const Track& t) {
  if (!anySegmentSelected()) return ImGui::CloseCurrentPopup();
  const bool oneClip = segmentsClip().second != 0;
  if (ImGui::MenuItem("Combine into the comp", nullptr, false, oneClip)) combineSegments();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(oneClip ? "The segments become the clip's one take; its takes are deleted,\nand what was outside the segments with them"
                              : "The segments must be in one clip");
  // One take clicked: Set as comp, as on the take itself.
  const auto one = std::ranges::count_if(segments_, &Segment::selected) == 1
                       ? std::ranges::find_if(segments_, &Segment::selected) : segments_.end();
  if (one != segments_.end() && one->take) {
    const auto k = std::ranges::find(t.takes, one->take, &Track::Box::id);
    const bool others = k != t.takes.end() &&
                        std::ranges::any_of(t.takes, [&](const Track::Box& o) { return o.clip == k->clip && o.id != k->id; });
    if (ImGui::MenuItem("Set as comp", nullptr, false, k != t.takes.end() && (others || k->lane != 1))) setAsComp(t.id, one->take);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("This take becomes the clip: its other takes are deleted");
    if (k != t.takes.end() && t.kind == Track::Kind::Audio) findNotesMenu(t, *k);
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Copy", menuKey("Cmd+C").c_str())) copySelection(false);
  if (ImGui::MenuItem("Cut", menuKey("Cmd+X").c_str())) copySelection(true);
  pasteMenuItem();
  const bool takes = std::ranges::all_of(segments_, [](const Segment& x) { return !x.selected || x.take; });
  if (ImGui::MenuItem(takes ? "Delete" : "Delete the notes in them", "Backspace")) deleteSelected();
}

void RecorderView::clipMenu(const Track& t) {
  if (std::ranges::none_of(t.clips, [&](const Track::Clip& c) { return c.id == selClip_; })) return ImGui::CloseCurrentPopup();
  if (ImGui::MenuItem("Copy", menuKey("Cmd+C").c_str(), false, t.kind == Track::Kind::Midi)) copySelection(false);
  if (ImGui::MenuItem("Cut", menuKey("Cmd+X").c_str(), false, t.kind == Track::Kind::Midi)) copySelection(true);
  pasteMenuItem();
  if (t.kind == Track::Kind::Audio) {
    // The take that plays where the mouse was: the newest there (snapping may have moved
    // the time just outside the clip: then the clip's newest).
    const Track::Box* under = nullptr;
    for (const auto& k : t.takes)
      if (k.clip == selClip_ && (!under || (menuAt_ >= k.begin && menuAt_ <= k.end) || !(menuAt_ >= under->begin && menuAt_ <= under->end)))
        under = &k;
    if (under) findNotesMenu(t, *under);
  }
  if (ImGui::MenuItem("Delete the clip (all its takes)", "Backspace")) deleteSelected();
}

void RecorderView::takeMenu(const Track& t) {
  const auto it = std::ranges::find(t.takes, selTake_, &Track::Box::id);
  if (it == t.takes.end()) return ImGui::CloseCurrentPopup();
  if (ImGui::MenuItem("Cut at the playhead", "C", false, playhead_ > it->begin && playhead_ < it->end))
    editTape([&](midi::Tape& tape) { return tape.cutTake(t.id, it->id, playhead_); });
  if (t.kind == Track::Kind::Audio) findNotesMenu(t, *it);
  if (ImGui::MenuItem("Delete the pre-recording", nullptr, false, it->pre > it->begin + 0.01))
    editTape([&](midi::Tape& tape) { return tape.deletePre(t.id, it->id); });
  const bool others = std::ranges::any_of(t.takes, [&](const Track::Box& o) { return o.clip == it->clip && o.id != it->id; });
  if (ImGui::MenuItem("Set as comp", nullptr, false, others || it->lane != 1)) setAsComp(t.id, it->id);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("This take becomes the clip: its other takes are deleted");
  if (ImGui::MenuItem("Copy", menuKey("Cmd+C").c_str(), false, t.kind == Track::Kind::Midi)) copySelection(false);
  pasteMenuItem();
  if (ImGui::MenuItem("Delete the take", "Backspace")) deleteSelected();
}

void RecorderView::handleLane(Track& t, ImVec2 a, ImVec2 b, float x0) {
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##lane", ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
  const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
  const bool pressed = ImGui::IsItemActivated(), released = ImGui::IsItemDeactivated();
  const auto m = laneMouse(t, a, x0, hovered || active);
  if (hovered && !drag_ && !segDrag_) laneHover(m, a, b);
  if (pressed) lanePress(t, m);
  if (active && segDrag_ && segDrag_->track == t.id) dragSegment(t, m.tm, a);
  else if (active && drag_ && drag_->track == t.id) dragTake(t, m.tm);
  else if (active && scrubbing_ && std::abs(m.tm - playhead_) > 1e-3) locate(m.tm);
  if (released && segDrag_ && segDrag_->track == t.id) releaseSegment(t);
  if (released && drag_ && drag_->track == t.id) releaseTake();
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) openLaneMenu(t, m);
  const auto popup = [](const char* id, const auto& draw) {
    if (!ImGui::BeginPopup(id)) return;
    draw();
    ImGui::EndPopup();
  };
  popup("##lanemenu", [&] { pasteMenuItem(); });
  popup("##segmenu", [&] { segmentMenu(t); });
  popup("##clipmenu", [&] { clipMenu(t); });
  popup("##takemenu", [&] { takeMenu(t); });
  if (hovered) wheelOverTime(x0);  // zoom and scroll, as over the ruler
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
// Drag a chip along the bars, click it to change it; right-click or Backspace over it removes
// it; double-click the row to add one.
void RecorderView::drawTempoMarks(ImDrawList* dl, ImVec2 a, ImVec2 b) {
  const auto& io = ImGui::GetIO();
  auto t = tempo_;
  bool anyHot = false;
  int removeBar = 0;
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
    // Removing a marker: right-click it, or Backspace/Delete with the mouse over it.
    if (sec.mark.bar > 1 && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
      markEdit_ = sec.mark.bar;
      ImGui::OpenPopup("##markmenu");
    }
    if (sec.mark.bar > 1 && ImGui::IsItemHovered() && !ImGui::IsItemActive() &&
        (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)))
      removeBar = sec.mark.bar;
    if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
      ImGui::SetTooltip(sec.mark.bar == 1 ? "The starting tempo and time signature.  Click to change"
                                          : "Tempo marker at bar %d.  Drag along the bars to move it; click to change it.\n"
                                            "Remove it: right-click, or Backspace with the mouse over it", sec.mark.bar);
    if (hot && sec.mark.bar > 1) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    const ImU32 bg = sec.mark.bar == 1 ? withAlpha(theme::kBrandElectric, hot ? 0.9f : 0.55f) : withAlpha(theme::kBrandSpark, hot ? 1.0f : 0.75f);
    dl->AddRectFilled(ImVec2(x, a.y + 1.0f), ImVec2(x + w, b.y - 1.0f), bg, 3.0f, ImDrawFlags_RoundCornersRight);
    dl->AddText(ImGui::GetFont(), fs, ImVec2(x + 5.0f, a.y + (b.y - a.y - fs) * 0.5f), theme::kTextOnLit, text.c_str());
  }
  dl->PopClipRect();
  bool openEdit = false;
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
  if (ImGui::BeginPopup("##markmenu")) {
    ImGui::TextDisabled("Tempo marker at bar %d", markEdit_);
    if (ImGui::MenuItem("Change it...")) openEdit = true;
    if (ImGui::MenuItem("Remove it", "Backspace")) removeBar = markEdit_;
    ImGui::EndPopup();
  }
  if (openEdit) ImGui::OpenPopup("##markpop");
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
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove this marker  (Backspace)");
      if (!ImGui::IsAnyItemActive() && (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false))) {
        removeBar = markEdit_;
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndPopup();
  }
  markKeys_ = anyHot || ImGui::IsPopupOpen("##markpop") || ImGui::IsPopupOpen("##markmenu");
  if (removeBar > 1) {
    t.remove(removeBar);
    status_ = std::format("Removed the tempo marker at bar {}", removeBar);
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
    const float velH = large ? stripHeight() : 0.0f;
    const bool velocities = large && stripOpen_ && !stripControl_;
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
      if (velocities)
        for (const int v : {32, 64, 96, 127})  // the velocity scale's lines (its numbers at the left)
          dl->AddLine(ImVec2(a.x, velocityY(b.y, v)), ImVec2(b.x, velocityY(b.y, v)), withAlpha(theme::kBorderDivider, v == 64 ? 0.6f : 0.3f));
    }
    for (const auto& n : t.notes) {
      const float x0 = timeToX(n.start, a.x), x1 = std::max(x0 + 2.0f, timeToX(n.start + n.length, a.x));
      if (x1 < a.x || x0 > b.x) continue;
      const float y1 = bottom - static_cast<float>(n.pitch - low) * rowH;
      const float y0 = y1 - std::max(2.0f, rowH - (large ? 1.0f : 0.0f));
      const float v = 0.45f + 0.55f * static_cast<float>(n.velocity) / 127.0f;
      dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), withAlpha(col, v * alpha), large ? 2.0f : 1.0f);
      if (velocities) {  // its velocity: a bar as high as it is
        const int vel = shownVelocity(t, n);
        const float va = (0.45f + 0.55f * static_cast<float>(vel) / 127.0f) * alpha;
        dl->AddRectFilled(ImVec2(x0, velocityY(b.y, vel)), ImVec2(x0 + 3.0f, b.y - 2.0f), withAlpha(col, va));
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
  const float bottom = b.y - stripHeight();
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
  // The velocity strip's scale at the right edge, by the lines across it (its name and
  // choices: drawStripHeader).
  if (stripOpen_ && !stripControl_)
  for (const int v : {32, 64, 96, 127}) {
    const auto text = std::to_string(v);
    const float y = velocityY(b.y, v);
    dl->AddText(ImVec2(b.x - ImGui::CalcTextSize(text.c_str()).x - 6.0f, y - ImGui::GetFontSize() * 0.5f), theme::kTextCaption,
                text.c_str());
  }
  dl->PopClipRect();
}

float RecorderView::stripHeight() const { return stripOpen_ ? kVelocityHeight : kStripFolded; }

void RecorderView::drawStripHeader(Track& t, ImVec2 a, ImVec2 b) {
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddLine(ImVec2(a.x + 6.0f, a.y), ImVec2(b.x, a.y), theme::kBorderDivider);
  // Fold / open: a chevron (down: open, right: folded).
  const float cs = 16.0f;
  ImGui::SetCursorScreenPos(ImVec2(a.x + 6.0f, a.y + 3.0f));
  if (ImGui::InvisibleButton("##stripfold", ImVec2(cs, cs))) {
    stripOpen_ = !stripOpen_;
    saveSettings();
  }
  const bool hot = ImGui::IsItemHovered();
  if (hot) ImGui::SetTooltip(stripOpen_ ? "Fold the strip: more room for the notes" : "Open the strip");
  {
    const ImVec2 c(a.x + 6.0f + cs * 0.5f, a.y + 3.0f + cs * 0.5f);
    const ImU32 ink = hot ? theme::kText : theme::kTextCaption;
    if (stripOpen_) dl->AddTriangleFilled(ImVec2(c.x - 4.5f, c.y - 2.5f), ImVec2(c.x + 4.5f, c.y - 2.5f), ImVec2(c.x, c.y + 3.0f), ink);
    else dl->AddTriangleFilled(ImVec2(c.x - 2.5f, c.y - 4.5f), ImVec2(c.x - 2.5f, c.y + 4.5f), ImVec2(c.x + 3.0f, c.y), ink);
  }
  // What it shows: velocity, or one of the controls this track holds.
  const std::string name = stripControl_ ? midi::controlName(*stripControl_) : std::string("Velocity");
  const float w = std::min(170.0f, b.x - a.x - cs - 56.0f);
  ImGui::SetCursorScreenPos(ImVec2(a.x + 10.0f + cs, a.y + 1.0f));
  ImGui::SetNextItemWidth(w);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 1.0f));
  if (ImGui::BeginCombo("##stripshow", name.c_str(), ImGuiComboFlags_HeightLarge)) {
    if (ImGui::Selectable("Velocity", !stripControl_)) {
      stripControl_.reset();
      stripOpen_ = true;
      saveSettings();
    }
    if (!t.kinds.empty()) ImGui::Separator();
    for (const auto& k : t.kinds)
      if (ImGui::Selectable(midi::controlName(k).c_str(), stripControl_ && *stripControl_ == k)) {
        stripControl_ = k;
        stripOpen_ = true;
        saveSettings();
      }
    if (t.kinds.empty()) ImGui::TextDisabled("No controllers, pedal or bend on this track");
    ImGui::EndCombo();
  }
  ImGui::PopStyleVar();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("What the strip shows: the notes' velocities, or a control this track holds");
}

void RecorderView::drawVelocityEditor(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b) {
  const auto& io = ImGui::GetIO();
  auto where = [&](double at) {
    if (!tempo_.bars) return clock(at);
    const auto [bar, beat] = tempo_.barBeat(at);
    return std::format("bar {} beat {}", bar, beat);
  };
  // The note under the mouse: the nearest stem (within a few pixels), the higher point if two meet.
  auto noteAt = [&](float mx, float my) -> const Note* {
    const Note* best = nullptr;
    float bestD = 6.0f;
    for (const auto& n : t.notes) {
      const float d = std::abs(timeToX(n.start, a.x) + 1.0f - mx);
      if (d < bestD - 0.5f || (best && std::abs(d - bestD) <= 0.5f &&
                               std::abs(velocityY(b.y, n.velocity) - my) < std::abs(velocityY(b.y, best->velocity) - my))) {
        best = &n;
        bestD = d;
      }
    }
    return best;
  };
  auto valueAt = [&](float y) {
    return std::clamp(static_cast<int>(std::lround((velocityY(b.y, 0) - y) / (velocityY(b.y, 0) - velocityY(b.y, 127)) * 127.0f)), 1, 127);
  };
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##velocity", ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
  const bool hovered = ImGui::IsItemHovered();
  if (ImGui::IsItemActivated())
    if (const auto* n = noteAt(io.MousePos.x, io.MousePos.y)) velDrag_ = VelocityDrag{t.id, n->start, n->pitch, n->velocity};
  if (ImGui::IsItemActive() && velDrag_) velDrag_->value = valueAt(io.MousePos.y);
  if (ImGui::IsItemDeactivated() && velDrag_) {
    const auto d = *velDrag_;
    velDrag_.reset();
    if (deck_)
      deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
        tape.setVelocities(d.track, {{.start = d.start, .key = d.key, .velocity = d.value}});
      });
    status_ = std::format("Velocity {} ({} at {})", d.value, midi::noteName(d.key), where(d.start));
    sync();
  }
  if (ImGui::IsItemHovered()) wheelOverTime(a.x);
  // The bar being set or under the mouse: lit, its value in a tooltip.
  const Note* shown = nullptr;
  if (velDrag_ && velDrag_->track == t.id) {
    for (const auto& n : t.notes)
      if (n.pitch == velDrag_->key && std::abs(n.start - velDrag_->start) < 1e-6) shown = &n;
  } else if (hovered) {
    shown = noteAt(io.MousePos.x, io.MousePos.y);
  }
  if (!shown) return;
  const int v = shownVelocity(t, *shown);
  const float sx = timeToX(shown->start, a.x);
  dl->AddRectFilled(ImVec2(sx, velocityY(b.y, v)), ImVec2(sx + 3.0f, b.y - 2.0f), theme::kText);
  ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  ImGui::SetTooltip("Velocity %d\n%s at %s\nDrag up or down to change it", v, midi::noteName(shown->pitch).c_str(),
                    where(shown->start).c_str());
}

namespace {
constexpr float kButton = 18.0f;  // a track header's buttons
constexpr float kPad = 10.0f;
}  // namespace

// Three rows: the name with the buttons at its right (control lane, takes, record, mute);
// the symbol and where it plays; the sound it plays. Rows 2 and 3 have the width to
// themselves. Each place is worked out once here, so text never runs under a button.
RecorderView::HeaderPlaces RecorderView::layOutHeader(const Track& t, ImVec2 a, ImVec2 b) const {
  HeaderPlaces g;
  g.a = a, g.b = b;
  g.y = a.y + 4.0f;
  g.row2 = a.y + 31.0f, g.row3 = a.y + 48.0f;
  g.takesW = hasTakeLanes(t) ? 24.0f + ImGui::CalcTextSize(std::to_string(t.lanes).c_str()).x : 0.0f;
  g.recLeft = b.x - 2 * kButton - 10.0f;
  g.takesLeft = g.takesW > 0 ? g.recLeft - 4.0f - g.takesW : g.recLeft;
  g.laneLeft = t.kind == Track::Kind::Midi ? g.takesLeft - 4.0f - kButton : g.takesLeft;
  g.why = t.kind == Track::Kind::Audio && audio.problem ? audio.problem(t.id) : std::string{};
  g.rowRight = b.x - 6.0f - (g.why.empty() ? 0.0f : 20.0f);
  return g;
}

// MIDI: the icon at `ic` is a button choosing the track's symbol (as in the MIDI view).
// Submitted before the header's own click area, which would otherwise take its clicks.
// Returns whether the mouse is on it.
bool RecorderView::headerSymbol(const Track& t, ImVec2 ic, float is) {
  auto* dl = ImGui::GetWindowDrawList();
  ImGui::SetCursorScreenPos(ImVec2(ic.x - is * 0.5f - 3.0f, ic.y - is * 0.5f - 3.0f));
  if (ImGui::InvisibleButton("##kind", ImVec2(is + 6.0f, is + 6.0f))) ImGui::OpenPopup("##kinds");
  const bool iconHot = ImGui::IsItemHovered();
  if (iconHot) {
    dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), theme::kControlButtonHover, theme::kRadiusFrame);
    std::string name = "none chosen";
    for (const auto& k : ui::instrumentKinds())
      if (k.id == t.symbol) name = std::string(k.name);
    ImGui::SetTooltip("What this track plays: %s\nClick to choose its symbol", name.c_str());
  }
  if (ImGui::BeginPopup("##kinds")) {
    std::string kind = t.symbol;
    if (ui::kindGrid(kind)) midiSide.setKind(t.id, kind);
    ImGui::EndPopup();
  }
  return iconHot;
}

// Row 3: the sound it plays (MIDI), under where it plays. A software instrument's is a
// button: its sound browser (or its own window, for plug-ins with their own browser).
void RecorderView::headerSound(const Track& t, const HeaderPlaces& g, float tx, bool iconHot) {
  auto* dl = ImGui::GetWindowDrawList();
  const bool browse = t.instrument && midiSide.openSound;
  bool soundHot = false;
  if (browse) {
    ImGui::SetCursorScreenPos(ImVec2(tx - 2.0f, g.row3 - 8.0f));
    if (ImGui::InvisibleButton("##sound", ImVec2(std::max(1.0f, g.rowRight - tx + 2.0f), 16.0f))) midiSide.openSound(t.id);
    soundHot = ImGui::IsItemHovered();
    if (soundHot)
      dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), theme::kControlButtonHover, theme::kRadiusFrame);
  }
  dl->AddText(ImVec2(tx, g.row3 - ImGui::GetTextLineHeight() * 0.5f), t.mute ? theme::kTextMuted : theme::kText,
              ui::fitText(t.sound, g.rowRight - tx).c_str());
  if (soundHot)
    ImGui::SetTooltip("Its sound: %s\nClick to choose another (its sound browser, or %s's window)", t.sound.c_str(),
                      t.source.c_str());
  else if (!browse && !iconHot && ImGui::IsWindowHovered() &&
           ImGui::IsMouseHoveringRect(ImVec2(tx, g.row3 - 8.0f), ImVec2(g.rowRight, g.row3 + 8.0f)))
    ImGui::SetTooltip("Its sound: %s\n(choose it in MIDI: the track's Sound)", t.sound.c_str());
}

// Where it plays (MIDI) or records from (audio), after one icon: the track's symbol when
// chosen, else a 5-pin DIN socket (a MIDI port) or a rack (a software instrument).
void RecorderView::headerSource(const Track& t, const HeaderPlaces& g) {
  auto* dl = ImGui::GetWindowDrawList();
  const ui::Icon icon = t.kind == Track::Kind::Audio ? ui::Icon::Interface
                        : ui::kindIcon(t.symbol)      ? *ui::kindIcon(t.symbol)
                        : t.instrument                ? ui::Icon::Rack
                                                      : ui::Icon::Midi;
  const float is = 16.0f, cy = g.row2;
  const ImVec2 ic(g.a.x + kPad + 2.0f + is * 0.5f, cy);
  const bool iconHot = t.kind == Track::Kind::Midi && midiSide.setKind && headerSymbol(t, ic, is);
  const ImU32 ink = t.noOutput ? theme::kStateWarning : iconHot ? theme::kText : theme::kTextCaption;
  ui::drawIcon(dl, icon, ic, is, ink);
  const float tx = ic.x + is * 0.5f + 5.0f;
  dl->AddText(ImVec2(tx, cy - ImGui::GetTextLineHeight() * 0.5f), ink, ui::fitText(t.source, g.rowRight - tx).c_str());
  if (t.kind == Track::Kind::Midi && (!t.sound.empty() || t.instrument)) headerSound(t, g, tx, iconHot);
  // (Only when nothing covers the header: a popup over it, like the symbol grid, has its own tooltips.)
  if (!iconHot && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(tx, cy - 8.0f), ImVec2(g.rowRight, cy + 8.0f))) {
    if (t.kind == Track::Kind::Audio) ImGui::SetTooltip("Records from %s", t.source.c_str());
    else if (t.noOutput) ImGui::SetTooltip("No output yet: choose where it plays in MIDI (the track's Output)");
    else ImGui::SetTooltip("Plays on %s%s", t.source.c_str(), ui::kindIcon(t.symbol) ? "" : "\n(click the icon to choose the track's symbol)");
  }
}

// An audio track along the header's foot: its input level, to set record levels by (its
// playback volume is in the mixer, under the lanes).
void RecorderView::headerLevel(const Track& t, const HeaderPlaces& g) {
  auto* dl = ImGui::GetWindowDrawList();
  const float level = meters_.contains(t.id) ? meters_[t.id] : 0.0f;
  const ImVec2 m0(g.a.x + kPad + 2.0f, g.b.y - 5.0f), m1(g.b.x - 6.0f, g.b.y - 2.0f);
  dl->AddRectFilled(m0, m1, theme::kSurfaceWell, 1.0f);
  const float db = platform::gainToDb(level, ui::kMeterFloorDb);
  const float f = std::clamp((db - ui::kMeterFloorDb) / -ui::kMeterFloorDb, 0.0f, 1.0f);
  if (f > 0.0f)
    dl->AddRectFilled(m0, ImVec2(m0.x + (m1.x - m0.x) * f, m1.y),
                      db > -1.0f ? theme::kMeterRed : db > -12.0f ? theme::kMeterYellow : theme::kMeterGreen, 1.0f);
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(m0.x, m0.y - 3.0f), ImVec2(m1.x, m1.y + 3.0f)))
    ImGui::SetTooltip("Input level: what records (set it on the mixer or the source)");
}

// Why it can't record: a warning mark at the name row's end, the reason on hover.
void RecorderView::headerWarning(const HeaderPlaces& g) const {
  auto* dl = ImGui::GetWindowDrawList();
  const float r = 7.0f;
  const ImVec2 c(g.b.x - 14.0f, g.row2);
  dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x - r, c.y + r * 0.8f), ImVec2(c.x + r, c.y + r * 0.8f), theme::kStateWarning);
  dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.25f), theme::kSurfaceWell, 1.6f);
  dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.55f), 1.0f, theme::kSurfaceWell);
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r))) ImGui::SetTooltip("%s", g.why.c_str());
}

// Takes: a button that opens the take lanes (lit while open).
bool RecorderView::takesButton(const Track& t, const HeaderPlaces& g) const {
  auto* dl = ImGui::GetWindowDrawList();
  const bool open = expanded_.contains(t.id);
  const std::string count = std::to_string(t.lanes);
  const float w = g.takesW;
  const ImVec2 p0(g.takesLeft, g.y), p1(p0.x + w, g.y + kButton);
  ImGui::SetCursorScreenPos(p0);
  const bool clicked = ImGui::InvisibleButton("##takes", ImVec2(w, kButton));
  const bool hover = ImGui::IsItemHovered();
  if (hover)
    ImGui::SetTooltip(forKeyboard(open ? "Take lanes: %d (lane 1 is take 1 of every clip).\nDrag in one to make a segment (Cmd: one more). Click to close them"
                           : "Take lanes: %d, stacked (the newest take plays).\nClick to open them: lane 1 is take 1 of every clip;\nthere you choose segments to copy or combine").c_str(),
                      t.lanes);
  dl->AddRectFilled(p0, p1, open ? theme::kControlOn : hover ? theme::kControlButtonHover : theme::kControlButton, theme::kRadiusFrame);
  const ImU32 ink = open ? theme::kTextOnLit : theme::kText;
  // The icon: three takes, offset like a stack of tape strips.
  for (int i = 0; i < 3; ++i) {
    const float x = p0.x + 5.0f + static_cast<float>(i) * 2.0f, yy = g.y + 4.0f + static_cast<float>(i) * 3.5f;
    dl->AddRectFilled(ImVec2(x, yy), ImVec2(x + 10.0f, yy + 2.5f), ink, 1.0f);
  }
  dl->AddText(ImVec2(p0.x + 19.0f, g.y + (kButton - ImGui::GetTextLineHeight()) * 0.5f), ink, count.c_str());
  return clicked;
}

// MIDI: the control lane's button (a dot when the track holds control data), and the lane's
// picker under the notes.
bool RecorderView::controlLaneButton(Track& t, const HeaderPlaces& g) {
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 p0(g.laneLeft, g.y), p1(p0.x + kButton, g.y + kButton);
  ImGui::SetCursorScreenPos(p0);
  const bool clicked = ImGui::InvisibleButton("##ctllane", ImVec2(kButton, kButton));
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
  ui::drawIcon(dl, ui::Icon::Lane, ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f), kButton * 0.9f,
               t.controlLane ? theme::kBrandElectric : theme::kTextMuted, t.controlLane ? theme::kBrandSpark : theme::kTextMuted);
  if (!t.kinds.empty()) dl->AddCircleFilled(ImVec2(p1.x - 2.0f, p0.y + 2.0f), 3.5f, theme::kBrandSpark, 12);
  if (t.controlLane) drawControlPicker(t, ImVec2(g.a.x, g.b.y - kControlLane), g.b);
  return clicked;
}

bool RecorderView::recordButton(const Track& t, const HeaderPlaces& g) const {
  auto* dl = ImGui::GetWindowDrawList();
  ImGui::SetCursorScreenPos(ImVec2(g.recLeft, g.y));
  const bool clicked = ImGui::InvisibleButton("##rec", ImVec2(kButton, kButton));
  const bool recHover = ImGui::IsItemHovered();
  if (recHover)
    ImGui::SetTooltip(t.record ? "Records when you press Record (click: no longer)" : "Click to record on this track when you press Record");
  {
    const ImVec2 c(g.recLeft + kButton * 0.5f, g.y + kButton * 0.5f);
    dl->AddCircleFilled(c, kButton * 0.5f, recHover ? theme::kControlButtonHover : theme::kControlButton, 20);
    if (t.record) dl->AddCircleFilled(c, kButton * 0.3f, recording_ ? theme::kStateRecord : withAlpha(theme::kStateRecord, 0.8f), 16);
    else dl->AddCircle(c, kButton * 0.3f, theme::kTextMuted, 16, 1.5f);
  }
  return clicked;
}

bool RecorderView::muteButton(const Track& t, const HeaderPlaces& g) const {
  auto* dl = ImGui::GetWindowDrawList();
  ImGui::SetCursorScreenPos(ImVec2(g.b.x - kButton - 6.0f, g.y));
  const bool clicked = ImGui::InvisibleButton("##mute", ImVec2(kButton, kButton));
  const bool muteHover = ImGui::IsItemHovered();
  if (muteHover) ImGui::SetTooltip(t.mute ? "Muted when playing back (click: unmute)" : "Mute when playing back");
  {
    const ImVec2 p0(g.b.x - kButton - 6.0f, g.y), p1(g.b.x - 6.0f, g.y + kButton);
    dl->AddRectFilled(p0, p1, t.mute ? theme::kStateMute : muteHover ? theme::kControlButtonHover : theme::kControlButton,
                      theme::kRadiusFrame);
    const ImVec2 ts = ImGui::CalcTextSize("M");
    dl->AddText(ImVec2((p0.x + p1.x - ts.x) * 0.5f, (p0.y + p1.y - ts.y) * 0.5f), t.mute ? theme::kTextOnLit : theme::kText, "M");
  }
  return clicked;
}

void RecorderView::headerMenu(const Track& t) {
  ImGui::TextDisabled("%s", t.name.c_str());
  if (t.kind == Track::Kind::Midi) {
    if (ImGui::MenuItem("Hide in the recorder")) editTrack(t.id, [](midi::TapeTrack& x) { x.hidden = true; });
    ImGui::TextDisabled("It still records when marked, and ARMED still listens to it.\n"
                        "It comes back by itself when it gets a recording.");
  }
  if (t.kind == Track::Kind::Audio && ImGui::MenuItem("Remove from the recorder", nullptr, false, !(recording_ && t.record))) {
    if (recordedSeconds(t) > 0) removeAsk_ = t.id;  // it holds a recording: ask first
    else removeTrack(t.id);
  }
}

void RecorderView::drawTrackHeader(Track& t, ImVec2 a, ImVec2 b) {
  auto* dl = ImGui::GetWindowDrawList();
  const bool sel = t.id == selected_;
  const std::string id = t.id;
  dl->AddRectFilled(a, b, sel ? theme::kControlRow : theme::kSurfaceFloating);
  const ImU32 col = t.color ? fromRgb(t.color) : t.kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
  dl->AddRectFilled(a, ImVec2(a.x + 4.0f, b.y), col);
  const auto g = layOutHeader(t, a, b);
  dl->AddText(ImVec2(a.x + kPad + 2.0f, g.y + (kButton - ImGui::GetTextLineHeight()) * 0.5f), t.mute ? theme::kTextMuted : theme::kText,
              ui::fitText(t.name, g.laneLeft - 6.0f - (a.x + kPad + 2.0f)).c_str());
  headerSource(t, g);
  if (t.kind == Track::Kind::Audio) headerLevel(t, g);
  if (!g.why.empty()) headerWarning(g);
  // The buttons are submitted before the header's own click area, which would otherwise take
  // their clicks. What they do comes last: it changes the tracks.
  const bool takesClicked = hasTakeLanes(t) && takesButton(t, g);
  const bool laneClicked = t.kind == Track::Kind::Midi && controlLaneButton(t, g);
  const bool recClicked = recordButton(t, g);
  const bool muteClicked = muteButton(t, g);
  // The rest of the header: select the track; right-click for its menu.
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##hdr", ImVec2(b.x - a.x, b.y - a.y));
  if (ImGui::IsItemClicked()) selected_ = id;
  if (ImGui::BeginPopupContextItem("##hdrmenu")) {
    headerMenu(t);
    ImGui::EndPopup();
  }
  if (sel) dl->AddRect(a, b, theme::kSelectPrimary, 0.0f, 0, 1.5f);
  if (takesClicked) {
    if (expanded_.erase(id)) std::erase_if(segments_, [&](const Segment& s) { return s.track == id; });  // closed: its segments go
    else expanded_.insert(id);
    saveSettings();  // which tracks show their take lanes, kept for next time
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

namespace {
// A controller's, bend's or pressure's value, as its tooltip and the status say it.
std::string controlValue(const midi::ControlKind& k, const midi::Message& m) {
  using CT = midi::ControlKind::Type;
  return k.type == CT::PitchBend ? std::format("{:+}", m.pitchBend()) : std::to_string(k.type == CT::Pressure ? m.data1() : m.value());
}
}  // namespace

// Program changes: flags, a line down and the sound's name.
void RecorderView::drawProgramFlags(ImDrawList* dl, const Track& t, const ControlArea& l) const {
  int msb = -1, lsb = -1;
  float lastEnd = -1e9f;
  for (const auto& e : t.controls) {
    const auto& m = e.msg;
    if (m.type() == midi::Type::ControlChange && m.controller() == 0) msb = m.value();
    else if (m.type() == midi::Type::ControlChange && m.controller() == 32) lsb = m.value();
    if (m.type() != midi::Type::ProgramChange) continue;
    const float x = timeToX(e.time, l.x0);
    if (x > l.b.x) break;
    const std::string name = midiSide.programName ? midiSide.programName(t.id, msb, lsb, m.program())
                                                  : std::format("Prog {}", m.program() + 1);
    const ImVec2 ts = ImGui::CalcTextSize(name.c_str());
    dl->AddLine(ImVec2(x, l.top), ImVec2(x, l.bottom), withAlpha(l.col, l.alpha), 2.0f);
    if (x + ts.x + 10.0f < l.a.x) continue;
    const float fy = x < lastEnd ? l.top + ts.y + 6.0f : l.top;  // a second row when they'd overlap
    dl->AddRectFilled(ImVec2(x, fy), ImVec2(x + ts.x + 10.0f, fy + ts.y + 4.0f), withAlpha(l.col, 0.85f * l.alpha), 3.0f,
                      ImDrawFlags_RoundCornersRight);
    dl->AddText(ImVec2(x + 5.0f, fy + 2.0f), theme::kTextOnLit, name.c_str());
    lastEnd = std::max(lastEnd, x + ts.x + 14.0f);
  }
}

// A line that steps from value to value (on/off blocks for a pedal); bend around the middle.
void RecorderView::drawControlCurve(ImDrawList* dl, const Track& t, const ControlArea& l) const {
  using CT = midi::ControlKind::Type;
  auto norm = [&](const midi::Message& m) {
    if (l.bend) return (static_cast<float>(m.pitchBend()) + 8192.0f) / 16383.0f;
    if (l.k.type == CT::Pressure) return static_cast<float>(m.data1()) / 127.0f;
    return static_cast<float>(m.value()) / 127.0f;
  };
  auto yOf = [&](float v) { return l.bottom - (l.bottom - l.top) * std::clamp(v, 0.0f, 1.0f); };
  const float mid = yOf(0.5f);
  // A point being dragged shows its new value.
  auto shown = [&](const midi::TapeEvent& e) -> const midi::Message& {
    if (controlPoint_ && controlPoint_->track == t.id && std::abs(controlPoint_->time - e.time) < 1e-6 && controlPoint_->before == e.msg)
      return controlPoint_->after;
    return e.msg;
  };
  if (l.bend) dl->AddLine(ImVec2(l.a.x, mid), ImVec2(l.b.x, mid), theme::kBorderDivider);
  std::optional<std::pair<float, float>> last;  // x, value
  auto segment = [&](float xa, float xb, float v) {
    if (xb < l.a.x || xa > l.b.x) return;
    if (l.k.isSwitch()) {
      if (v >= 0.5f) dl->AddRectFilled(ImVec2(xa, l.top + 6.0f), ImVec2(xb, l.bottom), withAlpha(l.col, 0.75f * l.alpha), 2.0f);
      return;
    }
    const float y = yOf(v), base = l.bend ? mid : l.bottom;
    dl->AddRectFilled(ImVec2(xa, std::min(y, base)), ImVec2(xb, std::max(y, base)), withAlpha(l.col, 0.22f * l.alpha));
    dl->AddLine(ImVec2(xa, y), ImVec2(xb, y), withAlpha(l.col, l.alpha), 1.5f);
  };
  for (const auto& e : t.controls) {
    if (!l.k.matches(e.msg)) continue;
    const float x = timeToX(e.time, l.x0), v = norm(shown(e));
    if (last) {
      segment(last->first, x, last->second);
      if (!l.k.isSwitch() && x >= l.a.x && x <= l.b.x) dl->AddLine(ImVec2(x, yOf(last->second)), ImVec2(x, yOf(v)), withAlpha(l.col, l.alpha), 1.5f);
    }
    last = {x, v};
    if (x > l.b.x) break;
  }
  if (last) segment(last->first, l.b.x, last->second);
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(l.a, l.b) && !controlDragging_ && !controlPoint_) controlTip(t, l);
}

// The value under the mouse.
void RecorderView::controlTip(const Track& t, const ControlArea& l) const {
  const double tm = xToTime(ImGui::GetIO().MousePos.x, l.x0);
  std::optional<midi::Message> at;
  for (const auto& e : t.controls) {
    if (e.time > tm) break;
    if (l.k.matches(e.msg)) at = e.msg;
  }
  if (at) {
    const std::string v = l.k.isSwitch() ? (at->value() >= 64 ? "down" : "up") : controlValue(l.k, *at);
    ImGui::SetTooltip("%s: %s", midi::controlName(l.k).c_str(), v.c_str());
  }
}

// The point (a controller's value, bend, pressure) near `mx`.
const midi::TapeEvent* RecorderView::controlPointAt(const Track& t, const ControlArea& l, float mx) const {
  const midi::TapeEvent* best = nullptr;
  float bestD = 5.0f;
  for (const auto& e : t.controls)
    if (l.k.matches(e.msg))
      if (const float d = std::abs(timeToX(e.time, l.x0) - mx); d <= bestD) best = &e, bestD = d;
  return best;
}

void RecorderView::dragControlPoint(const ControlArea& l, float mouseY) {
  auto m = controlPoint_->before;
  const float v = std::clamp((l.bottom - mouseY) / std::max(1.0f, l.bottom - l.top), 0.0f, 1.0f);  // 0..1 from the lane's height
  if (l.bend) m = midi::Message::pitchBend(m.channel(), std::clamp(static_cast<int>(std::lround(v * 16383.0f)) - 8192, -8192, 8191));
  else if (l.k.type == midi::ControlKind::Type::Pressure) m.bytes[1] = static_cast<std::uint8_t>(std::lround(v * 127.0f));
  else m.bytes[2] = static_cast<std::uint8_t>(std::lround(v * 127.0f));
  controlPoint_->after = m;
}

// Let go: the point's new value is written; a click (no drag) moves the playhead.
void RecorderView::releaseControl(const Track& t, const ControlArea& l, double tm) {
  if (controlPoint_ && controlPoint_->track == t.id) {
    const auto p = *controlPoint_;
    controlPoint_.reset();
    editTape([&](midi::Tape& tape) { return tape.changeEvents(p.track, {{.time = p.time, .before = p.before, .after = p.after}}); });
    status_ = std::format("{}: {}", midi::controlName(l.k), controlValue(l.k, p.after));
  } else if (!controlDragging_) {
    controlSel_.reset();
    locate(tm);
  }
  controlDragging_ = false;
}

// The point under the mouse, or being set.
void RecorderView::showControlPoint(ImDrawList* dl, const Track& t, const ControlArea& l, const midi::TapeEvent* hot) const {
  const auto* lit = controlPoint_ && controlPoint_->track == t.id ? nullptr : hot;
  if (controlPoint_ && controlPoint_->track == t.id) {  // the point being set: its value
    ImGui::SetTooltip("%s: %s", midi::controlName(l.k).c_str(), controlValue(l.k, controlPoint_->after).c_str());
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  } else if (lit) {
    const float px = timeToX(lit->time, l.x0);
    dl->AddLine(ImVec2(px, l.top), ImVec2(px, l.bottom), withAlpha(theme::kText, 0.5f), 1.0f);
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    ImGui::SetTooltip("%s: %s\nDrag up or down to change it", midi::controlName(l.k).c_str(), controlValue(l.k, lit->msg).c_str());
  } else if (ImGui::IsItemHovered()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
  }
}

// On a point: drag it up or down. Elsewhere: drag to select a range; a click (no drag) moves
// the playhead; Delete removes the range.
void RecorderView::editControlLane(ImDrawList* dl, const Track& t, const ControlArea& l, const char* id) {
  ImGui::SetCursorScreenPos(l.a);
  ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, l.b.x - l.a.x), std::max(1.0f, l.b.y - l.a.y)));
  const auto& io = ImGui::GetIO();
  const double tm = std::max(0.0, xToTime(io.MousePos.x, l.x0));
  const bool points = std::ranges::contains(t.kinds, l.k) && l.k.type != midi::ControlKind::Type::Program && !l.k.isSwitch();
  const midi::TapeEvent* hot = points && ImGui::IsItemHovered() && !controlDragging_ ? controlPointAt(t, l, io.MousePos.x) : nullptr;
  if (ImGui::IsItemActivated()) {
    selected_ = t.id;
    controlAnchor_ = tm;
    controlDragging_ = false;
    if (hot) controlPoint_ = ControlPoint{t.id, hot->time, hot->msg, hot->msg};
  }
  if (ImGui::IsItemActive() && controlPoint_ && controlPoint_->track == t.id) {
    dragControlPoint(l, io.MousePos.y);
  } else if (ImGui::IsItemActive() && std::abs(io.MousePos.x - io.MouseClickedPos[0].x) > 3.0f) {
    controlDragging_ = true;
    controlSel_ = ControlRange{t.id, std::min(controlAnchor_, tm), std::max(controlAnchor_, tm), l.k};
  }
  if (ImGui::IsItemDeactivated()) releaseControl(t, l, tm);
  showControlPoint(dl, t, l, hot);
  if (ImGui::IsItemHovered()) wheelOverTime(l.x0);
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && controlSel_ && controlSel_->track == t.id) ImGui::OpenPopup("##ctlmenu");
  if (ImGui::BeginPopup("##ctlmenu")) {
    if (controlSel_ && ImGui::MenuItem(std::format("Delete {} here", midi::controlName(controlSel_->kind)).c_str(), "Del"))
      deleteControlRange();
    ImGui::EndPopup();
  }
}

void RecorderView::drawControlLane(ImDrawList* dl, Track& t, ImVec2 a, ImVec2 b, float x0, const midi::ControlKind& k, const char* id) {
  dl->AddRectFilled(a, b, theme::kSurfaceWell);
  dl->AddLine(a, ImVec2(b.x, a.y), theme::kBorderDivider);
  const ControlArea l{a, b, x0, a.y + 6.0f, b.y - 5.0f, t.color ? fromRgb(t.color) : theme::kTrackDefault, t.mute ? 0.35f : 1.0f,
                      k, k.type == midi::ControlKind::Type::PitchBend};
  const bool holds = std::ranges::contains(t.kinds, k);
  dl->PushClipRect(a, b, true);
  // The selected range, under the data.
  if (controlSel_ && controlSel_->track == t.id && controlSel_->kind == k) {
    const float sa = std::max(a.x, timeToX(controlSel_->from, x0)), sb = std::min(b.x, timeToX(controlSel_->to, x0));
    if (sb > sa) {
      dl->AddRectFilled(ImVec2(sa, a.y + 1.0f), ImVec2(sb, b.y), withAlpha(theme::kSelectPrimary, 0.18f));
      dl->AddRect(ImVec2(sa, a.y + 1.0f), ImVec2(sb, b.y), withAlpha(theme::kSelectPrimary, 0.6f));
    }
  }
  if (t.kinds.empty()) {
    dl->AddText(ImVec2(a.x + 12.0f, (a.y + b.y - ImGui::GetFontSize()) * 0.5f), theme::kTextCaption,
                "No controllers, pedal, bend or program changes on this track yet");
  } else if (!holds) {
    dl->AddText(ImVec2(a.x + 12.0f, (a.y + b.y - ImGui::GetFontSize()) * 0.5f), theme::kTextCaption,
                std::format("No {} on this track", midi::controlName(k)).c_str());
  } else if (k.type == midi::ControlKind::Type::Program) {
    drawProgramFlags(dl, t, l);
  } else {
    drawControlCurve(dl, t, l);
  }
  dl->PopClipRect();
  editControlLane(dl, t, l, id);
}

void RecorderView::deleteControlRange() {
  if (!controlSel_) return;
  const auto it = std::ranges::find(tracks_, controlSel_->track, &Track::id);
  if (it == tracks_.end() || it->kinds.empty()) return;
  const auto sel = *controlSel_;
  const auto kind = sel.kind;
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

void RecorderView::bodyKeys() {
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) undo();  // ImGuiMod_Ctrl = Cmd on the Mac
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_E) && !recording_) showExport_ = true;
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) redo();
  if (ImGui::IsKeyChordPressed(ImGuiKey_C)) cutAtPlayhead();
  if (!markKeys_ && (ImGui::IsKeyChordPressed(ImGuiKey_Backspace) || ImGui::IsKeyChordPressed(ImGuiKey_Delete))) deleteSelected();
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C)) copySelection(false);
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_X)) copySelection(true);
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V)) pasteAtPlayhead();
  if (ImGui::IsKeyChordPressed(ImGuiKey_Escape) && !segments_.empty() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
    segments_.clear();
    segAnchor_ = -1;
  }
}

// Two docks, each in a frame: the tape's lanes on top, under them the selected track's
// sound or the mixer (its title and tabs on its frame). The content sits inset in each.
RecorderView::Body RecorderView::layOutBody(float height) {
  const ImVec2 outer = ImGui::GetCursorScreenPos();
  const float outerW = ImGui::GetContentRegionAvail().x;
  editorHeight_ = std::clamp(editorHeight_, 140.0f, std::max(140.0f, height - rulerHeight() - kLaneHeight * 2 - kSplitter));
  const float topFrameH = height - editorHeight_ - kSplitter;
  Body g;
  g.topA = outer, g.topB = ImVec2(outer.x + outerW, outer.y + topFrameH);
  g.lowA = ImVec2(outer.x, outer.y + topFrameH + kSplitter), g.lowB = ImVec2(outer.x + outerW, outer.y + height);
  g.lowLine = g.lowA.y + kDockTitle * 0.5f;
  g.origin = ImVec2(outer.x + kDockPad, outer.y + kDockPad);
  g.width = outerW - 2.0f * kDockPad;
  g.x0 = g.origin.x + kHeaderWidth;
  g.x1 = g.origin.x + g.width;
  g.topH = topFrameH - 2.0f * kDockPad;
  lanesWidth_ = g.x1 - g.x0;
  return g;
}

void RecorderView::followPlayhead(float x0, float x1) {
  // Keep the playhead in view while the tape runs, and when it is moved (wind, jog) off screen.
  if (playing_ && timeToX(playhead_, x0) > x1 - 40.0f) scroll_ = playhead_ - (x1 - x0) * 0.1 / zoom_;
  if (!playing_ && playhead_ != shownPlayhead_ && (timeToX(playhead_, x0) < x0 || timeToX(playhead_, x0) > x1 - 40.0f))
    scroll_ = std::max(0.0, playhead_ - (x1 - x0) * 0.2 / zoom_);
  shownPlayhead_ = playhead_;
  // The tape never leaves the view: its end stays at least halfway in.
  const double visible = (x1 - x0) / zoom_;
  scroll_ = std::clamp(scroll_, 0.0, std::max(0.0, tapeExtent() - visible * 0.5));
}

void RecorderView::drawPlayhead(ImDrawList* d, const Body& g, float yA, float yB) const {
  const float x = timeToX(playhead_, g.x0);
  if (x < g.x0 || x > g.x1) return;
  d->AddLine(ImVec2(x, yA), ImVec2(x, yB), recording_ ? theme::kStateRecord : theme::kText, 1.5f);
}

// What ARMED keeps, behind the playhead.
void RecorderView::drawArmedBand(ImDrawList* d, const Body& g, float yA, float yB) const {
  if (!armed_) return;
  const float a = std::max(g.x0, timeToX(playhead_ - armedSeconds_, g.x0)), b = std::min(g.x1, timeToX(playhead_, g.x0));
  if (b > a) d->AddRectFilled(ImVec2(a, yA), ImVec2(b, yB), withAlpha(theme::kStateArmed, 0.22f));
}

void RecorderView::rulerMenu(float x0) {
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
}

// The ruler, over the lanes.
void RecorderView::drawRulerRow(ImDrawList* dl, const Body& g) {
  dl->AddRectFilled(g.origin, ImVec2(g.x0, g.origin.y + rulerHeight()), theme::kSurfacePanel);
  if (hiddenCount_ > 0) {
    ImGui::SetCursorScreenPos(ImVec2(g.origin.x + 8.0f, g.origin.y + 1.0f));
    if (ImGui::SmallButton(std::format("{} hidden", hiddenCount_).c_str()))
      editTape([](midi::Tape& tape) {
        for (const auto& t : tape.tracks()) tape.track(t.id)->hidden = false;
        tape.touch();
        return true;
      });
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("MIDI tracks hidden in the recorder: click to show them again");
  } else {
    dl->AddText(ImVec2(g.origin.x + 10.0f, g.origin.y + 4.0f), theme::kTextCaption, std::format("{} tracks", tracks_.size()).c_str());
  }
  drawAddAudio(g.origin, ImVec2(g.x0, g.origin.y + rulerHeight()));
  drawRuler(dl, ImVec2(g.x0, g.origin.y), ImVec2(g.x1, g.origin.y + rulerHeight()));
  // The L/R flags on the time row; the tempo markers on the bar row below it, next to the tracks.
  const float timeBottom = g.origin.y + rulerHeight() - (tempo_.bars ? kRulerBars : 0.0f);
  drawMarkers(dl, ImVec2(g.x0, g.origin.y), ImVec2(g.x1, timeBottom));
  if (tempo_.bars) drawTempoMarks(dl, ImVec2(g.x0, timeBottom), ImVec2(g.x1, g.origin.y + rulerHeight()));
  else markKeys_ = false;
  handleTimeArea("##ruler", ImVec2(g.x0, g.origin.y), ImVec2(g.x1, g.origin.y + rulerHeight()), g.x0, nullptr);
  rulerMenu(g.x0);
  drawArmedBand(dl, g, g.origin.y, g.origin.y + rulerHeight());
  drawPlayhead(dl, g, g.origin.y, g.origin.y + rulerHeight());
  if (countdown_ > 0)  // the pre-roll's punch-in: a red mark on the ruler and down the lanes
    if (const float x = timeToX(playhead_ + countdown_, g.x0); x >= g.x0 && x <= g.x1) {
      dl->AddRectFilled(ImVec2(x - 1.5f, g.origin.y + 2.0f), ImVec2(x + 1.5f, g.origin.y + g.topH), withAlpha(theme::kStateRecord, 0.7f));
      dl->AddText(ImVec2(x + 5.0f, g.origin.y + 3.0f), theme::kStateRecord, "punch in");
    }
  if (const float x = timeToX(playhead_, g.x0); x >= g.x0 && x <= g.x1)
    dl->AddTriangleFilled(ImVec2(x - 6, g.origin.y + rulerHeight() - 8), ImVec2(x + 6, g.origin.y + rulerHeight() - 8),
                          ImVec2(x, g.origin.y + rulerHeight()), recording_ ? theme::kStateRecord : theme::kText);
}

// A track: its lane and what's on it, then its header.
void RecorderView::drawLaneRow(ImDrawList* ldl, const Body& g, std::size_t i, float y) {
  auto& t = tracks_[i];
  ImGui::PushID(t.id.c_str());
  const float h = laneHeight(t), ch = controlHeight(t);
  laneSpans_.push_back({t.id, t.kind == Track::Kind::Audio, y, y + h, takeLanesShown(t) ? t.lanes : 0});
  const ImVec2 la(g.x0, y), lb(g.x1, y + kLaneHeight - 1.0f), all(g.x1, y + h - 1.0f - ch);
  ldl->AddRectFilled(la, all, i % 2 ? theme::kSurfaceWell : theme::kSurfaceSlot);
  drawTakes(ldl, t, la, all);
  drawLaneContent(ldl, t, la, lb, false);
  handleLane(t, la, all, g.x0);
  if (ch > 0) drawControlLane(ldl, t, ImVec2(g.x0, y + h - ch), ImVec2(g.x1, y + h - 2.0f), g.x0, t.controlShow, "##ctl");
  if (drag_ && drag_->over == t.id)  // a take dragged here goes onto this track
    ldl->AddRect(ImVec2(g.x0 + 1.0f, y + 1.0f), ImVec2(g.x1 - 1.0f, y + h - 3.0f), theme::kSelectPrimary, 3.0f, 0, 2.0f);
  drawTrackHeader(t, ImVec2(g.origin.x, y), ImVec2(g.x0 - 1.0f, y + h - 1.0f));
  // A line under each track, header and lane, so the tracks don't run together.
  ldl->AddRectFilled(ImVec2(g.origin.x, y + h - 2.0f), ImVec2(g.x1, y + h), theme::kBorderDivider);
  ImGui::PopID();
}

// Over the lanes: where a dragged edge snaps, the bars, the loop's range, the playhead.
void RecorderView::drawOverLanes(ImDrawList* ldl, const Body& g, float yA, float yB) const {
  drawArmedBand(ldl, g, yA, yB);
  if (snapLine_ && drag_)  // a dragged edge snapped here
    if (const float sx = timeToX(*snapLine_, g.x0); sx >= g.x0 && sx <= g.x1)
      ldl->AddLine(ImVec2(sx, yA), ImVec2(sx, yB), theme::kSelectPrimary, 1.0f);
  if (tempo_.bars)  // the bars down the lanes, faintly (beats fainter still)
    forEachBar(
        scroll_, scroll_ + (g.x1 - g.x0) / zoom_,
        [&](double t, int, bool) {
          if (const float x = timeToX(t, g.x0); x >= g.x0 && x <= g.x1) ldl->AddLine(ImVec2(x, yA), ImVec2(x, yB), withAlpha(theme::kBrandElectric, 0.16f));
        },
        [&](double t) {
          if (const float x = timeToX(t, g.x0); x >= g.x0 && x <= g.x1) ldl->AddLine(ImVec2(x, yA), ImVec2(x, yB), withAlpha(theme::kBorderDivider, 0.35f));
        });
  if (markers_.range()) {  // the loop's range down the lanes: its edges, and a tint when looping
    const float la = timeToX(markers_.left, g.x0), lb = timeToX(markers_.right, g.x0);
    const ImU32 edge = withAlpha(markers_.loop ? theme::kSurfaceMark : theme::kTextCaption, markers_.loop ? 0.55f : 0.3f);
    if (markers_.loop) ldl->AddRectFilled(ImVec2(std::max(g.x0, la), yA), ImVec2(std::min(g.x1, lb), yB), withAlpha(theme::kSurfaceMark, 0.05f));
    for (const float x : {la, lb})
      if (x >= g.x0 && x <= g.x1) ldl->AddLine(ImVec2(x, yA), ImVec2(x, yB), edge, 1.0f);
  }
  drawPlayhead(ldl, g, yA, yB);
}

void RecorderView::drawLanes(const Body& g) {
  ImGui::SetCursorScreenPos(ImVec2(g.origin.x, g.origin.y + rulerHeight()));
  const auto& io = ImGui::GetIO();
  ImGui::BeginChild("##lanes", ImVec2(g.width, g.topH - rulerHeight() - kTimeBar), ImGuiChildFlags_None,
                    (io.KeySuper || io.KeyCtrl) ? 0 : ImGuiWindowFlags_NoScrollWithMouse);
  {
    auto* ldl = ImGui::GetWindowDrawList();
    const ImVec2 lo = ImGui::GetCursorScreenPos();
    float y = lo.y;
    laneSpans_.clear();
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
      const float h = laneHeight(tracks_[i]);
      drawLaneRow(ldl, g, i, y);
      y += h;
    }
    const float bottom = y;
    // Over the track headers the wheel scrolls the tracks (over the lanes it zooms).
    if (ImGui::IsWindowHovered() && io.MousePos.x < g.x0 && io.MouseWheel != 0.0f && !(io.KeySuper || io.KeyCtrl))
      ImGui::SetScrollY(std::max(0.0f, ImGui::GetScrollY() - io.MouseWheel * kLaneHeight * 0.5f));
    ImGui::SetCursorScreenPos(ImVec2(lo.x, bottom));
    ImGui::Dummy(ImVec2(1, 1));
    const float yA = ImGui::GetWindowPos().y, yB = std::min(bottom, yA + ImGui::GetWindowHeight());
    drawOverLanes(ldl, g, yA, yB);
    if (tracks_.empty())
      ldl->AddText(ImVec2(g.x0 + 12.0f, lo.y + 12.0f), theme::kTextCaption, "No tracks yet: MIDI tracks come from the MIDI view");
  }
  ImGui::EndChild();
}

// The splitter, between the docks: drag to give the lower one more or less room.
void RecorderView::drawSplitter(ImDrawList* dl, const Body& g) {
  const float sy = g.topB.y;
  ImGui::SetCursorScreenPos(ImVec2(g.origin.x, sy));
  ImGui::InvisibleButton("##split", ImVec2(g.width, kSplitter));
  if (ImGui::IsItemActive()) editorHeight_ -= ImGui::GetIO().MouseDelta.y;
  if (ImGui::IsItemDeactivated()) saveSettings();  // its size is kept for next time
  const bool splitHot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  if (splitHot) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
  dl->AddLine(ImVec2(g.origin.x + g.width * 0.5f - 16.0f, sy + kSplitter * 0.5f), ImVec2(g.origin.x + g.width * 0.5f + 16.0f, sy + kSplitter * 0.5f),
              splitHot ? theme::kText : theme::kBorderFloating, 2.0f);
}

// The lower dock: the header column at the left (room for effects later), the content from
// where the lanes start.
void RecorderView::drawLowerDock(ImDrawList* dl, const Body& g) {
  const float ey = g.lowA.y + kDockTitle, eb = g.lowB.y - kDockPad;
  dl->AddRectFilled(ImVec2(g.x0, ey), ImVec2(g.x1, eb), theme::kSurfaceWell);
  if (lower_ == Lower::Mixer) {
    drawMixer(ImVec2(g.x0, ey), ImVec2(g.x1, eb));  // the strips start where the lanes do
  } else if (auto* t = selectedTrack()) {
    if (t->kind == Track::Kind::Midi) drawPianoKeys(dl, *t, ImVec2(g.origin.x, ey), ImVec2(g.x0, eb));
    const ImVec2 ea(g.x0, ey), eb2(g.x1, eb);
    drawLaneContent(dl, *t, ea, eb2, true);
    if (t->kind == Track::Kind::Midi) {  // the strip edits (velocity or a control); the rest moves the playhead
      const float stripY = eb - stripHeight();
      drawStripHeader(*t, ImVec2(g.origin.x, stripY), ImVec2(g.x0, eb));
      if (stripOpen_ && stripControl_) drawControlLane(dl, *t, ImVec2(g.x0, stripY), eb2, g.x0, *stripControl_, "##dockctl");
      else if (stripOpen_) drawVelocityEditor(dl, *t, ImVec2(g.x0, stripY), eb2);
      handleTimeArea("##editor", ImVec2(g.x0, ey), ImVec2(g.x1, stripY), g.x0, nullptr);
    } else {
      handleTimeArea("##editor", ImVec2(g.x0, ey), eb2, g.x0, nullptr);
    }
    drawArmedBand(dl, g, ey, eb);
    drawPlayhead(dl, g, ey, eb);
  } else {
    dl->AddText(ImVec2(g.x0 + 12.0f, ey + 12.0f), theme::kTextCaption, "Click a track to see it here");
  }
}

// The lower dock's title on its frame: what it shows, in the track's colour.
void RecorderView::drawDockTitle(ImDrawList* dl, const Body& g) {
  std::string title = "Mixer";
  ImU32 dot = 0;
  if (lower_ == Lower::Sound) {
    const auto* t = selectedTrack();
    title = t ? t->name : std::string("Sound");
    if (t) dot = t->color ? fromRgb(t->color) : t->kind == Track::Kind::Audio ? theme::kKindAnalog : theme::kTrackDefault;
  }
  const ImVec2 ts = ImGui::CalcTextSize(title.c_str());
  const float tx = g.origin.x + 14.0f + (dot ? 14.0f : 0.0f);
  dl->AddRectFilled(ImVec2(g.origin.x + 6.0f, g.lowLine - ts.y * 0.5f - 1.0f), ImVec2(tx + ts.x + 8.0f, g.lowLine + ts.y * 0.5f + 1.0f),
                    theme::kSurfaceWindow, theme::kRadiusFrame);
  if (dot) dl->AddCircleFilled(ImVec2(g.origin.x + 18.0f, g.lowLine), 4.5f, dot, 16);
  dl->AddText(ImVec2(tx, g.lowLine - ts.y * 0.5f), theme::kText, title.c_str());
}

// Its tabs, small, on the frame's top right corner.
void RecorderView::drawDockTabs(ImDrawList* dl, const Body& g) {
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 1.0f));
  const float h = ImGui::GetFrameHeight(), w = ui::iconSegmentWidth();
  const float tx = g.x1 - 2.0f * w - 1.0f - 10.0f;
  dl->AddRectFilled(ImVec2(tx - 5.0f, g.lowLine - h * 0.5f - 2.0f), ImVec2(g.x1 - 5.0f, g.lowLine + h * 0.5f + 2.0f), theme::kSurfaceWindow,
                    theme::kRadiusFrame);
  ImGui::SetCursorScreenPos(ImVec2(tx, g.lowLine - h * 0.5f));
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

void RecorderView::drawBody(float height) {
  const Drawing drawing(*this);
  // The windows first (not inside the toolbar: a window ending there throws off its layout).
  drawExportWindow();
  drawProjectWindow();
  if (!ImGui::GetIO().WantTextInput) bodyKeys();
  const Body g = layOutBody(height);
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(g.topA, g.topB, theme::kSurfacePanel, theme::kRadiusPanel);
  dl->AddRectFilled(ImVec2(g.lowA.x, g.lowLine), g.lowB, theme::kSurfacePanel, theme::kRadiusPanel);
  followPlayhead(g.x0, g.x1);
  drawRulerRow(dl, g);
  drawLanes(g);
  drawTimeBar(ImVec2(g.x0, g.origin.y + g.topH - kTimeBar), ImVec2(g.x1, g.origin.y + g.topH));
  drawSplitter(dl, g);
  drawLowerDock(dl, g);
  // The frames, over the docks' edges: a border, lit along its top.
  ui::dockFrame(dl, g.topA, g.topB);
  ui::dockFrame(dl, ImVec2(g.lowA.x, g.lowLine), g.lowB);
  drawDockTitle(dl, g);
  drawDockTabs(dl, g);
  drawRemoveAsk();
  ImGui::SetCursorScreenPos(ImVec2(g.topA.x, g.topA.y + height));
}

}  // namespace tormix::desktop
