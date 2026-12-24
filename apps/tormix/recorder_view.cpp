// The recorder view (recorder_view.hpp): the tape as the view shows it, reels, the settings,
// tracks, the transport and following the deck. Drawing is in recorder_lanes.cpp,
// recorder_mixer.cpp, recorder_toolbar.cpp and recorder_export_window.cpp.
#include "recorder_view.hpp"
#include "note_events.hpp"

#include <algorithm>
#include <utility>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <map>

#include <nlohmann/json.hpp>

#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"
#include "key_bindings.hpp"
#include "recorder_view_parts.hpp"
#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

using namespace recorder_ui;

// ---------- the tape, as the view shows it ----------

void RecorderView::setDeck(midi::Deck* deck, std::filesystem::path reelsFolder) {
  deck_ = deck;
  reelsDir_ = std::move(reelsFolder);
}

std::string RecorderView::moveReels(const std::filesystem::path& to) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (to.empty()) return "No folder";
  if (reelsDir_.empty() || fs::equivalent(reelsDir_, to, ec)) {
    reelsDir_ = to;
    return {};
  }
  if (recording_ || exporting_.valid() || livePass_.active()) return "Not while recording or exporting";
  if (to.string().starts_with(reelsDir_.string() + "/")) return "Not into the folder the reels are in now";
  saveNow();
  // What there is to move: the reels' folders and the recorder's settings. Nothing moves when
  // a reel of the same name is there already.
  // Other folders stay: the user may have chosen one that holds more than reels.
  auto items = midi::listReels(reelsDir_);
  if (const auto open = reelFolder(); !open.empty() && fs::is_directory(open, ec) && !std::ranges::contains(items, open)) items.push_back(open);
  if (const auto settings = reelsDir_ / "recorder.json"; fs::exists(settings, ec)) items.push_back(settings);
  for (const auto& p : items)
    if (p.filename() != "recorder.json" && fs::exists(to / p.filename(), ec))
      return std::format("{} already holds a reel named \"{}\"", to.string(), p.filename().string());
  fs::create_directories(to, ec);
  if (!fs::is_directory(to, ec)) return std::format("Cannot make the folder {}", to.string());
  // To another disk: copied, and the original removed only once the copy is whole.
  auto move = [](const fs::path& from, const fs::path& dest) {
    std::error_code e, ignored;
    fs::rename(from, dest, e);
    if (!e) return e;
    e.clear();
    fs::copy(from, dest, fs::copy_options::recursive, e);
    fs::remove_all(e ? dest : from, ignored);
    return e;
  };
  for (std::size_t i = 0; i < items.size(); ++i) {
    const auto dest = to / items[i].filename();
    if (items[i].filename() == "recorder.json" && fs::exists(dest, ec)) continue;  // the one there wins
    const auto failed = move(items[i], dest);
    if (!failed) continue;
    // All or nothing: those moved go back, as the reels stay in the folder they were in.
    std::string left;
    for (std::size_t k = 0; k < i; ++k)
      if (const auto there = to / items[k].filename(); !fs::exists(items[k], ec) && move(there, items[k]))
        left += (left.empty() ? "" : ", ") + items[k].filename().string();
    return std::format("Cannot move {}: {}. The reels stay in {}{}", items[i].filename().string(), failed.message(), reelsDir_.string(),
                       left.empty() ? "" : std::format(", but these are in {} now: {}", to.string(), left));
  }
  const auto old = reelsDir_;
  reelsDir_ = to;
  fs::remove(old, ec);  // only when empty
  return {};
}

void RecorderView::setMidiTracks(const std::vector<MidiTrackRef>& refs) {
  if (refs == refs_) return;
  refs_ = refs;
  relane_ = true;
  if (!deck_) return;
  // Every MIDI track of the rig is on the tape (the MIDI view decides which exist).
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    for (const auto& r : refs_)
      if (!tape.track(r.id)) tape.ensure(r.id);
  });
}

void RecorderView::followLive() {
  // The meters while recording, as a waveform at the playhead. A loop going round starts again.
  const auto at = static_cast<std::ptrdiff_t>(std::lround((playhead_ - liveStart_) * kPeakRate));
  for (const auto& id : recAudio_) {
    auto& w = live_[id];
    if (at < static_cast<std::ptrdiff_t>(w.size()) - 50) w.clear();
    const float level = meters_.contains(id) ? meters_[id] : 0.0f;
    while (static_cast<std::ptrdiff_t>(w.size()) < at) w.push_back(level);
  }
}

