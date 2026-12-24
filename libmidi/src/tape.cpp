#include "tormix/midi/tape.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <utility>

namespace tormix::midi {

namespace {
bool isPedal(const Message& m) { return m.type() == Type::ControlChange && m.controller() == 64; }

void sortEvents(std::vector<TapeEvent>& e) {
  std::ranges::stable_sort(e, {}, &TapeEvent::time);
}

// A take, all of it later (or earlier) on the tape.
void shiftTake(TapeTake& k, double by) {
  k.begin += by;
  k.end += by;
  k.pre += by;
  k.fileStart += by;
  for (auto& e : k.events) e.time += by;
}

void shiftTracks(std::vector<TapeTrack>& tracks, double by) {
  for (auto& t : tracks) {
    for (auto& k : t.takes) shiftTake(k, by);
    for (auto& e : t.events) e.time += by;
  }
}

// The reel moves by whole bars of its first tempo: in quarter notes, so that a move can be taken
// back after the tempo changed.
double barQuarters(const TapeTempo& t) { return t.beats * 4.0 / t.unit; }
double quarterSeconds(double quarters, const TapeTempo& t) { return quarters * 60.0 / t.bpm; }

// Where take `k` of `t` shows: its span, minus what later takes cover.
// Where a take silences the older ones under it: all of its span (replace), or only where it
// has notes (overdub; gaps shorter than a quarter second bridged). Audio has no notes: all.
std::vector<std::pair<double, double>> coverSpans(const TapeTake& k) {
  if (!k.overdub || !k.file.empty()) return {{k.begin, k.end}};
  std::vector<std::pair<double, double>> spans;
  std::map<std::pair<int, int>, double> on;
  for (const auto& e : k.events) {
    if (e.msg.isNoteOn()) on.try_emplace({e.msg.channel(), e.msg.note()}, e.time);
    else if (e.msg.isNoteOff())
      if (auto it = on.find({e.msg.channel(), e.msg.note()}); it != on.end()) {
        spans.emplace_back(it->second, e.time);
        on.erase(it);
      }
  }
  for (const auto& [key, at] : on) spans.emplace_back(at, k.end);  // held to the end
  std::ranges::sort(spans);
  std::vector<std::pair<double, double>> out;
  for (auto [a, b] : spans) {
    a = std::max(a, k.begin), b = std::min(b, k.end);
    if (b <= a) continue;
    if (!out.empty() && a - out.back().second < 0.25) out.back().second = std::max(out.back().second, b);
    else out.emplace_back(a, b);
  }
  return out;
}

std::vector<std::pair<double, double>> visibleSpans(const TapeTrack& t, std::size_t k) {
  std::vector<std::pair<double, double>> visible{{t.takes[k].begin, t.takes[k].end}};
  for (std::size_t j = k + 1; j < t.takes.size(); ++j)
    for (const auto& [a, b] : coverSpans(t.takes[j])) visible = subtractSpan(visible, a, b);
  return visible;
}
}  // namespace

bool ControlKind::matches(const Message& m) const {
  switch (type) {
    case Type::Controller: return m.type() == midi::Type::ControlChange && m.controller() == number;
    case Type::PitchBend: return m.type() == midi::Type::PitchBend;
    case Type::Pressure: return m.type() == midi::Type::ChannelAftertouch;
    case Type::Program:
      return m.type() == midi::Type::ProgramChange ||
             (m.type() == midi::Type::ControlChange && (m.controller() == 0 || m.controller() == 32));
  }
  return false;
}

std::vector<ControlKind> controlKinds(const std::vector<TapeEvent>& events) {
  std::set<ControlKind> found;
  for (const auto& e : events) {
    const auto& m = e.msg;
    switch (m.type()) {
      case Type::ProgramChange: found.insert({ControlKind::Type::Program, 0}); break;
      case Type::ControlChange:
        if (m.controller() != 0 && m.controller() != 32) found.insert({ControlKind::Type::Controller, m.controller()});
        break;
      case Type::PitchBend: found.insert({ControlKind::Type::PitchBend, 0}); break;
      case Type::ChannelAftertouch: found.insert({ControlKind::Type::Pressure, 0}); break;
      default: break;
    }
  }
  // Programs first, then controllers by number, bend, pressure (the enum's order puts
  // controllers first: move programs to the front).
  std::vector<ControlKind> out;
  for (const auto& k : found)
    if (k.type == ControlKind::Type::Program) out.push_back(k);
  for (const auto& k : found)
    if (k.type != ControlKind::Type::Program) out.push_back(k);
  return out;
}

std::string controlName(const ControlKind& k) {
  switch (k.type) {
    case ControlKind::Type::PitchBend: return "Pitch bend";
    case ControlKind::Type::Pressure: return "Aftertouch";
    case ControlKind::Type::Program: return "Program";
    case ControlKind::Type::Controller: break;
  }
  if (const auto n = controllerName(k.number); !n.empty()) return std::format("{} (CC {})", n, k.number);
  return std::format("CC {}", k.number);
}

std::vector<AudioPiece> audioPieces(const TapeTrack& t) {
  std::vector<AudioPiece> out;
  for (std::size_t k = 0; k < t.takes.size(); ++k) {
    const auto& take = t.takes[k];
    if (take.file.empty()) continue;
    for (const auto& [a, b] : visibleSpans(t, k))
      if (b > a) out.push_back({take.file, take.fileStart, a, b});
  }
  std::ranges::sort(out, {}, &AudioPiece::from);
  // Pieces of one recording that meet (a take cut in two) play as one: no fade between them.
  std::vector<AudioPiece> merged;
  for (auto& p : out) {
    if (!merged.empty() && merged.back().file == p.file && merged.back().fileStart == p.fileStart &&
        std::abs(merged.back().to - p.from) < 1e-6) {
      merged.back().to = p.to;
      continue;
    }
    merged.push_back(std::move(p));
  }
  return merged;
}

void tidyEvents(std::vector<TapeEvent>& events) {
  sortEvents(events);
  std::set<std::pair<int, int>> open;  // channel, note
  std::set<int> pedal;                 // channels with the pedal down
  std::vector<TapeEvent> out;
  out.reserve(events.size());
  for (auto& e : events) {
    const auto& m = e.msg;
    if (m.isNoteOn()) {
      open.insert({m.channel(), m.note()});
    } else if (m.isNoteOff()) {
      if (!open.erase({m.channel(), m.note()})) continue;  // ends nothing
    } else if (isPedal(m)) {
      const bool down = m.value() >= 64;
      if (down) pedal.insert(m.channel());
      else if (!pedal.erase(m.channel())) continue;
    }
    out.push_back(std::move(e));
  }
  events = std::move(out);
}

namespace {

// The control data a newer take doesn't replace unless it has the same kind: everything but
// notes and the pedals (sustain, sostenuto, soft, hold 2), which belong to the playing.
std::optional<ControlKind> keptKind(const Message& m) {
  switch (m.type()) {
    case Type::ProgramChange: return ControlKind{ControlKind::Type::Program, 0};
    case Type::ControlChange: {
      const int c = m.controller();
      if (c == 64 || c == 66 || c == 67 || c == 69) return std::nullopt;
      if (c == 0 || c == 32) return ControlKind{ControlKind::Type::Program, 0};  // bank select goes with its program
      return ControlKind{ControlKind::Type::Controller, c};
    }
    case Type::PitchBend: return ControlKind{ControlKind::Type::PitchBend, 0};
    case Type::ChannelAftertouch: return ControlKind{ControlKind::Type::Pressure, 0};
    default: return std::nullopt;
  }
}

}  // namespace

void flatten(TapeTrack& t) {
  if (t.takes.empty()) return;  // events as loaded or set
  std::vector<TapeEvent> out;
  // Under a newer take an older one's control data plays on, unless the newer take has that
  // kind there itself: a take replaces the notes and pedals under it, and only the controls
  // it plays (a program change, a mod wheel sweep you didn't touch stay).
  std::vector<std::vector<std::pair<double, double>>> covers(t.takes.size());
  for (std::size_t j = 0; j < t.takes.size(); ++j) covers[j] = coverSpans(t.takes[j]);
  auto replacedHere = [&](std::size_t k, double time, const ControlKind& kind) {
    for (std::size_t j = k + 1; j < t.takes.size(); ++j)  // any take over it
      for (const auto& [a, b] : covers[j])
        if (time >= a && time < b && std::ranges::any_of(t.takes[j].events, [&](const TapeEvent& e) {
              return e.time >= a && e.time < b && kind.matches(e.msg);
            }))
          return true;
    return false;
  };
  for (std::size_t k = 0; k < t.takes.size(); ++k) {
    const auto& take = t.takes[k];
    const auto visible = visibleSpans(t, k);
    for (const auto& e : take.events) {  // its control data under newer takes
      if (e.time < take.begin || e.time >= take.end) continue;
      if (std::ranges::any_of(visible, [&](const auto& s) { return e.time >= s.first && e.time < s.second; })) continue;
      if (const auto kind = keptKind(e.msg); kind && !replacedHere(k, e.time, *kind)) out.push_back(e);
    }
    for (const auto& [a, b] : visible) {
      if (b <= a) continue;
      std::set<std::pair<int, int>> open;
      std::set<int> pedal;
      for (const auto& e : take.events) {
        if (e.time < a) continue;
        if (e.time >= b) break;
        const auto& m = e.msg;
        if (m.isNoteOn()) open.insert({m.channel(), m.note()});
        else if (m.isNoteOff()) open.erase({m.channel(), m.note()});
        else if (isPedal(m)) {
          if (m.value() >= 64) pedal.insert(m.channel());
          else pedal.erase(m.channel());
        }
        out.push_back(e);
      }
      // Let go of what still sounds where this stretch ends.
      for (const auto& [ch, note] : open) out.push_back({b, Message::noteOff(ch, note)});
      for (int ch : pedal) out.push_back({b, Message::cc(ch, 64, 0)});
    }
  }
  tidyEvents(out);
  t.events = std::move(out);
}

// ---------- tracks ----------

const TapeTrack* Tape::track(const std::string& id) const {
  const auto it = std::ranges::find(tracks_, id, &TapeTrack::id);
  return it == tracks_.end() ? nullptr : &*it;
}

TapeTrack* Tape::track(const std::string& id) {
  const auto it = std::ranges::find(tracks_, id, &TapeTrack::id);
  return it == tracks_.end() ? nullptr : &*it;
}

TapeTrack& Tape::ensure(const std::string& id) {
  if (auto* t = track(id)) return *t;
  tracks_.push_back(TapeTrack{.id = id});
  ++version_;
  return tracks_.back();
}

void Tape::remove(const std::string& id) {
  auto before = tracks_;
  if (std::erase_if(tracks_, [&](const TapeTrack& t) { return t.id == id; }) == 0) return;
  saveUndo(std::move(before), id);  // its files stay: undo brings it back
  ++version_;
}

void Tape::setTracks(std::vector<TapeTrack> tracks) {
  tracks_ = std::move(tracks);
  nextTake_ = 1;
  nextClip_ = 1;
  for (auto& t : tracks_) {
    sortEvents(t.events);
    for (auto& k : t.takes) {
      sortEvents(k.events);
      nextTake_ = std::max(nextTake_, k.id + 1);
      nextClip_ = std::max(nextClip_, k.clip + 1);
    }
  }
  for (auto& t : tracks_) {
    // A recording from before takes (events only): one take, so it can be edited.
    if (t.takes.empty() && !t.events.empty())
      t.takes.push_back({nextTake_++, t.events.front().time, t.events.back().time + 1e-3, t.events.front().time, t.events});
    // Takes from before clips: overlapping ones make a clip, oldest on lane 1.
    for (auto& k : t.takes)
      if (k.clip == 0) placeInClip(t, k, 0);
    flatten(t);
  }
  undo_.clear();
  redo_.clear();
  lastTake_ = {};
  ++version_;
}

// ---------- transport ----------

// ---- the tempo map ----

namespace {

long floorDiv(long a, long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

}  // namespace

namespace {

TapeTempo::Section firstSection(const TapeTempo& t) {
  return {{1, std::clamp(t.bpm, 20.0, 300.0), std::max(1, t.beats), t.unit > 0 ? t.unit : 4}, 0.0, 0, 0.0};
}

// The section a change starts, after section `s`.
TapeTempo::Section nextSection(const TapeTempo::Section& s, const TempoMark& c) {
  const long n = (c.bar - s.mark.bar) * s.mark.beats;
  TapeTempo::Section next{c, s.start + static_cast<double>(n) * s.mark.beatSeconds(), s.firstBeat + n,
                          s.firstQuarter + static_cast<double>(n) * 4.0 / s.mark.unit};
  next.mark.bpm = std::clamp(next.mark.bpm, 20.0, 300.0);
  next.mark.beats = std::max(1, next.mark.beats);
  if (next.mark.unit <= 0) next.mark.unit = 4;
  return next;
}

// The section holding `v`, by one of its starts (time, beat, quarter, bar); before the first:
// the first (it reaches back before 0:00). Walks the map without building it (called for
// every beat the click, the clock and the ruler place).
template <class Key>
TapeTempo::Section sectionBy(const TapeTempo& t, Key key, double v) {
  auto s = firstSection(t);
  for (const auto& c : t.changes) {
    if (c.bar <= s.mark.bar) continue;
    const auto next = nextSection(s, c);
    if (key(next) > v + 1e-9) break;
    s = next;
  }
  return s;
}

}  // namespace

std::vector<TapeTempo::Section> TapeTempo::sections() const {
  std::vector<Section> out{firstSection(*this)};
  for (const auto& c : changes)
    if (c.bar > out.back().mark.bar) out.push_back(nextSection(out.back(), c));
  return out;
}

TempoMark TapeTempo::at(double t) const {
  return sectionBy(*this, [](const Section& s) { return s.start; }, t).mark;
}

TempoMark TapeTempo::atBar(int bar) const {
  return sectionBy(*this, [](const Section& s) { return static_cast<double>(s.mark.bar); }, bar).mark;
}

double TapeTempo::beatAt(double t) const {
  const auto s = sectionBy(*this, [](const Section& x) { return x.start; }, t);
  return static_cast<double>(s.firstBeat) + (t - s.start) / s.mark.beatSeconds();
}

double TapeTempo::timeOfBeat(double beat) const {
  const auto s = sectionBy(*this, [](const Section& x) { return static_cast<double>(x.firstBeat); }, beat);
  return s.start + (beat - static_cast<double>(s.firstBeat)) * s.mark.beatSeconds();
}

double TapeTempo::quarterAt(double t) const {
  const auto s = sectionBy(*this, [](const Section& x) { return x.start; }, t);
  return s.firstQuarter + (t - s.start) * s.mark.bpm / 60.0;
}

double TapeTempo::timeOfQuarter(double q) const {
  const auto s = sectionBy(*this, [](const Section& x) { return x.firstQuarter; }, q);
  return s.start + (q - s.firstQuarter) * 60.0 / s.mark.bpm;
}

std::pair<int, int> TapeTempo::barBeatOf(long beat) const {
  const auto s = sectionBy(*this, [](const Section& x) { return static_cast<double>(x.firstBeat); }, static_cast<double>(beat));
  const long rel = beat - s.firstBeat;
  const long bar = floorDiv(rel, s.mark.beats);
  return {s.mark.bar + static_cast<int>(bar), static_cast<int>(rel - bar * s.mark.beats) + 1};
}

std::pair<int, int> TapeTempo::barBeat(double t) const { return barBeatOf(static_cast<long>(std::floor(beatAt(t) + 1e-9))); }

double TapeTempo::timeOfBar(int bar) const {
  const auto s = sectionBy(*this, [](const Section& x) { return static_cast<double>(x.mark.bar); }, bar);
  return s.start + static_cast<double>(bar - s.mark.bar) * s.mark.beats * s.mark.beatSeconds();
}

void TapeTempo::set(const TempoMark& m) {
  if (m.bar <= 1) {
    bpm = m.bpm, beats = m.beats, unit = m.unit;
    return;
  }
  std::erase_if(changes, [&](const TempoMark& c) { return c.bar == m.bar; });
  changes.push_back(m);
  std::ranges::sort(changes, {}, &TempoMark::bar);
}

void TapeTempo::remove(int bar) { std::erase_if(changes, [&](const TempoMark& c) { return c.bar == bar; }); }

TapeTempo Tape::tidy(TapeTempo t) {
  auto fix = [](TempoMark& m) {
    m.bpm = std::round(std::clamp(m.bpm, 20.0, 300.0) * 100.0) / 100.0;
    m.beats = std::clamp(m.beats, 1, 16);
    m.unit = m.unit == 2 || m.unit == 8 || m.unit == 16 ? m.unit : 4;
  };
  TempoMark first{1, t.bpm, t.beats, t.unit};
  fix(first);
  t.bpm = first.bpm, t.beats = first.beats, t.unit = first.unit;
  std::ranges::sort(t.changes, {}, &TempoMark::bar);
  std::vector<TempoMark> kept;
  for (auto m : t.changes) {
    fix(m);
    if (m.bar < 2 || m.bar > 9999 || (!kept.empty() && kept.back().bar == m.bar)) continue;
    kept.push_back(m);
  }
  t.changes = std::move(kept);
  t.clickSound1 = std::max(0, t.clickSound1), t.clickSound2 = std::max(0, t.clickSound2);
  t.clickNote1 = std::clamp(t.clickNote1, 0, 127), t.clickNote2 = std::clamp(t.clickNote2, 0, 127);
  t.clickVelocity = std::clamp(t.clickVelocity, 1, 127);
  return t;
}

double Tape::position(double now) const { return playing_ ? startPos_ + (now - startWall_) : startPos_; }

double Tape::length() const {
  double end = 0;
  for (const auto& t : tracks_) {
    if (!t.events.empty()) end = std::max(end, t.events.back().time);
    for (const auto& k : t.takes)
      if (!k.file.empty()) end = std::max(end, k.end);
  }
  return end;
}

double Tape::songEnd(const std::vector<TapeTrack>& tracks) {
  double end = 0;
  for (const auto& t : tracks) {
    // The last note (its end): controllers after it, a pedal let go, don't make the song longer.
    for (auto e = t.events.rbegin(); e != t.events.rend(); ++e)
      if (e->msg.isNoteOn() || e->msg.isNoteOff()) {
        end = std::max(end, e->time);
        break;
      }
    for (const auto& k : t.takes)
      if (!k.file.empty()) end = std::max(end, k.end);
  }
  return end;
}

void Tape::setMarkers(const TapeMarkers& m) {
  markers_ = m;
  markers_.left = std::max(0.0, markers_.left);
  markers_.right = std::max(0.0, markers_.right);
}

void Tape::setLeft(double at) {
  markers_.left = std::max(0.0, at);
  if (markers_.right > 0 && markers_.left > markers_.right) std::swap(markers_.left, markers_.right);
  ++version_;
}

void Tape::setRight(double at) {
  markers_.right = std::max(0.0, at);
  if (markers_.left > markers_.right) std::swap(markers_.left, markers_.right);
  ++version_;
}

void Tape::setLoop(bool on) {
  markers_.loop = on;
  ++version_;
}

void Tape::play(double now) {
  if (playing_) return;
  programs_.clear();  // chasing sends every program again
  startWall_ = now;
  played_ = startPos_;
  fromHere_ = true;
  playing_ = true;
}

void Tape::pause(double now, std::vector<TapeOut>& out) {
  if (recording_) finishTake(now);
  if (playing_) startPos_ = position(now);
  playing_ = false;
  releaseAll(out);
}

void Tape::locate(double pos, double now, std::vector<TapeOut>& out) {
  if (recording_) finishTake(now);
  startPos_ = std::max(0.0, pos);
  startWall_ = now;
  played_ = startPos_;
  fromHere_ = true;
  programs_.clear();
  releaseAll(out);
}

void Tape::setArmed(bool on, double now) {
  (void)now;
  armed_ = on;
  if (!on) buffer_.clear();
}

bool Tape::recordable(const Message& m) {
  switch (m.type()) {
    case Type::NoteOn:
    case Type::NoteOff:
    case Type::PolyAftertouch:
    case Type::ChannelAftertouch:
    case Type::PitchBend:
    case Type::ControlChange:
    case Type::ProgramChange: return true;  // part of the performance (docs/RECORDER.md, "Tracks")
    default: return false;                  // sysex, clock: the timing is the rig's
  }
}

std::vector<TapeEvent>* Tape::takeFor(const std::string& track) {
  for (auto& [id, events] : take_)
    if (id == track) return &events;
  return nullptr;
}

void Tape::record(double now, std::vector<TapeOut>& out) {
  if (recording_) {  // again: punch out, keep playing
    finishTake(now);
    return;
  }
  (void)out;
  double pos = position(now);
  recTracks_.clear();
  recAudio_.clear();
  take_.clear();
  spans_.clear();
  for (const auto& t : tracks_) {
    if (t.record && !t.audio) recTracks_.push_back(t.id);
    if (t.record && t.audio && audio_) recAudio_.push_back(t.id);
  }

  // ARMED: what was played in the last seconds, from the first note after the last silence.
  double from = now;  // wall time the take starts at
  if (armed_) {
    struct Ev {
      double wall;
      std::string track;
      const Message* msg;
    };
    std::vector<Ev> all;
    for (const auto& [id, buf] : buffer_)
      for (const auto& b : buf)
        if (b.wall >= now - armedSeconds_) all.push_back({b.wall, id, &b.msg});
    std::ranges::stable_sort(all, {}, &Ev::wall);
    // Where something sounds: held notes, and the marked audio tracks over their threshold
    // (each span as a note of its own).
    struct Edge {
      double wall;
      int by;  // +1 starts sounding, -1 stops
    };
    std::vector<Edge> edges;
    std::map<std::tuple<std::string, int, int>, int> held;
    for (const auto& e : all) {
      const auto& m = *e.msg;
      if (m.isNoteOn()) {
        ++held[{e.track, m.channel(), m.note()}];
        edges.push_back({e.wall, +1});
      } else if (m.isNoteOff()) {
        auto it = held.find({e.track, m.channel(), m.note()});
        if (it != held.end() && it->second > 0) {
          --it->second;
          edges.push_back({e.wall, -1});
        }
      }
    }
    if (audio_ && !recAudio_.empty())
      for (const auto& [a, b] : audio_->armedSound(recAudio_, now - armedSeconds_)) {
        edges.push_back({a, +1});
        edges.push_back({b, -1});
      }
    std::ranges::stable_sort(edges, {}, &Edge::wall);
    int sounding = 0;
    double quietSince = now - armedSeconds_;
    std::optional<double> start;
    for (const auto& e : edges) {
      if (e.by > 0) {
        if (sounding == 0 && (!start || e.wall - quietSince >= kSilence)) start = e.wall;
        ++sounding;
      } else if (--sounding == 0) {
        quietSince = e.wall;
      }
    }
    if (start) {
      from = *start;
      // Every track that played in the take records, with the marked ones.
      for (const auto& [id, buf] : buffer_)
        if (std::ranges::any_of(buf, [&](const Buffered& b) { return b.wall >= from && b.msg.isNoteOn(); }) &&
            !std::ranges::contains(recTracks_, id))
          recTracks_.push_back(id);
    }
  }
  // Nothing marked (and nothing caught): it records all the same, for tracks marked while it runs.

  // Where the take goes: back in time, where it was played, ending where the tape is. When
  // that reaches before 0:00, the whole reel moves later to make room.
  takeQuarters_ = 0;
  const double caught = now - from;
  takeStart_ = pos - caught;
  if (takeStart_ < 0) {
    const double by = shiftReel(-takeStart_);
    pos += by;
    takeStart_ += by;
  }
  takePre_ = pos;  // the caught seconds end here
  countEnd_ = 0;
  // Pre-roll: only from a stopped tape with nothing caught. The tape starts the pre-roll
  // before the playhead (it may be before 0:00: the reel moves only if notes land there).
  if (preRoll_ > 0 && !playing_ && caught <= 0) {
    countEnd_ = now + preRoll_;
    takeStart_ = pos - preRoll_;
    pos -= preRoll_;
  }
  for (const auto& id : recTracks_) {
    std::vector<TapeEvent> events;
    for (const auto& [bid, buf] : buffer_)
      if (bid == id)
        for (const auto& b : buf)
          if (b.wall >= from) events.push_back({takeStart_ + (b.wall - from), b.msg});
    take_.emplace_back(id, std::move(events));
  }
  // The tape runs on from there, recording (when it moved on to make room, playback skips).
  if (!playing_ || pos != position(now)) {
    played_ = pos;
    fromHere_ = !playing_;
  }
  startPos_ = pos;
  startWall_ = now;
  playing_ = recording_ = true;
  // The audio side hears where the tape is first (it may have moved to make room), so the
  // take's first block isn't placed by the old position.
  tellClock(now);
  startAudio(pos, caught > 0 ? std::optional<double>(from) : std::nullopt);
}

double Tape::shiftReel(double need) {
  // Whole bars: what was played to the click stays on its beats (the grid starts at 0:00).
  const double bar = tempo_.barSeconds(0.0);
  const double quarters = std::max(1.0, std::ceil(need / bar - 1e-9)) * barQuarters(tempo_);
  const double by = quarterSeconds(quarters, tempo_);
  shiftTracks(tracks_, by);
  shiftMap(quarters);
  takeQuarters_ += quarters;
  return by;
}

void Tape::shiftMap(double quarters) {
  if (quarters == 0) return;
  // Tempo changes stay on their music.
  const int bars = static_cast<int>(std::lround(quarters / barQuarters(tempo_)));
  for (auto& c : tempo_.changes) c.bar += bars;
  std::erase_if(tempo_.changes, [](const TempoMark& c) { return c.bar < 2; });
  // So does the loop range (the tempo grid starts at 0:00 and can't).
  if (markers_.range()) {
    const double by = quarterSeconds(quarters, tempo_);
    markers_.left = std::max(0.0, markers_.left + by);
    markers_.right = std::max(0.0, markers_.right + by);
  }
}

void Tape::startAudio(double at, std::optional<double> caughtFrom) {
  if (audio_ && !recAudio_.empty()) audio_->start(recAudio_, at, caughtFrom);
}

void Tape::finishTake(double now, std::optional<double> endAt) {
  if (!recording_) return;
  recording_ = false;
  bool any = false;
  // Notes played in a pre-roll that started before 0:00: the whole reel moves later, by whole bars.
  double earliest = 0;
  for (const auto& [id, events] : take_)
    for (const auto& e : events) earliest = std::min(earliest, e.time);
  double shifted = 0;  // what the audio files, placed in the old timeline, move by too
  if (earliest < 0) {
    const double by = shifted = shiftReel(-earliest);
    for (auto& [id, events] : take_)
      for (auto& e : events) e.time += by;
    takeStart_ += by;
    takePre_ += by;
    startPos_ += by;
    played_ += by;  // the playhead with it: nothing it has played comes again
  }
  // The tape without this take, for undo.
  const double quarters = std::exchange(takeQuarters_, 0.0);
  auto before = tracks_;
  if (quarters != 0) shiftTracks(before, -quarterSeconds(quarters, tempo_));
  const double takeEnd = endAt ? *endAt + shifted : position(now);
  for (auto& [id, events] : take_) {
    if (events.empty()) continue;
    auto& t = ensure(id);
    t.hidden = false;  // a hidden track that got a recording shows again
    // A track with events but no takes yet (set directly): they become its first take.
    if (t.takes.empty() && !t.events.empty()) {
      t.takes.push_back({nextTake_++, 0.0, t.events.back().time + 1e-3, 0.0, t.events});
      placeInClip(t, t.takes.back(), 0);
    }
    sortEvents(events);
    // The take starts where it was recorded; a pre-roll's part only from its first note.
    double begin = std::max(0.0, takeStart_);
    if (takePre_ > begin && countEnd_ > 0) begin = std::min(takePre_, events.front().time);
    double end = takeEnd;
    if (const auto sp = spans_.find(id); sp != spans_.end()) {  // marked or unmarked during the take
      begin = std::max(begin, sp->second.begin + shifted);
      end = std::min(end, sp->second.end + shifted);
    }
    TapeTake take{nextTake_++, begin, std::max(end, begin + 1e-3), std::clamp(takePre_, begin, std::max(end, begin)), std::move(events)};
    take.overdub = overdub_;
    placeInClip(t, take, 0);  // over a clip: its next take; else a clip of its own
    lastTake_ = {id, take.id};
    t.takes.push_back(std::move(take));
    flatten(t);
    any = true;
  }
  // Audio: the files the recorder wrote, as takes. A pre-roll's part stays in the file,
  // trimmed off (it shows greyed and can be dragged back out). What ARMED caught is the
  // take's pre-recording, as on a MIDI take.
  if (audio_ && !recAudio_.empty()) {
    const double begin = countEnd_ > 0 ? std::max(0.0, takePre_) : std::max(0.0, takeStart_);
    const double end = std::max(takeEnd, begin + 1e-3);
    const double pre = countEnd_ > 0 ? begin : std::clamp(takePre_, begin, end);
    // Stopped during the count-in: it never reached the punch-in, so no take (the file only
    // holds the count-in).
    const bool countInOnly = countEnd_ > 0 && takeEnd < takePre_;
    for (auto& w : audio_->stop()) {
      if (w.file.empty() || countInOnly) continue;
      auto& t = ensure(w.track);
      t.audio = true;  // even when it was removed while recording (it comes back, with its take)
      TapeTake take{nextTake_++, begin, end, pre, {}, std::move(w.file), w.fileStart + shifted};
      take.overdub = overdub_;
      placeInClip(t, take, 0);
      lastTake_ = {t.id, take.id};
      t.takes.push_back(std::move(take));
      any = true;
    }
  }
  take_.clear();
  spans_.clear();
  recTracks_.clear();
  recAudio_.clear();
  if (any || quarters != 0) saveUndo(std::move(before), {}, quarters);  // the reel can have moved with nothing recorded
  ++version_;
}

void Tape::changeTempo(const TapeTempo& t) {
  const TapeTempo from = tempo_;
  const TapeTempo to = tidy(t);
  tempo_ = to;
  ++version_;
  if (from.sameGrid(to)) return;
  const auto move = [&](double x) { return to.timeOfQuarter(from.quarterAt(x)); };
  // `off`: how many quarter notes earlier than the tape now `tracks` are (undo: before the reel moved).
  const auto moveTracks = [&](std::vector<TapeTrack>& tracks, double off = 0) {
    const double was = quarterSeconds(off, from), is = quarterSeconds(off, to);
    const auto place = [&](double x) { return move(x + was) - is; };
    for (auto& tr : tracks) {
      if (tr.audio) continue;
      for (auto& tk : tr.takes) {
        if (!tk.file.empty()) continue;
        tk.begin = place(tk.begin);
        tk.end = place(tk.end);
        tk.pre = place(tk.pre);
        for (auto& e : tk.events) e.time = place(e.time);
      }
      flatten(tr);
    }
  };
  moveTracks(tracks_);
  double off = recording_ ? takeQuarters_ : 0.0;
  for (auto& u : std::views::reverse(undo_)) moveTracks(u.tracks, off += u.quarters);
  off = 0;
  for (auto& r : std::views::reverse(redo_)) moveTracks(r.tracks, off -= r.quarters);
  if (markers_.range() || markers_.left > 0 || markers_.right > 0) {
    markers_.left = move(markers_.left);
    markers_.right = move(markers_.right);
  }
}

void Tape::saveUndo(std::vector<TapeTrack> before, std::string removed, double quarters) {
  // An edit while recording: undone after the take is, when the reel is back where it was.
  if (recording_ && takeQuarters_ != 0) shiftTracks(before, -quarterSeconds(takeQuarters_, tempo_));
  undo_.push_back({std::move(before), std::move(removed), quarters});
  if (undo_.size() > 100) undo_.erase(undo_.begin());
  redo_.clear();
}

Tape::Step Tape::apply(Step step, int dir) {
  Step back{tracks_, step.removed, step.quarters};
  for (auto& t : tracks_) {
    const auto it = std::ranges::find(step.tracks, t.id, &TapeTrack::id);
    t.takes = it == step.tracks.end() ? std::vector<TapeTake>{} : std::move(it->takes);
    t.events = it == step.tracks.end() ? std::vector<TapeEvent>{} : std::move(it->events);
  }
  if (!step.removed.empty() && dir > 0) {
    std::erase_if(tracks_, [&](const TapeTrack& t) { return t.id == step.removed; });
  } else if (!step.removed.empty() && !track(step.removed)) {
    if (const auto it = std::ranges::find(step.tracks, step.removed, &TapeTrack::id); it != step.tracks.end())
      tracks_.insert(tracks_.begin() + std::min(it - step.tracks.begin(), std::ssize(tracks_)), std::move(*it));
  }
  shiftMap(dir * step.quarters);
  ++version_;
  return back;
}

bool Tape::undo(double now, std::vector<TapeOut>& out) {
  if (recording_) finishTake(now);
  if (undo_.empty()) return false;
  releaseAll(out);
  redo_.push_back(apply(std::move(undo_.back()), -1));
  undo_.pop_back();
  return true;
}

bool Tape::redo(double now, std::vector<TapeOut>& out) {
  if (recording_) finishTake(now);
  if (redo_.empty()) return false;
  releaseAll(out);
  undo_.push_back(apply(std::move(redo_.back()), 1));
  redo_.pop_back();
  return true;
}

// ---------- editing takes ----------

TapeTake* Tape::findTake(const std::string& track, int take, TapeTrack** owner) {
  auto* t = this->track(track);
  if (!t) return nullptr;
  const auto it = std::ranges::find(t->takes, take, &TapeTake::id);
  if (it == t->takes.end()) return nullptr;
  if (owner) *owner = t;
  return &*it;
}

bool Tape::moveTake(const std::string& track, int take, double by) {
  TapeTrack* t = nullptr;
  auto* k = findTake(track, take, &t);
  if (!k || by == 0) return false;
  by = std::max(by, -k->begin);  // not before 0:00
  auto before = tracks_;
  shiftTake(*k, by);
  flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

void Tape::placeInClip(TapeTrack& t, TapeTake& k, int lane) {
  const auto overlaps = [&](const TapeTake& o) { return &o != &k && o.begin < k.end && k.begin < o.end; };
  k.clip = 0;
  for (const auto& o : t.takes)
    if (o.clip != 0 && overlaps(o)) {
      k.clip = o.clip;
      break;
    }
  if (k.clip == 0) {
    k.clip = nextClip_++;
    k.lane = std::max(1, lane);
    return;
  }
  const auto busy = [&](int l) {
    return std::ranges::any_of(t.takes, [&](const TapeTake& o) { return o.clip == k.clip && o.lane == l && overlaps(o); });
  };
  if (lane > 0 && !busy(lane)) {
    k.lane = lane;
    return;
  }
  int top = 0;
  for (const auto& o : t.takes)
    if (&o != &k && o.clip == k.clip) top = std::max(top, o.lane);
  k.lane = top + 1;
}

bool Tape::moveClip(const std::string& from, int clip, const std::string& to, double by) {
  if (recording_) return false;
  auto* src = track(from);
  auto* dst = track(to);
  if (!src || !dst || src->audio != dst->audio) return false;
  double earliest = 1e300;
  for (const auto& k : src->takes)
    if (k.clip == clip) earliest = std::min(earliest, k.begin);
  if (earliest == 1e300) return false;
  by = std::max(by, -earliest);  // not before 0:00
  if (src == dst && by == 0) return false;
  auto before = tracks_;
  if (src == dst) {
    for (auto& k : src->takes)
      if (k.clip == clip) shiftTake(k, by);
    flatten(*src);
  } else {
    const int newClip = nextClip_++;  // a clip of its own there, its lanes as they were
    for (auto it = src->takes.begin(); it != src->takes.end();) {
      if (it->clip != clip) {
        ++it;
        continue;
      }
      auto k = std::move(*it);
      it = src->takes.erase(it);
      if (by != 0) shiftTake(k, by);
      k.clip = newClip;
      dst->takes.push_back(std::move(k));
    }
    if (src->takes.empty()) src->events.clear();  // nothing left: nothing plays
    else flatten(*src);
    dst->hidden = false;
    flatten(*dst);
  }
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::moveTakeTo(const std::string& from, int take, const std::string& to, int lane, double by) {
  if (recording_) return false;
  auto* src = track(from);
  auto* dst = track(to);
  if (!src || !dst || src->audio != dst->audio) return false;
  const auto it = std::ranges::find(src->takes, take, &TapeTake::id);
  if (it == src->takes.end()) return false;
  by = std::max(by, -it->begin);  // not before 0:00
  if (src == dst && by == 0 && (lane <= 0 || lane == it->lane)) return false;
  auto before = tracks_;
  if (src == dst) {
    auto& k = *it;
    if (by != 0) shiftTake(k, by);
    if (lane > 0 && lane != k.lane) {
      // Another take of the clip on that lane, where this one is: they swap lanes.
      for (auto& o : src->takes)
        if (&o != &k && o.clip == k.clip && o.lane == lane && o.begin < k.end && k.begin < o.end) o.lane = k.lane;
      k.lane = lane;
    }
    flatten(*src);
  } else {
    auto k = std::move(*it);
    src->takes.erase(it);
    if (by != 0) shiftTake(k, by);
    const int want = lane > 0 ? lane : k.lane;
    dst->takes.push_back(std::move(k));
    placeInClip(*dst, dst->takes.back(), want);
    if (src->takes.empty()) src->events.clear();
    else flatten(*src);
    dst->hidden = false;
    flatten(*dst);
  }
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::deleteClip(const std::string& track, int clip) {
  auto* t = this->track(track);
  if (!t || recording_ || std::ranges::none_of(t->takes, [&](const TapeTake& k) { return k.clip == clip; })) return false;
  auto before = tracks_;
  std::erase_if(t->takes, [&](const TapeTake& k) { return k.clip == clip; });
  if (t->takes.empty()) t->events.clear();
  else flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::trimTake(const std::string& track, int take, double begin, double end) {
  TapeTrack* t = nullptr;
  auto* k = findTake(track, take, &t);
  if (!k) return false;
  begin = std::max(0.0, begin);
  if (end - begin < 0.01 || (begin == k->begin && end == k->end)) return false;
  auto before = tracks_;
  k->begin = begin;
  k->end = end;
  k->pre = std::clamp(k->pre, begin, end);
  flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::deleteTake(const std::string& track, int take) {
  TapeTrack* t = nullptr;
  if (!findTake(track, take, &t)) return false;
  auto before = tracks_;
  std::erase_if(t->takes, [&](const TapeTake& k) { return k.id == take; });
  flatten(*t);
  if (t->takes.empty()) t->events.clear();
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::deleteTakes(const std::vector<std::pair<std::string, int>>& takes) {
  if (recording_) return false;
  auto before = tracks_;
  std::set<TapeTrack*> changed;
  for (const auto& [track, take] : takes)
    if (auto* t = this->track(track); t && std::erase_if(t->takes, [&](const TapeTake& k) { return k.id == take; }) > 0) changed.insert(t);
  if (changed.empty()) return false;
  for (auto* t : changed) {
    if (t->takes.empty()) t->events.clear();
    else flatten(*t);
  }
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::deleteControls(const std::string& track, const ControlKind& kind, double from, double to) {
  auto* t = this->track(track);
  if (!t || t->audio || to <= from) return false;
  auto before = tracks_;
  bool any = false;
  auto drop = [&](std::vector<TapeEvent>& events) {
    any |= std::erase_if(events, [&](const TapeEvent& e) { return e.time >= from && e.time < to && kind.matches(e.msg); }) > 0;
  };
  for (auto& k : t->takes) drop(k.events);
  if (t->takes.empty()) drop(t->events);
  if (!any) return false;
  flatten(*t);
  tidyEvents(t->events);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::setVelocities(const std::string& track, const std::vector<NoteVelocity>& notes) {
  auto* t = this->track(track);
  if (!t || t->audio || recording_ || notes.empty()) return false;
  auto before = tracks_;
  bool any = false;
  auto set = [&](std::vector<TapeEvent>& events) {
    for (auto& e : events) {
      if (!e.msg.isNoteOn()) continue;
      for (const auto& n : notes)
        if (e.msg.data1() == n.key && std::abs(e.time - n.start) < 1e-6) {
          const auto v = static_cast<std::uint8_t>(std::clamp(n.velocity, 1, 127));
          if (e.msg.bytes[2] != v) e.msg.bytes[2] = v, any = true;
        }
    }
  };
  for (auto& k : t->takes) set(k.events);
  if (t->takes.empty()) set(t->events);
  else flatten(*t);
  if (!any) return false;
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::changeEvents(const std::string& track, const std::vector<EventChange>& changes) {
  auto* t = this->track(track);
  if (!t || t->audio || recording_ || changes.empty()) return false;
  auto before = tracks_;
  bool any = false;
  auto change = [&](std::vector<TapeEvent>& events) {
    for (auto& e : events)
      for (const auto& c : changes)
        if (std::abs(e.time - c.time) < 1e-6 && e.msg == c.before && !(c.before == c.after)) {
          e.msg = c.after;
          any = true;
          break;
        }
  };
  for (auto& k : t->takes) change(k.events);
  if (t->takes.empty()) change(t->events);
  else flatten(*t);
  if (!any) return false;
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::deletePre(const std::string& track, int take) {
  const auto* k = findTake(track, take);
  if (!k || k->pre <= k->begin) return false;
  return trimTake(track, take, k->pre, k->end);
}

namespace {
// Two takes from one at `at`: the left ends there, the right starts there with the notes
// that were held across it played again.
std::pair<TapeTake, TapeTake> split(const TapeTake& k, double at, int rightId) {
  TapeTake left = k, right = k;
  left.end = at;
  left.pre = std::min(k.pre, at);
  right.id = rightId;
  right.begin = at;
  right.pre = std::max(k.pre, at);
  std::map<std::pair<int, int>, int> held;  // channel, note -> velocity
  for (const auto& e : k.events) {
    if (e.time >= at) break;
    if (e.msg.isNoteOn()) held[{e.msg.channel(), e.msg.note()}] = e.msg.velocity();
    else if (e.msg.isNoteOff()) held.erase({e.msg.channel(), e.msg.note()});
  }
  for (const auto& [key, vel] : held) right.events.push_back({at, Message::noteOn(key.first, key.second, vel)});
  std::ranges::stable_sort(right.events, {}, &TapeEvent::time);
  return {std::move(left), std::move(right)};
}
}  // namespace

bool Tape::cutTake(const std::string& track, int take, double at) {
  TapeTrack* t = nullptr;
  const auto* k = findTake(track, take, &t);
  if (!k || at <= k->begin + 0.01 || at >= k->end - 0.01) return false;
  auto before = tracks_;
  auto [left, right] = split(*k, at, nextTake_++);
  const auto it = std::ranges::find(t->takes, take, &TapeTake::id);
  *it = std::move(left);
  t->takes.insert(it + 1, std::move(right));
  flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::cutAll(double at) {
  auto before = tracks_;
  bool any = false;
  for (auto& t : tracks_) {
    for (std::size_t i = 0; i < t.takes.size(); ++i) {
      const auto& k = t.takes[i];
      if (at <= k.begin + 0.01 || at >= k.end - 0.01) continue;
      auto [left, right] = split(k, at, nextTake_++);
      t.takes[i] = std::move(left);
      t.takes.insert(t.takes.begin() + static_cast<std::ptrdiff_t>(i) + 1, std::move(right));
      ++i;
      any = true;
    }
    flatten(t);
  }
  if (!any) return false;
  saveUndo(std::move(before));
  ++version_;
  return true;
}

// ---------- data ----------

// ---------- segments ----------

namespace {
// Which of a take's events are in from..to: notes that start there (and their Note Offs,
// wherever), pedal presses there (and their releases), other control data there.
std::vector<bool> inRange(const TapeTake& k, double from, double to) {
  std::vector<bool> in(k.events.size(), false);
  std::map<std::pair<int, int>, std::deque<bool>> notes;  // channel, note -> open Note Ons: inside?
  std::map<int, std::deque<bool>> pedals;                // channel -> open presses: inside?
  for (std::size_t i = 0; i < k.events.size(); ++i) {
    const auto& e = k.events[i];
    const auto& m = e.msg;
    const bool here = e.time >= from && e.time < to;
    if (m.isNoteOn()) {
      notes[{m.channel(), m.note()}].push_back(here);
      in[i] = here;
    } else if (m.isNoteOff()) {
      auto& q = notes[{m.channel(), m.note()}];
      if (!q.empty()) {
        // It ends the last one started: an earlier one was struck again (or hidden by a cut).
        in[i] = q.back();
        q.clear();
      } else {
        in[i] = here;  // ends nothing: tidied away later
      }
    } else if (isPedal(m)) {
      auto& q = pedals[m.channel()];
      if (m.value() >= 64) {
        q.push_back(here);
        in[i] = here;
      } else if (!q.empty()) {
        in[i] = q.front();
        q.clear();
      } else {
        in[i] = here;
      }
    } else {
      in[i] = here;
    }
  }
  return in;
}

// The takes a segment covers on its track, with the part of the segment over each (within
// what the take shows).
struct Covered {
  const TapeTake* take;
  double from, to;
};
std::vector<Covered> covered(const TapeTrack& t, const TapeSegment& s) {
  std::vector<Covered> out;
  if (t.audio) return out;
  for (const auto& k : t.takes) {
    if (k.lane != s.lane) continue;
    const double a = std::max(s.from, k.begin), b = std::min(s.to, k.end);
    if (b - a > 1e-6) out.push_back({&k, a, b});
  }
  return out;
}

// Ends the notes of `part` (some of `k`'s events) whose end isn't in it: where the key was struck
// again, else, with `atEnd`, where the take ends.
void endNotes(const TapeTake& k, std::vector<TapeEvent>& part, bool atEnd) {
  std::map<std::pair<int, int>, double> open;  // channel, note -> when it started
  for (const auto& e : part) {
    if (e.msg.isNoteOn()) open[{e.msg.channel(), e.msg.note()}] = e.time;
    else if (e.msg.isNoteOff()) open.erase({e.msg.channel(), e.msg.note()});
  }
  for (const auto& [key, start] : open) {
    const auto again = std::ranges::find_if(k.events, [&](const TapeEvent& e) {
      return e.time > start && e.msg.isNoteOn() && std::pair{e.msg.channel(), e.msg.note()} == key;
    });
    if (again != k.events.end()) part.push_back({std::min(again->time, k.end), Message::noteOff(key.first, key.second)});
    else if (atEnd) part.push_back({std::max(start, k.end), Message::noteOff(key.first, key.second)});
  }
  sortEvents(part);
}

// The events of a take in from..to (see inRange) as it plays them: ended where the take ends. A pedal still down at the end let go there.
// Note Offs past `to` stay; a pedal let go after the last note is let go with it.
std::vector<TapeEvent> eventsIn(const TapeTake& k, double from, double to) {
  const auto in = inRange(k, from, to);
  std::vector<TapeEvent> out;
  for (std::size_t i = 0; i < k.events.size(); ++i)
    if (in[i]) out.push_back({std::min(k.events[i].time, k.end), k.events[i].msg});
  tidyEvents(out);
  endNotes(k, out, true);
  double last = to;
  for (const auto& e : out)
    if (!isPedal(e.msg)) last = std::max(last, e.time);
  for (auto& e : out) e.time = std::min(e.time, last);
  std::set<int> down;
  for (const auto& e : out) {
    if (isPedal(e.msg)) {
      if (e.msg.value() >= 64) down.insert(e.msg.channel());
      else down.erase(e.msg.channel());
    }
  }
  for (int ch : down) out.push_back({last, Message::cc(ch, 64, 0)});
  return out;
}
}  // namespace

TapeCopied Tape::copySegments(const std::vector<TapeSegment>& segments, const std::vector<std::string>& trackOrder) const {
  TapeCopied c;
  // The copied tracks in the order given (tracks not in it after, in the order met).
  std::vector<std::string> order;
  for (const auto& id : trackOrder)
    if (std::ranges::any_of(segments, [&](const TapeSegment& s) { return s.track == id; })) order.push_back(id);
  for (const auto& s : segments)
    if (std::ranges::find(order, s.track) == order.end()) order.push_back(s.track);
  double origin = 1e300;
  for (const auto& s : segments) {
    const auto* t = track(s.track);
    if (!t) continue;
    for (const auto& cv : covered(*t, s)) {
      TapeCopied::Piece p;
      p.track = static_cast<int>(std::ranges::find(order, s.track) - order.begin());
      p.lane = s.lane;
      p.from = cv.from;
      p.to = cv.to;
      p.events = eventsIn(*cv.take, cv.from, cv.to);
      origin = std::min(origin, p.from);
      c.pieces.push_back(std::move(p));
    }
  }
  for (auto& p : c.pieces) {
    p.from -= origin;
    p.to -= origin;
    for (auto& e : p.events) e.time -= origin;
  }
  return c;
}

bool Tape::deleteSegments(const std::vector<TapeSegment>& segments) {
  if (recording_) return false;
  auto before = tracks_;
  std::set<TapeTrack*> changed;
  for (const auto& s : segments) {
    auto* t = track(s.track);
    if (!t) continue;
    for (const auto& cv : covered(*t, s)) {
      auto& k = *std::ranges::find(t->takes, cv.take->id, &TapeTake::id);
      const auto in = inRange(k, cv.from, cv.to);
      std::vector<TapeEvent> keep;
      for (std::size_t i = 0; i < k.events.size(); ++i)
        if (!in[i]) keep.push_back(k.events[i]);
      if (keep.size() == k.events.size()) continue;
      tidyEvents(keep);
      endNotes(k, keep, false);
      k.events = std::move(keep);
      changed.insert(t);
    }
  }
  if (changed.empty()) return false;
  for (auto* t : changed) flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::paste(const TapeCopied& copied, const std::vector<std::string>& targets, double at) {
  if (recording_ || copied.empty()) return false;
  at = std::max(0.0, at);
  auto before = tracks_;
  std::set<TapeTrack*> changed;
  for (const auto& p : copied.pieces) {
    if (p.track < 0 || p.track >= static_cast<int>(targets.size())) continue;
    auto* t = track(targets[static_cast<std::size_t>(p.track)]);
    if (!t || t->audio) continue;
    TapeTake k;
    k.id = nextTake_++;
    k.begin = k.pre = at + p.from;
    k.end = at + p.to;
    for (auto e : p.events) {
      e.time += at;
      k.end = std::max(k.end, e.time);
      k.events.push_back(e);
    }
    sortEvents(k.events);
    t->takes.push_back(std::move(k));
    placeInClip(*t, t->takes.back(), p.lane);
    t->hidden = false;
    changed.insert(t);
  }
  if (changed.empty()) return false;
  for (auto* t : changed) flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::combine(const std::string& track, int clip, const std::vector<TapeSegment>& segments) {
  auto* t = this->track(track);
  if (!t || t->audio || recording_) return false;
  TapeTake comp;
  comp.begin = 1e300;
  comp.end = -1e300;
  for (const auto& k : t->takes)
    if (k.clip == clip) comp.begin = std::min(comp.begin, k.begin), comp.end = std::max(comp.end, k.end);
  if (comp.begin > comp.end) return false;
  bool any = false;
  for (const auto& s : segments) {
    if (s.track != track) continue;
    for (const auto& cv : covered(*t, s)) {
      if (cv.take->clip != clip) continue;
      any = true;
      for (auto& e : eventsIn(*cv.take, cv.from, cv.to)) {
        comp.end = std::max(comp.end, e.time);
        comp.events.push_back(std::move(e));
      }
    }
  }
  if (!any) return false;
  auto before = tracks_;
  tidyEvents(comp.events);
  comp.id = nextTake_++;
  comp.pre = comp.begin;
  comp.clip = clip;
  comp.lane = 1;
  std::erase_if(t->takes, [&](const TapeTake& k) { return k.clip == clip; });
  t->takes.push_back(std::move(comp));
  flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

bool Tape::setComp(const std::string& track, int take) {
  TapeTrack* t = nullptr;
  auto* k = findTake(track, take, &t);
  if (!k || recording_) return false;
  const int clip = k->clip;
  const bool others = std::ranges::any_of(t->takes, [&](const TapeTake& o) { return o.clip == clip && o.id != take; });
  if (!others && k->lane == 1) return false;
  auto before = tracks_;
  std::erase_if(t->takes, [&](const TapeTake& o) { return o.clip == clip && o.id != take; });
  findTake(track, take)->lane = 1;
  flatten(*t);
  saveUndo(std::move(before));
  ++version_;
  return true;
}

void Tape::input(const std::string& id, const Message& m, double now) {
  if (!recordable(m)) return;
  if (armed_) {
    auto it = std::ranges::find(buffer_, id, &std::pair<std::string, std::deque<Buffered>>::first);
    if (it == buffer_.end()) {
      buffer_.emplace_back(id, std::deque<Buffered>{});
      it = std::prev(buffer_.end());
    }
    auto& buf = it->second;
    buf.push_back({now, m});
    // Keep a little more than the ARMED seconds: a silence is looked for before them.
    while (!buf.empty() && buf.front().wall < now - armedSeconds_ - kSilence) buf.pop_front();
  }
  if (recording_ && std::ranges::contains(recTracks_, id))
    if (auto* events = takeFor(id)) events->push_back({position(now), m});
}

void Tape::setRecord(const std::string& id, bool on, double now) {
  auto* t = track(id);
  if (!t || t->record == on) return;
  t->record = on;
  ++version_;
  if (!recording_ || t->audio) return;
  const double pos = position(now);
  if (on && !std::ranges::contains(recTracks_, id)) {
    recTracks_.push_back(id);
    if (!takeFor(id)) {
      take_.emplace_back(id, std::vector<TapeEvent>{});
      spans_[id].begin = pos;  // new in this take: from here
    }
    spans_[id].end = 1e300;  // marked again: on to the end (from where it first joined)
  } else if (!on && std::ranges::contains(recTracks_, id)) {
    std::erase(recTracks_, id);
    spans_[id].end = pos;
  }
}

void Tape::releaseLost(std::vector<TapeOut>& out) {
  if (sounding_.empty() && pedals_.empty()) return;
  const bool edited = std::exchange(lostChecked_, version_) != version_;
  // The last event for which `about` holds, up to where the tape has played.
  const auto lastOf = [&](const TapeTrack& t, const auto& about) -> const Message* {
    for (auto it = std::ranges::upper_bound(t.events, played_, {}, &TapeEvent::time); it != t.events.begin();)
      if (about((--it)->msg)) return &it->msg;
    return nullptr;
  };
  const auto silent = [&](const std::string& id) {
    const auto* t = track(id);
    return !t || t->mute || (recording_ && std::ranges::contains(recTracks_, id));
  };
  std::erase_if(sounding_, [&](const Sounding& s) {
    bool lost = silent(s.track);
    if (!lost && edited) {
      const auto* m = lastOf(*track(s.track), [&](const Message& x) {
        return (x.isNoteOn() || x.isNoteOff()) && x.channel() == s.channel && x.note() == s.note;
      });
      lost = !m || !m->isNoteOn();
    }
    if (lost) out.push_back({s.track, Message::noteOff(s.channel, s.note)});
    return lost;
  });
  std::erase_if(pedals_, [&](const std::pair<std::string, int>& p) {
    bool lost = silent(p.first);
    if (!lost && edited) {
      const auto* m = lastOf(*track(p.first), [&](const Message& x) { return isPedal(x) && x.channel() == p.second; });
      lost = !m || m->value() < 64;
    }
    if (lost) out.push_back({p.first, Message::cc(p.second, 64, 0)});
    return lost;
  });
}

void Tape::playUpTo(double pos, std::vector<TapeOut>& out) {
  releaseLost(out);
  for (const auto& t : tracks_) {
    if (t.mute || t.audio) continue;
    if (recording_ && std::ranges::contains(recTracks_, t.id)) continue;  // being replaced
    if (fromHere_) chase(t, out);
    // Events in (played_, pos]; right after starting, also those exactly at played_.
    auto it = fromHere_ ? std::ranges::lower_bound(t.events, played_, {}, &TapeEvent::time)
                        : std::ranges::upper_bound(t.events, played_, {}, &TapeEvent::time);
    for (; it != t.events.end() && it->time <= pos; ++it) {
      const auto& m = it->msg;
      if (m.isNoteOn()) sounding_.push_back({t.id, m.channel(), m.note()});
      else if (m.isNoteOff())
        std::erase_if(sounding_, [&](const Sounding& s) { return s.track == t.id && s.channel == m.channel() && s.note == m.note(); });
      else if (isPedal(m)) {
        std::erase(pedals_, std::pair{t.id, m.channel()});
        if (m.value() >= 64) pedals_.emplace_back(t.id, m.channel());
      } else if (m.type() == Type::ControlChange && (m.controller() == 0 || m.controller() == 32)) {
        auto& b = banks_.try_emplace({t.id, m.channel()}, -1, -1).first->second;
        (m.controller() == 0 ? b.first : b.second) = m.value();
      } else if (m.type() == Type::PitchBend) {
        sentBend(t.id, m.channel(), m.pitchBend());
      } else if (m.type() == Type::ProgramChange) {
        const auto b = banks_.try_emplace({t.id, m.channel()}, -1, -1).first->second;
        programs_[{t.id, m.channel()}] = {b.first, b.second, m.program()};
      }
      out.push_back({t.id, m});
    }
  }
  played_ = pos;
  fromHere_ = false;
}

namespace {
// A controller's value with nothing played yet, for chasing back to: the wheels and pedals at
// rest, expression full. Others have no such value and are left as they are.
std::optional<int> restingValue(int controller) {
  switch (controller) {
    case 1: case 2: case 4: return 0;    // mod wheel, breath, foot
    case 11: return 127;                 // expression
    case 64: case 65: case 66: case 67: case 68: case 69: return 0;  // pedals
    default: return std::nullopt;
  }
}
}  // namespace

void Tape::chase(const TapeTrack& t, std::vector<TapeOut>& out) {
  // Each channel as it stands at played_: its program (with the bank before it), controllers,
  // bend and pressure. What the track uses later but hasn't yet goes back to rest.
  struct State {
    int msb = -1, lsb = -1;
    std::array<int, 3> program{-1, -1, -1};
    std::map<int, std::optional<int>> cc;  // every controller used: its value here, if set yet
    std::optional<std::optional<int>> bend, pressure;
    // Registered parameters (bend range, tuning ...): chosen with CC 98-101, then set with 6 and 38.
    std::array<int, 3> chosen{-1, -1, -1};                    // RPN 0 or NRPN 1, MSB, LSB
    std::map<std::array<int, 3>, std::pair<int, int>> params;  // their values (CC 6, 38), -1: not set
    [[nodiscard]] bool hasChosen() const { return chosen[1] >= 0 && chosen[2] >= 0 && !(chosen[1] == 127 && chosen[2] == 127); }
  };
  std::map<int, State> chans;
  for (const auto& e : t.events) {
    const auto& m = e.msg;
    const bool before = e.time < played_;
    auto& s = chans[m.channel()];
    switch (m.type()) {
      case Type::ControlChange:
        if (m.controller() == 0 || m.controller() == 32) {
          if (before) (m.controller() == 0 ? s.msb : s.lsb) = m.value();
        } else if (m.controller() >= 98 && m.controller() <= 101) {
          if (!before) break;
          const int kind = m.controller() >= 100 ? 0 : 1;
          if (s.chosen[0] != kind) s.chosen = {kind, -1, -1};
          s.chosen[m.controller() % 2 ? 1 : 2] = m.value();
        } else if ((m.controller() == 6 || m.controller() == 38) && s.hasChosen()) {
          if (!before) break;
          auto& v = s.params.try_emplace(s.chosen, -1, -1).first->second;
          (m.controller() == 6 ? v.first : v.second) = m.value();
        } else if (m.controller() == 96 || m.controller() == 97 || m.controller() >= 120) {
          break;  // steps and channel mode messages: things that happen, not a state
        } else {
          auto& v = s.cc[m.controller()];
          if (before) v = m.value();
        }
        break;
      case Type::ProgramChange:
        if (before) s.program = {s.msb, s.lsb, m.program()};
        break;
      case Type::PitchBend:
        if (!s.bend) s.bend.emplace();
        if (before) *s.bend = m.pitchBend();
        break;
      case Type::ChannelAftertouch:
        if (!s.pressure) s.pressure.emplace();
        if (before) *s.pressure = m.data1();
        break;
      default: break;
    }
  }
  for (const auto& [ch, s] : chans) {
    const auto key = std::make_pair(t.id, ch);
    if (s.program[2] >= 0 && programs_[key] != s.program) {
      if (s.program[0] >= 0) out.push_back({t.id, Message::cc(ch, 0, s.program[0])});
      if (s.program[1] >= 0) out.push_back({t.id, Message::cc(ch, 32, s.program[1])});
      out.push_back({t.id, Message::programChange(ch, s.program[2])});
      programs_[key] = s.program;
    }
    auto choose = [&](const std::array<int, 3>& p) {
      out.push_back({t.id, Message::cc(ch, p[0] == 0 ? 101 : 99, p[1])});
      out.push_back({t.id, Message::cc(ch, p[0] == 0 ? 100 : 98, p[2])});
    };
    for (const auto& [param, value] : s.params) {
      choose(param);
      if (value.first >= 0) out.push_back({t.id, Message::cc(ch, 6, value.first)});
      if (value.second >= 0) out.push_back({t.id, Message::cc(ch, 38, value.second)});
    }
    if (s.chosen[1] >= 0 && s.chosen[2] >= 0) choose(s.chosen);  // what follows sets this one
    for (const auto& [cc, value] : s.cc) {
      const auto v = value ? value : restingValue(cc);
      if (!v) continue;
      out.push_back({t.id, Message::cc(ch, cc, *v)});
      if (cc == 64) {
        std::erase(pedals_, std::pair{t.id, ch});
        if (*v >= 64) pedals_.emplace_back(t.id, ch);
      }
    }
    if (s.bend) {
      out.push_back({t.id, Message::pitchBend(ch, s.bend->value_or(0))});
      sentBend(t.id, ch, s.bend->value_or(0));
    }
    if (s.pressure)
      out.push_back({t.id, Message{static_cast<std::uint8_t>(0xD0 | (ch - 1)), static_cast<std::uint8_t>(s.pressure->value_or(0))}});
  }
}

void Tape::tellClock(double now) {
  if (!audio_) return;
  // Moved since it was told: a jump, a start or a stop (a steady tape is where it says).
  const double pos = position(now);
  const double expected = toldPos_ + (toldPlaying_ ? now - toldWall_ : 0.0);
  if (playing_ == toldPlaying_ && std::abs(pos - expected) < 5e-4) return;
  toldPlaying_ = playing_;
  toldPos_ = pos;
  toldWall_ = now;
  audio_->clock(playing_, pos, now);
}

void Tape::advance(double now, std::vector<TapeOut>& out) {
  tellClock(now);
  if (!playing_) return;
  const double pos = position(now);
  // The loop: reaching the right marker from before it, back to the left one.
  if (looping() && played_ < markers_.right && pos >= markers_.right) {
    const double over = pos - markers_.right;  // keep the time the tape ran past it
    playUpTo(markers_.right - 1e-9, out);
    releaseAll(out);
    // The audio side goes round first, so the next take's audio starts at the left marker.
    auto goRound = [&] {
      if (!audio_) return;
      toldPlaying_ = true;
      toldPos_ = markers_.left;
      toldWall_ = now - over;
      audio_->clock(true, markers_.left, now - over);
    };
    goRound();
    if (recording_) {
      // This pass is a take; the next one starts at once, on the same tracks.
      auto tracks = recTracks_;
      auto audio = recAudio_;
      const double left = markers_.left;
      finishTake(now, markers_.right);
      if (markers_.left != left) goRound();  // the reel moved, for notes before 0:00, and the loop with it
      recTracks_ = std::move(tracks);
      recAudio_ = std::move(audio);
      startAudio(markers_.left);
      for (const auto& id : recTracks_) take_.emplace_back(id, std::vector<TapeEvent>{});
      takeStart_ = takePre_ = markers_.left;
      countEnd_ = 0;
      recording_ = true;
    }
    startPos_ = markers_.left;
    startWall_ = now - over;
    played_ = markers_.left;
    fromHere_ = true;
    playUpTo(position(now), out);
    return;
  }
  playUpTo(pos, out);
  tellClock(now);
  // The end of the tape: stop there (unless recording, which makes the tape longer, or
  // looping to a right marker beyond it).
  if (stopAtEnd_ && !recording_ && pos > length() + 0.5 && length() > 0 && !(looping() && pos < markers_.right)) {
    startPos_ = pos;
    playing_ = false;
    releaseAll(out);
  }
}

void Tape::releaseAll(std::vector<TapeOut>& out) {
  for (const auto& s : sounding_) out.push_back({s.track, Message::noteOff(s.channel, s.note)});
  for (const auto& [track, ch] : pedals_) out.push_back({track, Message::cc(ch, 64, 0)});
  // The wheel back at rest: what is played live next is in tune.
  for (const auto& [track, ch] : bent_) out.push_back({track, Message::pitchBend(ch, 0)});
  sounding_.clear();
  pedals_.clear();
  bent_.clear();
}

void Tape::sentBend(const std::string& track, int channel, int value) {
  std::erase(bent_, std::pair{track, channel});
  if (value != 0) bent_.emplace_back(track, channel);
}

std::vector<std::pair<double, double>> subtractSpan(const std::vector<std::pair<double, double>>& spans, double begin,
                                                    double end) {
  std::vector<std::pair<double, double>> out;
  for (const auto& [x, y] : spans) {
    if (end <= x || begin >= y) {
      out.emplace_back(x, y);
      continue;
    }
    if (begin > x) out.emplace_back(x, begin);
    if (end < y) out.emplace_back(end, y);
  }
  return out;
}

std::vector<PlayedNote> pairNotes(const std::vector<TapeEvent>& events, double heldUntil) {
  struct Open {
    double time;
    int velocity;
  };
  std::map<std::pair<int, int>, std::deque<Open>> open;  // channel, key
  std::vector<PlayedNote> out;
  for (const auto& e : events) {
    const auto& m = e.msg;
    if (m.isNoteOn()) open[{m.channel(), m.note()}].push_back({e.time, m.velocity()});
    else if (m.isNoteOff()) {
      auto it = open.find({m.channel(), m.note()});
      if (it == open.end() || it->second.empty()) continue;
      const auto o = it->second.front();
      it->second.pop_front();
      out.push_back({o.time, e.time, m.channel(), m.note(), o.velocity, m.velocity()});
    }
  }
  if (heldUntil >= 0)
    for (const auto& [k, q] : open)
      for (const auto& o : q) out.push_back({o.time, heldUntil, k.first, k.second, o.velocity, 64, true});
  std::ranges::stable_sort(out, {}, &PlayedNote::start);
  return out;
}

}  // namespace tormix::midi