void RecorderView::rebuildLanes() {
  // The lanes: the rig's MIDI tracks in its order, then the audio tracks; hidden ones out.
  std::vector<Track> lanes;
  hiddenCount_ = 0;
  auto fromTape = [&](const midi::TapeTrack& tt, Track& t) {
    t.record = tt.record;
    t.mute = tt.mute;
    t.controlLane = tt.controlLane;
    t.hidden = tt.hidden;
    t.volumeDb = tt.volumeDb;
    t.pan = tt.pan;
    // Notes from the tape's messages: each Note On to its Note Off.
    t.notes.clear();
    // While recording, the tape up to where the take starts, then the take so far.
    std::vector<midi::TapeEvent> merged;
    const std::vector<midi::TapeEvent>* events = &tt.events;
    for (const auto& [id, ev] : take_)
      if (id == tt.id) {
        for (const auto& e : tt.events)
          if (e.time < takeStart_) merged.push_back(e);
        merged.insert(merged.end(), ev.begin(), ev.end());
        events = &merged;
      }
    // A note still held (while recording) lasts up to where the tape is.
    for (const auto& n : midi::pairNotes(*events, std::max(0.0, playhead_)))
      t.notes.push_back({n.start, n.held ? std::max(0.05, n.end - n.start) : n.end - n.start, n.key, n.velocity});
    // The control data: everything but notes; what it holds, and what the lane shows (the
    // first it holds when the chosen kind isn't there).
    t.controls.clear();
    for (const auto& e : *events) {
      const auto ty = e.msg.type();
      if (ty == midi::Type::ControlChange || ty == midi::Type::ProgramChange || ty == midi::Type::PitchBend ||
          ty == midi::Type::ChannelAftertouch)
        t.controls.push_back(e);
    }
    t.kinds = midi::controlKinds(t.controls);
    t.controlShow = tt.controlShow;
    if (!t.kinds.empty() && !std::ranges::contains(t.kinds, t.controlShow)) t.controlShow = t.kinds.front();
    // Each take with its own notes (for its row when the takes are shown).
    t.takes.clear();
    for (const auto& k : tt.takes) {
      Track::Box box{k.id, k.begin, k.end, k.pre, k.begin, k.end, {}};
      std::map<std::pair<int, int>, std::pair<double, int>> on;
      for (const auto& e : k.events) {
        if (e.msg.isNoteOn()) on[{e.msg.channel(), e.msg.note()}] = {e.time, e.msg.velocity()};
        else if (e.msg.isNoteOff())
          if (auto it = on.find({e.msg.channel(), e.msg.note()}); it != on.end()) {
            box.notes.push_back({it->second.first, e.time - it->second.first, e.msg.note(), it->second.second});
            on.erase(it);
          }
      }
      for (const auto& n : box.notes) box.from = std::min(box.from, n.start), box.to = std::max(box.to, n.start + n.length);
      if (!k.file.empty()) {  // audio: all of its file, also what trimming hides
        box.file = k.file;
        box.fileStart = k.fileStart;
        const auto* p = audio.peaks ? audio.peaks(k.file) : nullptr;
        box.from = std::min(box.begin, k.fileStart);
        box.to = p ? std::max(box.end, k.fileStart + static_cast<double>(p->size()) / kPeakRate) : box.end;
      }
      box.clip = k.clip;
      box.lane = k.lane;
      t.takes.push_back(std::move(box));
    }
    // The clips (all their takes together) and how many take lanes the track shows.
    t.clips.clear();
    t.lanes = 1;
    for (const auto& k : t.takes) {
      t.lanes = std::max(t.lanes, k.lane);
      auto c = std::ranges::find(t.clips, k.clip, &Track::Clip::id);
      if (c == t.clips.end()) t.clips.push_back({k.clip, k.begin, k.end});
      else c->begin = std::min(c->begin, k.begin), c->end = std::max(c->end, k.end);
    }
    if (tt.audio) {
      t.peaks = audioPeaks(tt);
      t.pieces = midi::audioPieces(tt);
    }
    t.lowPitch = 127;
    t.highPitch = 0;
    bool any = !t.notes.empty();
    auto range = [&](const Note& n) {
      t.lowPitch = std::min(t.lowPitch, n.pitch);
      t.highPitch = std::max(t.highPitch, n.pitch);
    };
    for (const auto& n : t.notes) range(n);
    for (const auto& k : t.takes)  // what trimming hides keeps its place too
      for (const auto& n : k.notes) range(n), any = true;
    if (!any) t.lowPitch = 48, t.highPitch = 72;
    else if (t.highPitch - t.lowPitch < 11) {  // at least an octave
      t.lowPitch = std::max(0, (t.lowPitch + t.highPitch) / 2 - 6);
      t.highPitch = t.lowPitch + 11;
    }
  };
  for (const auto& r : refs_) {
    const auto it = std::ranges::find(tape_, r.id, &midi::TapeTrack::id);
    if (it == tape_.end()) continue;
    if (it->hidden) {
      ++hiddenCount_;
      continue;
    }
    Track t;
    t.id = r.id;
    t.name = r.name;
    t.source = r.output.empty() ? std::string("no output") : r.output;
    t.noOutput = r.output.empty();
    t.symbol = r.kind;
    t.sound = r.sound;
    t.instrument = r.instrument;
    t.color = r.color;
    fromTape(*it, t);
    lanes.push_back(std::move(t));
  }
  for (const auto& tt : tape_) {
    if (!tt.audio) continue;
    Track t;
    t.kind = Track::Kind::Audio;
    t.id = tt.id;
    t.name = tt.name;
    t.source = tt.source;
    fromTape(tt, t);
    lanes.push_back(std::move(t));
  }
  tracks_ = std::move(lanes);
}

RecorderView::Track* RecorderView::selectedTrack() {
  if (!std::ranges::contains(tracks_, selected_, &Track::id) && !tracks_.empty()) selected_ = tracks_.front().id;
  auto it = std::ranges::find(tracks_, selected_, &Track::id);
  return it == tracks_.end() ? nullptr : &*it;
}

std::string RecorderView::nameOf(const std::string& id) const {
  if (const auto it = std::ranges::find(refs_, id, &MidiTrackRef::id); it != refs_.end()) return it->name;
  if (const auto it = std::ranges::find(tape_, id, &midi::TapeTrack::id); it != tape_.end() && !it->name.empty()) return it->name;
  return id;
}

std::vector<std::pair<std::string, std::string>> RecorderView::recordedMidiTracks() const {
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto& tt : tape_)
    if (!tt.audio && (!tt.events.empty() || !tt.takes.empty())) out.emplace_back(tt.id, nameOf(tt.id));
  return out;
}

// ---------- reels ----------

void RecorderView::loadLatestReel() {
  if (!deck_ || reelsDir_.empty()) return;
  const auto reels = midi::listReels(reelsDir_);
  if (reels.empty()) {
    reelName_ = "Reel 1";
    return;
  }
  openReel(reels.front());
}

namespace {
constexpr std::string_view kStaysOpen = ". The reel stays open: its last takes aren't saved";
}  // namespace

bool RecorderView::stopAndSave() {
  if (!deck_) return true;
  // A take being recorded ends here and is saved with this reel, before another replaces it.
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.pause(now, out); });
  const bool open = !reelsDir_.empty() && !reelName_.empty();  // none yet at start
  const bool saved = saveNow() || !open;
  if (links.saved) links.saved(reelFolder());  // its sounds as they are now, before another reel replaces them
  return saved;
}

void RecorderView::forgetReel() {
  ++reelsOpened_;
  selTrack_.clear();
  selTake_ = selClip_ = 0;
  lastSeenTake_ = {};
  segments_.clear();
  segAnchor_ = -1;
  drag_.reset();
  segDrag_.reset();
  controlSel_.reset();
  controlPoint_.reset();
  controlDragging_ = false;
  menuTrack_.clear();
  removeAsk_.clear();
}

void RecorderView::openReel(const std::filesystem::path& dir) {
  if (!deck_) return;
  if (!stopAndSave()) {
    status_ += kStaysOpen;
    return;
  }
  auto reel = midi::loadReel(dir);
  if (!reel) {
    status_ = reel.error();
    return;
  }
  if (!reel->problems.empty()) {
    status_ = std::format("{}: {}", reel->name, reel->problems.front());
    if (reel->problems.size() > 1) status_ += std::format(" (and {} more)", reel->problems.size() - 1);
  }
  reelName_ = reel->name;
  forgetReel();
  deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
    tape.pause(now, out);
    tape.locate(0, now, out);
    tape.setTracks(std::move(reel->tracks));
    tape.setMarkers(reel->markers);
    tape.setTempo(reel->tempo);
    tape.setMasterDb(reel->masterDb);
    for (const auto& r : refs_)
      if (!tape.track(r.id)) tape.ensure(r.id);
    savedVersion_ = tape.version();
  });
  scroll_ = 0;
  // Its performance, scene and tracks come back with it (at start too).
  if (links.opened) links.opened(dir);
}

void RecorderView::newReel() {
  if (!deck_) return;
  if (!stopAndSave()) {
    status_ += kStaysOpen;
    return;
  }
  std::string name;
  for (int i = 1;; ++i) {
    name = std::format("Reel {}", i);
    if (!std::filesystem::exists(reelsDir_ / name)) break;
  }
  reelName_ = name;
  forgetReel();
  deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
    tape.pause(now, out);
    tape.locate(0, now, out);
    // A new reel keeps which tracks are on it and marked, without what they hold.
    auto tracks = tape.tracks();
    for (auto& t : tracks) {
      t.events.clear();
      t.takes.clear();
    }
    tape.setTracks(std::move(tracks));
    tape.setMarkers({});
    tape.setMasterDb(0);
    tape.setTempo({});
    savedVersion_ = tape.version();  // its folder comes with the first thing done on it
  });
  scroll_ = 0;
}

bool RecorderView::saveNow() {
  if (!deck_ || reelsDir_.empty() || reelName_.empty()) return false;
  std::vector<midi::TapeTrack> tracks;
  midi::TapeMarkers markers;
  midi::TapeTempo tempo;
  double master = 0;
  std::uint64_t version = 0;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    version = tape.version();
    if (version != savedVersion_) tracks = tape.tracks(), markers = tape.markers(), master = tape.masterDb(), tempo = tape.tempo();
  });
  if (version == savedVersion_) return true;
  // Nothing recorded on a reel that has never been saved: no folder yet.
  const bool anything = std::ranges::any_of(tracks, [](const midi::TapeTrack& t) { return !t.events.empty() || t.audio; });
  if (!anything && !std::filesystem::exists(reelsDir_ / reelName_)) {
    savedVersion_ = version;
    return true;
  }
  if (auto r = midi::saveReel(reelsDir_ / reelName_, tracks, [&](const std::string& id) { return nameOf(id); }, markers, master, tempo);
      !r) {
    status_ = r.error();  // not saved: tried again at the next change
    return false;
  }
  savedVersion_ = version;
  return true;
}

void RecorderView::saveByHand() {
  if (!deck_ || reelsDir_.empty() || reelName_.empty()) return;
  if (!saveNow()) return;
  std::error_code ec;
  if (!std::filesystem::exists(reelFolder(), ec)) {
    status_ = "Nothing to save yet: the reel is empty";
    return;
  }
  if (links.saved) links.saved(reelFolder());
  status_ = std::format("Reel saved: {} (with the tracks, sounds and mix as they are now)", reelName_);
}

void RecorderView::loadSettings() {
  // The recorder's own settings, next to the reels: pre-roll and ARMED's seconds.
  std::ifstream f(reelsDir_ / "recorder.json");
  const auto j = nlohmann::json::parse(f, nullptr, false);
  if (j.is_object()) {
    preRoll_ = std::clamp(platform::jsonValue(j, "preRoll", platform::jsonValue(j, "countIn", 0.0)), 0.0, 16.0);
    preRollBars_ = std::clamp(platform::jsonValue(j, "preRollBars", 0), 0, 2);
    armedSeconds_ = std::clamp(platform::jsonValue(j, "armedSeconds", 15.0), 5.0, 600.0);
    overdub_ = platform::jsonValue(j, "overdub", false);
    lower_ = platform::jsonValue(j, "lower", std::string()) == "mixer" ? Lower::Mixer : Lower::Sound;
    editorHeight_ = std::clamp(platform::jsonValue(j, "lowerHeight", 340.0f), 140.0f, 4000.0f);
    stripOpen_ = platform::jsonValue(j, "stripOpen", true);
    stripControl_.reset();
    if (const auto sc = j.find("strip"); sc != j.end() && sc->is_object()) {
      midi::ControlKind k;
      const auto ty = platform::jsonValue(*sc, "type", std::string());
      using CT = midi::ControlKind::Type;
      k.type = ty == "bend" ? CT::PitchBend : ty == "pressure" ? CT::Pressure : ty == "program" ? CT::Program : CT::Controller;
      k.number = std::clamp(platform::jsonValue(*sc, "number", 1), 0, 127);
      stripControl_ = k;
    }
    if (const auto e = j.find("takeLanes"); e != j.end() && e->is_array())
      for (const auto& id : *e)
        if (id.is_string()) expanded_.insert(id.get<std::string>());
    exportDir_ = platform::jsonValue(j, "exportDir", std::string());
    if (const auto e = j.find("export"); e != j.end() && e->is_object()) {
      const int fmt = platform::jsonValue(*e, "format", 0);
      if (fmt >= 0 && fmt <= static_cast<int>(audio::Format::Ogg)) encoding_.format = static_cast<audio::Format>(fmt);
      encoding_.mp3Kbps = platform::jsonValue(*e, "mp3Kbps", 320);
      encoding_.oggQuality = platform::jsonValue(*e, "oggQuality", 8.0f);
      const int loud = platform::jsonValue(*e, "loudness", 0);
      if (loud >= 0 && loud <= static_cast<int>(Loudness::Own)) loudness_ = static_cast<Loudness>(loud);
      ownLufs_ = std::clamp(platform::jsonValue(*e, "ownLufs", -12.0), kLufsMin, kLufsMax);
      lastLufs_ = loudness_ == Loudness::Streaming ? -14.0 : loudness_ == Loudness::AppleMusic ? -16.0 : ownLufs_;
    }
  }
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tape.setPreRoll(preRoll_);
    tape.setArmedSeconds(armedSeconds_);
    tape.setOverdub(overdub_);
  });
}

void RecorderView::saveSettings() {
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tape.setPreRoll(preRoll_);
    tape.setArmedSeconds(armedSeconds_);
    tape.setOverdub(overdub_);
  });
  nlohmann::ordered_json j{{"preRoll", preRoll_},
                           {"overdub", overdub_},
                           {"preRollBars", preRollBars_},
                           {"armedSeconds", armedSeconds_},
                           {"lower", lower_ == Lower::Mixer ? "mixer" : "sound"},
                           {"lowerHeight", editorHeight_},
                           {"stripOpen", stripOpen_},
                           {"takeLanes", expanded_},
                           {"exportDir", exportDir_.string()}};
  if (stripControl_) {
    using CT = midi::ControlKind::Type;
    const auto ty = stripControl_->type;
    j["strip"] = {{"type", ty == CT::PitchBend ? "bend" : ty == CT::Pressure ? "pressure" : ty == CT::Program ? "program" : "cc"},
                  {"number", stripControl_->number}};
  }
  j["export"] = {{"format", static_cast<int>(encoding_.format)},
                 {"mp3Kbps", encoding_.mp3Kbps},
                 {"oggQuality", encoding_.oggQuality},
                 {"loudness", static_cast<int>(loudness_)},
                 {"ownLufs", ownLufs_}};
  constexpr std::string_view kNotSaved = "Recorder settings not saved: ";
  if (auto r = platform::writeFileAtomic(reelsDir_ / "recorder.json", platform::jsonText(j) + '\n'); !r)
    status_ = std::format("{}{}", kNotSaved, r.error());
  else if (status_.starts_with(kNotSaved))
    status_.clear();  // saved again: the old failure no longer holds
}

// ---------- tracks ----------

bool RecorderView::recordMarked(const std::string& id) const {
  const auto it = std::ranges::find(tape_, id, &midi::TapeTrack::id);
  return it != tape_.end() && it->record;
}

void RecorderView::toggleRecordMark(const std::string& id) {
  if (!deck_) return;
  // Through the tape: while recording, a track joins or leaves the take from here.
  deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>&) {
    if (const auto* t = tape.track(id)) tape.setRecord(id, !t->record, now);
  });
  sync();  // show it this frame
}

void RecorderView::editTrack(const std::string& id, const std::function<void(midi::TapeTrack&)>& f) {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    if (auto* t = tape.track(id)) {
      f(*t);
      tape.touch();
    }
  });
  sync();  // show it this frame
}

std::string RecorderView::info() const {
  if (lower_ == Lower::Mixer) return std::format("Mixer: {} track{}", tracks_.size(), tracks_.size() == 1 ? "" : "s");
  const auto it = std::ranges::find(tracks_, selected_, &Track::id);
  if (it == tracks_.end()) return {};
  if (it->kind == Track::Kind::Midi) return std::format("{}  ·  {} notes", it->name, it->notes.size());
  return std::format("{}  ·  waveform  ·  {} recorded", it->name, clock(recordedSeconds(*it), false));
}

std::vector<RecorderView::SurfaceTrack> RecorderView::surfaceTracks() const {
  std::vector<SurfaceTrack> out;
  for (const auto& t : tracks_) {
    SurfaceTrack s{t.id, t.name, t.source, t.kind == Track::Kind::Audio, t.color, t.mute, t.record, t.id == selected_, t.volumeDb, t.pan};
    if (!s.color) {
      const ImU32 k = s.audio ? theme::kKindAnalog : theme::kTrackDefault;  // ImGui colours are ABGR
      s.color = ((k & 0xFF) << 16) | (k & 0xFF00) | ((k >> 16) & 0xFF);
    }
    out.push_back(std::move(s));
  }
  return out;
}

void RecorderView::setVolume(const std::string& id, double db) {
  editTrack(id, [db](midi::TapeTrack& x) { x.volumeDb = std::clamp(db, -60.0, 6.0); });
}

void RecorderView::setPan(const std::string& id, double pan) {
  editTrack(id, [pan](midi::TapeTrack& x) { x.pan = std::abs(pan) < 0.005 ? 0.0 : std::clamp(pan, -1.0, 1.0); });
}

void RecorderView::toggleMute(const std::string& id) {
  editTrack(id, [](midi::TapeTrack& x) { x.mute = !x.mute; });
}

bool RecorderView::onTape(const std::string& id) const { return std::ranges::contains(tape_, id, &midi::TapeTrack::id); }

double RecorderView::recordedSeconds(const Track& t) {
  double end = 0;
  for (const auto& n : t.notes) end = std::max(end, n.start + n.length);
  return std::max(end, static_cast<double>(t.peaks.size()) / kPeakRate);
}

bool RecorderView::hasRecording(const std::string& id) const {
  const auto it = std::ranges::find(tape_, id, &midi::TapeTrack::id);
  // MIDI tracks hold events; audio tracks hold only takes (their WAV files).
  return it != tape_.end() && (!it->events.empty() || !it->takes.empty());
}

void RecorderView::addAudio(const std::string& id, const std::string& name, const std::string& source) {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    if (tape.track(id)) return;
    auto& t = tape.ensure(id);
    t.audio = true;
    t.name = name;
    t.source = source;
    tape.touch();
  });
  sync();
}

void RecorderView::removeTrack(const std::string& id) {
  if (!deck_) return;
  bool busy = false;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    const auto* t = tape.track(id);
    if (!t || !t->audio) return;
    busy = tape.recording() && t->record;  // its take is being written
    if (!busy) tape.remove(id);
  });
  if (busy) {
    status_ = "It's recording: stop first, then remove it";
    return;
  }
  if (selected_ == id) selected_.clear();
  sync();
}

void RecorderView::renameAudio(const std::string& id, const std::string& name) {
  const auto it = std::ranges::find(tape_, id, &midi::TapeTrack::id);
  if (it == tape_.end() || it->name == name) return;
  editTrack(id, [&](midi::TapeTrack& t) { t.name = name; });
}

// ---------- transport ----------

void RecorderView::playStop() {
  if (!deck_) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
    if (tape.playing()) tape.pause(now, out);
    else tape.play(now);
  });
  sync();
}

void RecorderView::stop() {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
    if (tape.playing()) tape.pause(now, out);
    else tape.locate(0, now, out);
  });
  if (!playing_) scroll_ = 0;
  sync();
}

void RecorderView::record() {
  if (!deck_ || livePass_.active()) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.record(now, out); });
  sync();
  if (recording_ && !armed_ && std::ranges::none_of(tape_, &midi::TapeTrack::record))
    status_ = "Recording, but no track is marked: click a track's red dot to record on it from there";
}

void RecorderView::punch() {
  if (recording_) punchOut();
  else punchIn();
}

void RecorderView::punchIn() {
  if (!deck_ || livePass_.active()) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.punchIn(now, out); });
  sync();
  if (recording_ && !armed_ && std::ranges::none_of(tape_, &midi::TapeTrack::record))
    status_ = "Recording, but no track is marked: click a track's red dot to record on it from there";
}

void RecorderView::punchOut() {
  if (!deck_) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.punchOut(now, out); });
  sync();
}

void RecorderView::toggleArmed() {
  if (!deck_) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>&) { tape.setArmed(!tape.armed(), now); });
  sync();
}

void RecorderView::home() {
  locate(0);
  scroll_ = 0;
}

void RecorderView::locate(double t) {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.locate(t, now, out); });
  sync();
}

void RecorderView::wind(double seconds) { locate(std::clamp(playhead_ + seconds, 0.0, std::max(length_, playhead_))); }

void RecorderView::windStep(int dir) {
  if (!tempo_.bars) return wind(5.0 * dir);
  // In bars: to the next bar, or back to this bar's start (from its start: the one before).
  const double at = std::max(0.0, playhead_);
  const int bar = tempo_.barBeat(at).first;
  const int to = dir > 0 ? bar + 1 : (at - tempo_.timeOfBar(bar) > 0.05 ? bar : bar - 1);
  locate(std::max(0.0, tempo_.timeOfBar(std::max(1, to))));
}

void RecorderView::windTo(int dir, WindTo to) {
  if (to == WindTo::Step) return windStep(dir);
  const double at = std::max(0.0, playhead_);
  if (to == WindTo::End) return locate(dir < 0 ? 0.0 : songEnd_);
  // Markers: the left and right markers, tempo changes; going back, the start counts as one.
  std::vector<double> marks;
  if (markers_.left > 0 || markers_.range()) marks.push_back(markers_.left);
  if (markers_.range()) marks.push_back(markers_.right);
  for (const auto& s : tempo_.sections())
    if (s.start > 0) marks.push_back(s.start);
  std::ranges::sort(marks);
  constexpr double kNear = 0.02;  // on a marker: the next one
  if (dir < 0) {
    double before = 0;
    for (double m : marks)
      if (m < at - kNear) before = m;
    return locate(before);
  }
  for (double m : marks)
    if (m > at + kNear) return locate(m);
  // Past the last one: stays.
}

void RecorderView::windPress(int dir, WindTo to, bool keys) {
  windTo(dir, to);
  windDir_ = dir;
  windHow_ = to;
  windKeys_ = keys;
  windSince_ = ImGui::GetTime();
  windNext_ = windSince_ + 0.5;  // the first repeat, as a held key
}

void RecorderView::windRepeat() {
  if (windDir_ == 0) return;
  if (windKeys_) {  // the key let go (any key still down keeps it going)
    bool down = false;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END && !down; ++k) {
      const auto key = static_cast<ImGuiKey>(k);
      // Keyboard keys only (gamepad and mouse come after), not the modifiers (still held after the key).
      if (k >= ImGuiKey_GamepadStart || (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper)) continue;
      down = ImGui::IsKeyDown(key);
    }
    if (!down) return windRelease();
  }
  const double now = ImGui::GetTime();
  if (now < windNext_) return;
  windTo(windDir_, windHow_);
  // 2 a second, rising to 10 a second over 2 s of repeating.
  const double rate = 2.0 + 8.0 * std::clamp((now - windSince_ - 0.5) / 2.0, 0.0, 1.0);
  windNext_ = now + 1.0 / rate;
}

void RecorderView::jog(int clicks, bool fine) {
  if (!tempo_.bars) return wind(clicks * (fine ? 0.05 : 0.5));
  // In bars: from grid point to grid point, a beat a click (Shift: a 16th).
  const auto mark = tempo_.at(std::max(0.0, playhead_));
  const double step = fine ? 1.0 / std::max(1, 16 / mark.unit) : 1.0;
  const double q = tempo_.beatAt(std::max(0.0, playhead_)) / step;
  const double to = (clicks > 0 ? std::floor(q + 1e-6) + clicks : std::ceil(q - 1e-6) + clicks) * step;
  locate(std::max(0.0, tempo_.timeOfBeat(to)));
}

void RecorderView::toggleBars() {
  auto t = tempo_;
  t.bars = !t.bars;
  setTempo(t);
  status_ = t.bars ? "Bars: the counter, jog wheel and winding go by bars and beats" : "Free: the counter, jog wheel and winding go by seconds";
}

void RecorderView::setLeft(std::optional<double> at) {
  if (!deck_) return;
  const double t = at.value_or(playhead_);
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { tape.setLeft(t); });
  status_ = std::format("Left marker at {}", clock(t));
  sync();
}

void RecorderView::setRight(std::optional<double> at) {
  if (!deck_) return;
  const double t = at.value_or(playhead_);
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { tape.setRight(t); });
  status_ = std::format("Right marker at {}", clock(t));
  sync();
}

void RecorderView::toggleLoop() {
  if (!deck_) return;
  bool on = false, range = false;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tape.setLoop(!tape.markers().loop);
    on = tape.markers().loop;
    range = tape.markers().range();
  });
  status_ = !on ? "Loop off" : range ? "Loop on: play and record go round between the markers"
                                     : "Loop on, but no range yet: set the left (I) and right (O) markers";
  sync();
}

void RecorderView::gotoLeft() { locate(markers_.left); }
void RecorderView::gotoRight() {
  if (markers_.range()) locate(markers_.right);
}

void RecorderView::undo() {
  if (!deck_) return;
  const bool done = deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { return tape.undo(now, out); });
  status_ = done ? "The last take is undone" : "Nothing to undo";
  sync();
}

void RecorderView::redo() {
  if (!deck_) return;
  const bool done = deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { return tape.redo(now, out); });
  status_ = done ? "Done again" : "Nothing to redo";
  sync();
}

void RecorderView::editTape(const std::function<bool(midi::Tape&)>& f) {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { (void)f(tape); });
  sync();
}

void RecorderView::findNotesMenu(const Track& t, const Track::Box& take) {
  const bool ready = !noteSearch_ && !recording_ && !take.file.empty() && audio.sound && audio.sound(take.file) &&
                     std::ranges::any_of(tracks_, [](const Track& o) { return o.kind == Track::Kind::Midi; });
  const bool open = ImGui::BeginMenu("Find its notes", ready);
  if (!open && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", noteSearch_ ? "Still finding the notes of another take"
                            : !ready    ? "Needs a loaded take and a MIDI track to put the notes on, and no recording going on"
                                        : "The notes played in this take, as a new take on a MIDI track");
  if (!open) return;
  auto tracks = [&](const char* label, const char* tip, audio::Voices voices, bool bend = false) {
    const bool shown = ImGui::BeginMenu(label);
    if (!shown && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    if (!shown) return;
    ImGui::TextDisabled("Onto");
    for (const auto& o : tracks_) {
      if (o.kind != Track::Kind::Midi) continue;
      ImGui::PushID(o.id.c_str());
      if (ImGui::MenuItem(o.name.c_str())) findNotes(t, take, voices, bend, o.id);
      ImGui::PopID();
    }
    ImGui::EndMenu();
  };
  tracks("One at a time", "Voice, bass, a lead: never two notes at once", audio::Voices::One);
  tracks("One at a time, with pitch bend", "Slides and vibrato too, for an instrument that bends 2 semitones (most do)", audio::Voices::One, true);
  tracks("Chords", "Piano, guitar, keys", audio::Voices::Many);
  ImGui::EndMenu();
}

void RecorderView::findNotes(const Track& t, const Track::Box& take, audio::Voices voices, bool bend, const std::string& to) {
  auto sound = audio.sound ? audio.sound(take.file) : nullptr;
  if (!sound || noteSearch_) return;
  noteSearch_ = std::make_unique<NoteSearch>();
  noteSearch_->from = t.name;
  noteSearch_->to = to;
  noteSearch_->bend = bend;
  noteSearch_->reel = reelsOpened_;
  noteSearch_->track = t.id;
  noteSearch_->take = take.id;
  noteSearch_->start = take.begin - take.fileStart;
  noteSearch_->length = take.end - take.begin;
  noteSearch_->notes = std::async(std::launch::async, [sound = std::move(sound), voices, from = take.begin - take.fileStart,
                                                       until = take.end - take.fileStart, stop = noteSearch_->stop.get_token()] {
    auto notes = audio::findNotes(*sound, voices, from, until, stop);
    for (auto& n : notes) {  // from the take's start
      n.start -= from, n.end -= from;
      for (auto& b : n.bend) b.time -= from;
    }
    return notes;
  });
  status_ = std::format("Finding the notes in {}...", t.name);
}

void RecorderView::updateNoteSearch() {
  if (!noteSearch_) return;
  if (noteSearch_->reel != reelsOpened_) noteSearch_->stop.request_stop();
  if (recording_ || noteSearch_->notes.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;  // a take being recorded first
  const auto search = std::move(noteSearch_);
  const auto notes = search->notes.get();
  if (search->reel != reelsOpened_) return;
  if (notes.empty()) {
    status_ = std::format("No notes found in {}", search->from);
    return;
  }
  midi::TapeCopied::Piece piece{.track = 0, .lane = 1, .from = 0, .to = search->length,
                                .events = noteEvents(notes, midiSide.channel ? midiSide.channel(search->to) : 1, search->bend, search->length)};
  bool done = false, gone = false;
  editTape([&](midi::Tape& tape) {  // where the take is now: it may have been moved meanwhile
    const auto* from = tape.track(search->track);
    const auto take = from ? std::ranges::find(from->takes, search->take, &midi::TapeTake::id) : decltype(from->takes.begin()){};
    gone = !from || take == from->takes.end();
    return done = !gone && tape.paste({{std::move(piece)}}, {search->to}, take->fileStart + search->start);
  });
  if (gone) status_ = std::format("The notes of {} have nowhere to go: the take is gone", search->from);
  else status_ = done ? std::format("{} notes from {} on {}", notes.size(), search->from, nameOf(search->to))
                 : std::format("The notes of {} have nowhere to go: their MIDI track is gone", search->from);
}

void RecorderView::cutAtPlayhead() {
  const double at = playhead_;
  if (!selTrack_.empty() && selTake_) {
    bool done = false;
    editTape([&](midi::Tape& t) { return done = t.cutTake(selTrack_, selTake_, at); });
    if (done) return;
  }
  bool any = false;
  editTape([&](midi::Tape& t) { return any = t.cutAll(at); });
  if (!any) status_ = "No take under the playhead to cut";
}

void RecorderView::deleteSelected() {
  if (controlSel_) {  // a range on a control lane
    deleteControlRange();
    return;
  }
  if (anySegmentSelected()) {  // the notes in the segments; takes clicked: the takes
    if (std::ranges::all_of(segments_, [](const Segment& s) { return !s.selected || s.take; })) {
      std::vector<std::pair<std::string, int>> takes;
      for (const auto& s : segments_)
        if (s.selected) takes.emplace_back(s.track, s.take);
      editTape([&](midi::Tape& t) { return t.deleteTakes(takes); });
      segments_.clear();
      selTake_ = 0;
      status_ = takes.size() > 1 ? std::format("Deleted {} takes", takes.size()) : std::string("Deleted the take");
      return;
    }
    const auto segs = selectedSegments();
    bool done = false;
    editTape([&](midi::Tape& t) { return done = t.deleteSegments(segs); });
    status_ = done ? "Deleted what was in the segments" : "Nothing in the segments to delete";
    return;
  }
  if (!selTrack_.empty() && selClip_) {  // a clip: all its takes
    editTape([&](midi::Tape& t) { return t.deleteClip(selTrack_, selClip_); });
    selClip_ = 0;
    return;
  }
  if (selTrack_.empty() || !selTake_) {
    status_ = "Select a clip or a take first: click it";
    return;
  }
  editTape([&](midi::Tape& t) { return t.deleteTake(selTrack_, selTake_); });
  selTake_ = 0;
}

// ---------- segments ----------

bool RecorderView::hasTakeLanes(const Track& t) {
  return t.lanes > 1 || (t.kind == Track::Kind::Midi && !t.takes.empty());
}

bool RecorderView::takeLanesShown(const Track& t) const { return expanded_.contains(t.id) && hasTakeLanes(t); }

bool RecorderView::anySegmentSelected() const {
  return std::ranges::any_of(segments_, &Segment::selected);
}

std::vector<midi::TapeSegment> RecorderView::selectedSegments() const {
  std::vector<midi::TapeSegment> out;
  for (const auto& s : segments_)
    if (s.selected) out.push_back({s.track, s.lane, s.from, s.to});
  if (out.empty() && !selTrack_.empty() && selClip_) {  // the selected clip: all its lanes
    const auto t = std::ranges::find(tracks_, selTrack_, &Track::id);
    if (t != tracks_.end() && t->kind == Track::Kind::Midi)
      if (const auto c = std::ranges::find(t->clips, selClip_, &Track::Clip::id); c != t->clips.end())
        for (int lane = 1; lane <= t->lanes; ++lane) out.push_back({t->id, lane, c->begin, c->end});
  }
  return out;
}

std::pair<std::string, int> RecorderView::segmentsClip() const {
  std::pair<std::string, int> found{"", 0};
  for (const auto& s : segments_) {
    if (!s.selected) continue;
    const auto t = std::ranges::find(tracks_, s.track, &Track::id);
    if (t == tracks_.end() || t->kind != Track::Kind::Midi) return {"", 0};
    for (const auto& k : t->takes) {
      if (k.lane != s.lane || std::min(s.to, k.end) - std::max(s.from, k.begin) <= 1e-6) continue;
      if (found.second && found != std::pair{s.track, k.clip}) return {"", 0};
      found = {s.track, k.clip};
    }
  }
  return found;
}

void RecorderView::addSegment(Segment s) {
  if (s.to < s.from) std::swap(s.from, s.to);
  if (s.to - s.from < 0.01) return;
  for (auto it = segments_.begin(); it != segments_.end();) {
    // The same take's box again: nothing new. Overlapping (not only touching): one segment.
    if (s.take && it->track == s.track && it->take == s.take) {
      it->selected = true;
      return;
    }
    if (it->track == s.track && it->lane == s.lane && it->from < s.to - 1e-6 && s.from < it->to - 1e-6) {
      s.from = std::min(s.from, it->from);
      s.to = std::max(s.to, it->to);
      if (it->take != s.take) s.take = 0;
      it = segments_.erase(it);
    } else {
      ++it;
    }
  }
  segments_.push_back(std::move(s));
}

double RecorderView::snapSegment(double t) const {
  std::vector<double> targets{0.0, playhead_};
  if (markers_.left > 0 || markers_.range()) targets.push_back(markers_.left);
  if (markers_.right > 0) targets.push_back(markers_.right);
  if (tempo_.bars) targets.push_back(tempo_.timeOfBeat(std::round(tempo_.beatAt(t))));
  const double reach = 8.0 / zoom_;
  double best = reach, out = t;
  for (const double g : targets)
    if (std::abs(g - t) < best) best = std::abs(g - t), out = g;
  return std::max(0.0, out);
}

void RecorderView::copySelection(bool cut) {
  const auto segs = selectedSegments();
  if (segs.empty()) {
    status_ = "Nothing to copy: drag in a take lane to make a segment, or click a clip";
    return;
  }
  std::vector<std::string> order;
  for (const auto& t : tracks_) order.push_back(t.id);
  midi::TapeCopied copied;
  if (deck_) deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { copied = tape.copySegments(segs, order); });
  if (copied.empty()) {
    status_ = "Nothing in the segments to copy";
    return;
  }
  clipboard_ = std::move(copied);
  const int n = clipboard_.tracks();
  const std::string what = n > 1 ? std::format("from {} tracks", n) : std::string("from one track");
  if (!cut) {
    status_ = forKeyboard(std::format("Copied {}: Cmd+V pastes at the playhead on the selected MIDI track", what));
    return;
  }
  const bool clip = !anySegmentSelected() && selClip_;
  bool done = false;
  if (clip) editTape([&](midi::Tape& t) { return done = t.deleteClip(selTrack_, selClip_); }), selClip_ = 0;
  else editTape([&](midi::Tape& t) { return done = t.deleteSegments(segs); });
  segments_.clear();
  status_ = forKeyboard(std::format("Cut {}: Cmd+V pastes at the playhead on the selected MIDI track", what));
}

void RecorderView::pasteAtPlayhead() { pasteAt(!selected_.empty() ? selected_ : selTrack_, playhead_); }

void RecorderView::pasteMenuItem() {
  const auto t = std::ranges::find(tracks_, menuTrack_, &Track::id);
  const bool midi = t != tracks_.end() && t->kind == Track::Kind::Midi;
  if (ImGui::MenuItem("Paste here", nullptr, false, midi && !clipboard_.empty())) pasteAt(menuTrack_, menuAt_);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", clipboard_.empty() ? forKeyboard("Nothing copied yet (Cmd+C)").c_str()
                            : !midi        ? "Paste goes on a MIDI track"
                                           : std::format("Paste on this track at {}{}", clock(menuAt_),
                                                         clipboard_.tracks() > 1 ? ", and the tracks under it" : "").c_str());
}

void RecorderView::pasteAt(const std::string& first, double at) {
  if (clipboard_.empty()) {
    status_ = forKeyboard("Nothing to paste: copy segments or a clip first (Cmd+C)");
    return;
  }
  // From that MIDI track down, one track for each copied one.
  auto it = std::ranges::find(tracks_, first, &Track::id);
  if (it == tracks_.end() || it->kind != Track::Kind::Midi) {
    status_ = "Select a MIDI track to paste on: click its name";
    return;
  }
  std::vector<std::string> targets;
  for (; it != tracks_.end() && std::cmp_less(targets.size(), clipboard_.tracks()); ++it)
    if (it->kind == Track::Kind::Midi) targets.push_back(it->id);
  bool done = false;
  editTape([&](midi::Tape& t) { return done = t.paste(clipboard_, targets, at); });
  if (!done) status_ = "Nothing pasted";
  else if (std::cmp_less(targets.size(), clipboard_.tracks()))
    status_ = std::format("Pasted on {} tracks; {} more copied didn't fit (no MIDI tracks below)", targets.size(),
                          clipboard_.tracks() - static_cast<int>(targets.size()));
  else status_ = std::format("Pasted at {}", clock(at));
}

void RecorderView::combineSegments() {
  const auto [track, clip] = segmentsClip();
  if (!clip) {
    status_ = "Combine works on segments in one clip: select segments in one clip's take lanes";
    return;
  }
  const auto segs = selectedSegments();
  bool done = false;
  editTape([&](midi::Tape& t) { return done = t.combine(track, clip, segs); });
  if (done) {
    segments_.clear();
    selTrack_ = track, selClip_ = clip, selTake_ = 0;
    status_ = forKeyboard("Combined: the segments are the comp now; the clip's takes are gone (Cmd+Z brings them back)");
  }
}

void RecorderView::setAsComp(const std::string& track, int take) {
  bool done = false;
  editTape([&](midi::Tape& t) { return done = t.setComp(track, take); });
  if (done) {
    std::erase_if(segments_, [&](const Segment& s) { return s.track == track; });
    status_ = forKeyboard("Set as comp: this take is the clip now; its other takes are gone (Cmd+Z brings them back)");
  }
}

void RecorderView::sync() {
  if (!deck_) return;
  deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>&) {
    playing_ = tape.playing();
    recording_ = tape.recording();
    armed_ = tape.armed();
    armedSeconds_ = tape.armedSeconds();
    playhead_ = tape.position(now);
    countdown_ = tape.preRollLeft(now);
    canUndo_ = tape.canUndo();
    markers_ = tape.markers();
    tempo_ = pendingTempo_ ? midi::Tape::tidy(*pendingTempo_) : tape.tempo();
    canRedo_ = tape.canRedo();
    if (tape.lastTake() != lastSeenTake_) {  // a new take: select it
      lastSeenTake_ = tape.lastTake();
      if (!lastSeenTake_.first.empty()) std::tie(selTrack_, selTake_) = lastSeenTake_;
    }
    if (const auto& rec = tape.recordingAudio(); rec != recAudio_) {
      if (recAudio_.empty() || (!rec.empty() && playhead_ < liveStart_)) {  // a new take: a new live waveform
        live_.clear();
        liveStart_ = playhead_;
      }
      recAudio_ = rec;
      lanesDirty_ = true;
    }
    if (tape.recording() || !take_.empty()) {  // the take as it grows (and once more when it ends)
      // Copied only when it has grown: a long take is copied under the lock MIDI waits on.
      std::size_t events = 0;
      for (const auto& [id, ev] : tape.take()) events += ev.size();
      if (!tape.recording() || events != takeEvents_ || tape.takeStart() != takeStart_) {
        take_ = tape.recording() ? tape.take() : decltype(take_){};
        takeEvents_ = tape.recording() ? events : 0;
        takeStart_ = tape.takeStart();
        lanesDirty_ = true;
      }
    }
    if (tape.version() != tapeVersion_) {
      tape_ = tape.tracks();
      masterDb_ = tape.masterDb();
      tapeVersion_ = tape.version();
      length_ = tape.length();
      songEnd_ = midi::Tape::songEnd(tape_);
      lanesDirty_ = true;
    }
  });
  length_ = std::max(length_, playhead_);
  if (lanesDirty_) {
    if (drawing_) relane_ = true;
    else rebuildLanes();
    lanesDirty_ = false;
    // Saved a second after a change; while changes keep coming (recording), at least every 10 s.
    const auto now = std::chrono::steady_clock::now();
    if (saveAt_ == std::chrono::steady_clock::time_point{}) firstUnsaved_ = now;
    saveAt_ = std::min(now + std::chrono::seconds(1), firstUnsaved_ + std::chrono::seconds(10));
  }
}

void RecorderView::syncSelection() {
  if (!midiSide.selected || !midiSide.select) return;
  const auto midiNow = midiSide.selected();
  auto isMidi = [&](const std::string& id) {
    return std::ranges::any_of(tracks_, [&](const Track& t) { return t.id == id && t.kind == Track::Kind::Midi; });
  };
  if (tracks_.empty()) return;
  if (!synced_) {
    synced_ = true;
    if (isMidi(midiNow)) selected_ = midiNow;
  } else if (selected_ != syncedSelected_) {
    // Chosen here (a click, the X-Touch): the MIDI view follows, so the keyboard plays it.
    if (isMidi(selected_) && selected_ != midiNow) midiSide.select(selected_);
  } else if (midiNow != syncedMidiSelected_ && isMidi(midiNow)) {
    selected_ = midiNow;  // chosen there (the MIDI view, the KeyLab): shown here
  }
  syncedSelected_ = selected_;
  syncedMidiSelected_ = midiSide.selected();
}

void RecorderView::update(double) {
  if (!deck_) return;
  syncSelection();
  if (!started_) {
    started_ = true;
    loadSettings();
    loadLatestReel();
  }
  if (pendingTempo_ && !ImGui::IsAnyItemActive()) setTempo(*pendingTempo_);  // the drag is over
  windRepeat();
  sync();
  if (!selectName_.empty())
    if (const auto t = std::ranges::find(tracks_, selectName_, &Track::name); t != tracks_.end()) {
      selected_ = t->id;
      selectName_.clear();
    }
  if (audio.takeErrors)
    if (const auto errors = audio.takeErrors(); !errors.empty()) {
      status_ = "Recording: " + errors.front();
      if (errors.size() > 1) status_ += std::format(" (and {} more)", errors.size() - 1);
    }
  if (recording_ && !wasRecording_ && !livePass_.active() && links.recordingStarted)
    links.recordingStarted(reelFolder());
  wasRecording_ = recording_;
  if (preRollBars_ > 0 && std::abs(preRoll_ - preRollBars_ * tempo_.barSeconds(std::max(0.0, playhead_))) > 1e-6) {  // a reel with another tempo
    preRoll_ = preRollBars_ * tempo_.barSeconds(std::max(0.0, playhead_));  // the bars are what recorder.json goes by
    deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { tape.setPreRoll(preRoll_); });
  }
  if (exporting_.valid() && exporting_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    exportResult_ = status_ = exporting_.get();
    exportInstruments_.clear();
  }
  updateLivePass();
  updateNoteSearch();
  for (const auto& tt : tape_)
    if (tt.audio && audio.level) meters_[tt.id] = audio.level(tt.id);
  followLive();
  // Drawn again when something they show changed: names and colours from the MIDI view, a take
  // file that finished loading, or (while recording) the take and its waveform as they grow.
  const auto loaded = audio.loadedCount ? audio.loadedCount() : 0;
  if (std::exchange(relane_, false) || loaded != lanesLoaded_ || recording_ || !recAudio_.empty()) {
    lanesLoaded_ = loaded;
    rebuildLanes();
  }
  if (saveAt_ != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= saveAt_) {
    saveAt_ = {};
    saveNow();
  }
}

}  // namespace tormix::desktop
