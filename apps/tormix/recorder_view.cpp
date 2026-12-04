#include "recorder_view.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <format>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <fstream>
#include <map>

#include <nlohmann/json.hpp>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/loudness.hpp"
#include "tormix/audio/offline.hpp"
#include "tormix/audio/rack.hpp"
#include "tormix/midi/dawproject.hpp"
#include "tormix/midi/midi_clock.hpp"
#include "tormix/version.hpp"

#ifdef __APPLE__
#include "mac_app.hpp"
#endif

#include "theme.hpp"
#include "tormix/mixer/taper.hpp"
#include "widgets.hpp"

namespace tormix::desktop {
namespace {

constexpr float kHeaderWidth = 200.0f;
constexpr float kRulerBars = 16.0f;  // and below the time, in bars: bars and beats
constexpr float kLaneHeight = 54.0f;
constexpr float kSplitter = 6.0f;
constexpr float kVelocityHeight = 46.0f;
constexpr float kTakeRow = 26.0f;
constexpr float kControlLane = 64.0f;  // a MIDI track's control lane, under its notes and takes
constexpr float kTimeBar = 16.0f;
constexpr float kDockPad = 6.0f;     // between a dock's frame and what's in it
constexpr float kDockTitle = 26.0f;  // the lower dock's top: its frame runs through its title and tabs  // the scrollbar along the tape, under the tracks
constexpr double kZoomMin = 1.0, kZoomMax = 48000.0;  // px per second: a sample a pixel at 48 kHz at the closest
constexpr double kWaveZoom = 200.0;  // px per second from which audio is drawn from its samples

// A track's colour for what a take holds but doesn't play (trimmed away): dark, nearly grey.
ImU32 ghost(ImU32 c) {
  const ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
  const float l = 0.3f * v.x + 0.59f * v.y + 0.11f * v.z;
  auto f = [&](float x) { return (l + (x - l) * 0.35f) * 0.55f; };
  return ImGui::ColorConvertFloat4ToU32(ImVec4(f(v.x), f(v.y), f(v.z), v.w));
}

ImU32 withAlpha(ImU32 c, float a) {
  const auto alpha = static_cast<ImU32>(std::clamp(a, 0.0f, 1.0f) * static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF));
  return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

std::string clock(double t, bool tenths = true) {
  // In whole tenths (or seconds) first, so 59.97 shows as 01:00.0 and not 00:60.0.
  t = std::max(0.0, t);
  if (!tenths) {
    const auto whole = static_cast<long long>(t);
    return std::format("{}:{:02}", whole / 60, whole % 60);
  }
  const auto d = std::llround(t * 10.0);
  return std::format("{:02}:{:02}.{}", d / 600, (d / 10) % 60, d % 10);
}

// A tempo marker's chip on the ruler: its text ("96 3/4") and width.
std::string chipText(const tormix::midi::TempoMark& m) { return std::format("{:g} {}/{}", m.bpm, m.beats, m.unit); }
float chipWidth(const tormix::midi::TempoMark& m) { return ImGui::CalcTextSize(chipText(m).c_str()).x * 0.85f + 10.0f; }

// "120 BPM 4/4", "120 BPM 4/4, 3 tempo markers".
std::string tempoText(const tormix::midi::TapeTempo& t) {
  auto s = std::format("{:g} BPM {}/{}", t.bpm, t.beats, t.unit);
  if (!t.changes.empty()) s += std::format(", {} tempo marker{}", t.changes.size(), t.changes.size() == 1 ? "" : "s");
  return s;
}

std::string noteName(int pitch) {
  static constexpr const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::format("{}{}", kNames[pitch % 12], pitch / 12 - 1);  // C4 = 60, as Cubase and Roland
}

// A waveform's height for a level (0..1): on a dB scale, -48 dB at the middle line and 0 dB
// at the edge, so quiet playing shows as well as the peaks.
float waveHeight(float level) {
  constexpr float kFloorDb = -48.0f;
  if (level <= 0.0f) return 0.0f;
  return std::clamp((20.0f * std::log10(level) - kFloorDb) / -kFloorDb, 0.0f, 1.0f);
}

// The same scale for a sample (-1..1), keeping its side of the middle line: the wave zoomed
// in stays as tall as the peaks zoomed out.
float waveY(float v) { return v < 0 ? -waveHeight(-v) : waveHeight(v); }

bool blackKey(int pitch) {
  const int k = pitch % 12;
  return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
}

}  // namespace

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
  if (recording_ || exporting_.valid() || livePass_.phase != LivePass::Phase::None) return "Not while recording or exporting";
  if (to.string().starts_with(reelsDir_.string() + "/")) return "Not into the folder the reels are in now";
  saveNow();
  // What there is to move: the reels' folders and the recorder's settings. Nothing moves when
  // a reel of the same name is there already.
  std::vector<fs::path> items;
  for (const auto& e : fs::directory_iterator(reelsDir_, ec)) {
    const auto name = e.path().filename().string();
    if (name.starts_with(".")) continue;
    if (e.is_directory() || name == "recorder.json") items.push_back(e.path());
  }
  for (const auto& p : items)
    if (p.filename() != "recorder.json" && fs::exists(to / p.filename(), ec))
      return std::format("{} already holds a reel named \"{}\"", to.string(), p.filename().string());
  fs::create_directories(to, ec);
  if (!fs::is_directory(to, ec)) return std::format("Cannot make the folder {}", to.string());
  for (const auto& p : items) {
    const auto dest = to / p.filename();
    if (p.filename() == "recorder.json" && fs::exists(dest, ec)) continue;  // the one there wins
    fs::rename(p, dest, ec);
    if (ec) {  // another disk: copied, and the original removed only once the copy is whole
      ec.clear();
      fs::copy(p, dest, fs::copy_options::recursive, ec);
      if (ec) return std::format("Cannot copy {}: {} (moved so far: in {})", p.filename().string(), ec.message(), to.string());
      fs::remove_all(p, ec);
    }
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
    std::map<std::pair<int, int>, std::pair<double, int>> open;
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
    for (const auto& e : *events) {
      const auto& m = e.msg;
      if (m.isNoteOn()) open[{m.channel(), m.note()}] = {e.time, m.velocity()};
      else if (m.isNoteOff())
        if (auto it = open.find({m.channel(), m.note()}); it != open.end()) {
          t.notes.push_back({it->second.first, e.time - it->second.first, m.note(), it->second.second});
          open.erase(it);
        }
    }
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
    // Still held (while recording): up to where the tape is.
    for (const auto& [key, v] : open) t.notes.push_back({v.first, std::max(0.05, playhead_ - v.first), key.second, v.second});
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
      t.takes.push_back(std::move(box));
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
    t.source = r.output.empty() ? std::string("MIDI") : r.output;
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

void RecorderView::stopAndSave() {
  if (!deck_) return;
  // A take being recorded ends here and is saved with this reel, before another replaces it.
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.pause(now, out); });
  saveNow();
}

void RecorderView::openReel(const std::filesystem::path& dir) {
  if (!deck_) return;
  stopAndSave();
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
}

void RecorderView::newReel() {
  if (!deck_) return;
  stopAndSave();
  std::string name;
  for (int i = 1;; ++i) {
    name = std::format("Reel {}", i);
    if (!std::filesystem::exists(reelsDir_ / name)) break;
  }
  reelName_ = name;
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
  });
  scroll_ = 0;
}

namespace {

// Opens Finder with the file selected.
void reveal(const std::filesystem::path& p) {
#ifdef __APPLE__
  showInFinder(p.string(), true);
#else
  (void)p;
#endif
}

std::string safeName(std::string s) {
  for (auto& c : s)
    if (c == '/' || c == '\\' || c == ':') c = '-';
  return s.empty() ? std::string("Track") : s;
}

}  // namespace

std::filesystem::path RecorderView::exportFolder() {
  std::error_code ec;
  if (exportDir_.empty() || !std::filesystem::is_directory(exportDir_, ec)) {
    const char* home = std::getenv("HOME");
    exportDir_ = home ? std::filesystem::path(home) / "Music" : reelFolder();
  }
  return exportDir_;
}

std::filesystem::path RecorderView::chooseExport(const std::string& title, const std::string& name, const std::string& extension) {
#ifdef __APPLE__
  const std::filesystem::path chosen = chooseSaveLocation(title, exportFolder().string(), name, extension);
#else
  (void)title, (void)extension;
  const auto chosen = exportFolder() / name;
#endif
  if (chosen.empty()) return {};
  exportDir_ = chosen.parent_path();
  saveSettings();
  return chosen;
}

// ---------- the export window ----------

namespace {

struct FormatChoice {
  audio::Encoding enc;
  const char* caption;
};
const FormatChoice kFormatChoices[] = {
    {{.format = audio::Format::Wav24}, "studio quality, opens anywhere"},
    {{.format = audio::Format::WavFloat}, "keeps peaks over 0 dB"},
    {{.format = audio::Format::Wav16}, "CD quality"},
    {{.format = audio::Format::Flac24}, "lossless, about half the size"},
    {{.format = audio::Format::Flac16}, "lossless, CD quality"},
    {{.format = audio::Format::Mp3, .mp3Kbps = 320}, "small, plays everywhere"},
    {{.format = audio::Format::Mp3, .mp3Kbps = 192}, "smaller"},
    {{.format = audio::Format::Ogg, .oggQuality = 8}, "small, open format"},
    {{.format = audio::Format::Ogg, .oggQuality = 5}, "smaller"},
};

bool sameEncoding(const audio::Encoding& a, const audio::Encoding& b) {
  return a.format == b.format && (a.format != audio::Format::Mp3 || a.mp3Kbps == b.mp3Kbps) &&
         (a.format != audio::Format::Ogg || a.oggQuality == b.oggQuality);
}

// The export's loudness (docs/EXPORT_PLAN.md, step 3): brings a mix to the target, or only
// measures it ("as mixed"); what the status line says about it.
std::string applyLoudness(audio::Sound& s, std::optional<double> target, bool integer) {
  if (target) {
    const auto r = audio::toLoudness(s, *target);
    if (!r.after) return ", silent: no loudness to set";
    return std::format(", {:.1f} LUFS, peaks {:.1f} dBTP, {:+.1f} dB{}", *r.after, r.peakDb, r.gainDb, r.limited ? " (limited)" : "");
  }
  const auto m = audio::measureLoudness(s);
  float peak = 0;
  for (const float v : s.samples) peak = std::max(peak, std::fabs(v));
  const double db = peak > 0 ? 20.0 * std::log10(peak) : -120.0;
  const auto lufs = m.after ? std::format(", {:.1f} LUFS", *m.after) : std::string();
  if (integer && peak > 1.0f) return std::format("{}, CLIPPED: peaks {:+.1f} dBFS, turn it down {:.1f} dB", lufs, db, db);
  return std::format("{}, peaks {:.1f} dBTP", lufs, m.peakDb);
}

std::string tilde(const std::filesystem::path& p) {
  const char* home = std::getenv("HOME");
  auto s = p.string();
  if (home && s.starts_with(home)) s = "~" + s.substr(std::strlen(home));
  return s;
}

}  // namespace

std::filesystem::path RecorderView::exportTarget() const {
  // What the user chose for this kind, else in the last folder, numbered past what is there.
  if (!exportChosen_.empty()) return exportChosen_;
  const auto dir = const_cast<RecorderView*>(this)->exportFolder();
  const std::string ext = exportKind_ == ExportKind::Midi      ? ".mid"
                          : exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master ? "." + audio::extension(encoding_.format)
                          : exportKind_ == ExportKind::Project ? ".dawproject"
                                                               : "";
  const std::string base = reelName_ + (exportKind_ == ExportKind::Mix      ? " mix"
                                        : exportKind_ == ExportKind::Master ? " master"
                                        : exportKind_ == ExportKind::Stems  ? " stems"
                                                                            : "");
  std::error_code ec;
  auto p = dir / (base + ext);
  for (int i = 2; std::filesystem::exists(p, ec); ++i) p = dir / std::format("{} {}{}", base, i, ext);
  return p;
}

void RecorderView::drawExportWindow() {
  if (showExport_) {
    showExport_ = false;
    exportResult_.clear();
    exportChosen_.clear();
    ImGui::OpenPopup("###exportwin");
  }
  ImGui::SetNextWindowSizeConstraints(ImVec2(520, 0), ImVec2(520, FLT_MAX));  // as tall as what it holds
  const auto title = std::format("Export \"{}\"  ·  {}###exportwin", reelName_, clock(length_));
  if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) return;
  const bool busy = exporting_.valid() || livePass_.phase != LivePass::Phase::None;

  // What there is to export.
  int midiTracks = 0, audioTracks = 0, mutedAudio = 0;
  for (const auto& tt : tape_) {
    if (!tt.audio && !tt.mute && !tt.events.empty()) ++midiTracks;
    if (tt.audio && !tt.takes.empty()) {
      ++audioTracks;
      if (tt.mute) ++mutedAudio;
    }
  }
  ImGui::Spacing();

  // What: four tiles.
  const float tile = 92.0f;
  struct Kind {
    ExportKind kind;
    ui::Icon icon;
    const char* title;
    const char* tip;
  };
  const Kind kinds[] = {
      {ExportKind::Midi, ui::Icon::Midi, "MIDI file", "Every MIDI track in one MIDI file, for Cubase or any other program"},
      {ExportKind::Master, ui::Icon::Speaker, "Master",
       "Everything mixed to one stereo file: the audio tracks, and the MIDI tracks\n"
       "played through their software instruments, faster than real time"},
      {ExportKind::Mix, ui::Icon::Fader, "Mix", "The audio tracks mixed to one stereo file, as you hear them"},
      {ExportKind::Stems, ui::Icon::AllTracks, "Stems", "A folder with one file per audio track, all lined up from 0:00"},
      {ExportKind::Project, ui::Icon::Tape, "Cubase",
       "The whole reel as a project (DAWproject): MIDI and audio tracks lined up,\n"
       "with names, colours, volume, pan and mute.\n"
       "Cubase 14: File > Import > DAWproject. Also Studio One and Bitwig."},
  };
  ImGui::BeginDisabled(busy);
  for (std::size_t i = 0; i < std::size(kinds); ++i) {
    if (i) ImGui::SameLine(0, 10);
    if (ui::iconTile(std::format("##kind{}", i).c_str(), kinds[i].icon, kinds[i].title, exportKind_ == kinds[i].kind, tile) &&
        exportKind_ != kinds[i].kind) {
      exportKind_ = kinds[i].kind;
      exportChosen_.clear();
      exportResult_.clear();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kinds[i].tip);
  }
  ImGui::EndDisabled();
  ImGui::Spacing();

  // What you get: a row of chips (an icon and a count; the tooltip says the rest).
  // The master lists its tracks (toggle, icon, name) before the fields: a wider first column.
  const float rowH = ImGui::GetFrameHeight();
  const float nameW = 130.0f;
  const float labelW = exportKind_ == ExportKind::Master ? 2 * rowH + 10 + nameW : 96.0f;
  const float fieldW = exportKind_ == ExportKind::Master ? 280.0f : 300.0f;
  int chips = 0;  // their ids: the text alone repeats ("1", "1")
  auto chip = [&chips](ui::Icon icon, const std::string& text, const char* tip, ImU32 color = 0) {
    const float h = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float w = h + ImGui::CalcTextSize(text.c_str()).x + 6.0f;
    ImGui::InvisibleButton(std::format("##chip{}", chips++).c_str(), ImVec2(w, h));
    auto* dl = ImGui::GetWindowDrawList();
    ui::drawIcon(dl, icon, ImVec2(at.x + h * 0.5f, at.y + h * 0.5f), h * 0.7f, color ? color : ImGui::GetColorU32(ImGuiCol_Text));
    dl->AddText(ImVec2(at.x + h + 2.0f, at.y + (h - ImGui::GetTextLineHeight()) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text),
                text.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    ImGui::SameLine(0, 14);
  };
  auto plural = [](int n, const char* one, const char* many) { return std::format("{} {}", n, n == 1 ? one : many); };
  const int audible = audioTracks - mutedAudio;
  bool possible = true;
  std::string problem;
  const auto rows = exportKind_ == ExportKind::Master ? masterRows() : std::vector<MasterRow>{};
  auto inMaster = [&](const MasterRow& r) { return !r.muted && !masterOut_.contains(r.id); };
  const int midiAll = static_cast<int>(std::ranges::count_if(tape_, [](const midi::TapeTrack& t) { return !t.audio && !t.events.empty(); }));
  switch (exportKind_) {
    case ExportKind::Midi:
      possible = midiTracks > 0;
      if (possible) chip(ui::Icon::Midi, plural(midiTracks, "track", "tracks"), "MIDI tracks, one track each with its name.\nMuted ones are left out.");
      else problem = "No MIDI track plays anything";
      break;
    case ExportKind::Mix:
      possible = audible > 0;
      if (possible) {
        chip(ui::Icon::Wave, plural(audible, "audio track", "audio tracks"), "With their faders, pan and the master.\nWithout the MIDI tracks: Master has them.");
        chip(ui::Icon::Forward, "fast", "Faster than real time");
      } else {
        problem = "No audio track holds a recording that plays";
      }
      break;
    case ExportKind::Master: {
      // The tracks are listed below; here only how long it takes.
      possible = std::ranges::any_of(rows, inMaster);
      if (!possible) {
        problem = rows.empty() ? "Nothing plays on this reel" : "Every track is off";
        break;
      }
      if (std::ranges::any_of(rows, [&](const MasterRow& r) { return inMaster(r) && r.kind == MasterRow::Kind::Hardware; }))
        chip(ui::Icon::Record, std::format("real time {}", clock(length_ + 1, false)),
             "Hardware is on: the tape plays from 0:00 while it is recorded\nwhere it comes back. Cancel or Stop ends it.", theme::kStateRecord);
      else
        chip(ui::Icon::Forward, "fast", "Faster than real time: no hardware is on");
      break;
    }
    case ExportKind::Project:
      possible = midiAll + audioTracks > 0;
      if (possible) {
        if (midiAll > 0) chip(ui::Icon::Midi, std::to_string(midiAll), "MIDI tracks");
        if (audioTracks > 0) chip(ui::Icon::Wave, std::to_string(audioTracks), "Audio tracks");
        chip(ui::Icon::Metronome, std::format("{:g} {}/{}", tempo_.bpm, tempo_.beats, tempo_.unit), "The tempo map goes along");
      } else {
        problem = "Nothing on this reel yet";
      }
      break;
    case ExportKind::Stems:
      possible = audioTracks > 0;
      if (possible) chip(ui::Icon::AllTracks, plural(audioTracks, "file", "files"), "One per audio track, as recorded (no fader or pan),\nall from 0:00");
      else problem = "No audio track holds a recording";
      break;
  }
  if (!problem.empty()) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", problem.c_str());
  } else {
    ImGui::NewLine();
  }
  ImGui::Spacing();

  ImGui::BeginDisabled(busy);
  // The master's tracks: each on or off, with what it is; hardware with where it comes back.
  if (exportKind_ == ExportKind::Master && !rows.empty()) {
    const auto choices = audioChoices ? audioChoices() : std::vector<AudioChoice>{};
    const float h = rowH;
    const float listH = std::min<float>(static_cast<float>(rows.size()), 8.0f) * (h + ImGui::GetStyle().ItemSpacing.y);
    ImGui::BeginChild("##masterrows", ImVec2(0, listH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows[i];
      const bool on = inMaster(row);
      ImGui::PushID(static_cast<int>(i));
      // On/off: dark either way, the logo's colour when in, dimmed when out.
      const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + h, p0.y + h);
      ImGui::BeginDisabled(row.muted);
      if (ImGui::InvisibleButton("##on", ImVec2(h, h))) {
        if (on) masterOut_.insert(row.id);
        else masterOut_.erase(row.id);
      }
      ImGui::EndDisabled();
      auto* dl = ImGui::GetWindowDrawList();
      const bool hover = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
      dl->AddRectFilled(p0, p1, hover && !row.muted ? theme::kControlButtonHover : theme::kControlButton, theme::kRadiusFrame);
      ui::drawIcon(dl, ui::Icon::Power, ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f), h * 0.7f,
                   on ? theme::kBrandElectric : theme::kTextMuted);
      if (hover)
        ImGui::SetTooltip("%s", row.muted ? "Muted on the tape: not in the master" : on ? "In the master. Click: leave it out" : "Left out. Click: put it in");
      // What it is: an icon and the track's name.
      ImGui::SameLine(0, 4);
      const ImVec2 ic = ImGui::GetCursorScreenPos();
      const auto icon = row.kind == MasterRow::Kind::Audio ? ui::Icon::Wave : row.kind == MasterRow::Kind::Soft ? ui::Icon::Rack : ui::Icon::Keyboard;
      const ImU32 text = on ? ImGui::GetColorU32(ImGuiCol_Text) : theme::kTextMuted;
      ImGui::Dummy(ImVec2(h, h));
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", row.kind == MasterRow::Kind::Audio  ? "Audio track: its recording, with its fader and pan"
                                : row.kind == MasterRow::Kind::Soft ? "MIDI track on a software instrument: rendered, faster than real time"
                                                                    : "MIDI track on hardware: recorded where it comes back, in real time");
      ui::drawIcon(dl, icon, ImVec2(ic.x + h * 0.5f, ic.y + h * 0.5f), h * 0.65f, text);
      ImGui::SameLine(0, 6);
      ImGui::AlignTextToFramePadding();
      const ImVec2 np = ImGui::GetCursorScreenPos();
      ImGui::PushClipRect(np, ImVec2(np.x + nameW - 6, np.y + h), true);
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(text), "%s", row.name.c_str());
      ImGui::PopClipRect();
      ImGui::SameLine(labelW);
      if (row.kind != MasterRow::Kind::Hardware) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s",
                           row.kind == MasterRow::Kind::Soft ? std::format("{}  ·  rendered", row.caption).c_str() : row.caption.c_str());
      } else if (midiSide.deviceReturn) {
        const auto r = midiSide.deviceReturn(row.port);
        const auto it = std::ranges::find(choices, r.channel, &AudioChoice::id);
        const std::string shown = r.channel.empty()       ? std::format("{}  ·  comes back on ...", row.caption)
                                  : it != choices.end() ? std::format("{}  ·  {}  ({})", row.caption, it->name, it->source)
                                                        : std::format("{}  ·  {}", row.caption, r.input);
        ImGui::BeginDisabled(!on);
        if (ui::dropButton("##ret", shown, fieldW)) ImGui::OpenPopup("##retlist");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The mixer channel %s comes back on: recorded there", row.caption.c_str());
        if (ImGui::BeginPopup("##retlist")) {
          for (std::size_t c = 0; c < choices.size(); ++c)
            if (ui::dropItem(std::format("##rc{}", c).c_str(), choices[c].name, choices[c].source, choices[c].id == r.channel)) {
              midiSide.setDeviceReturn(row.port, {choices[c].id, choices[c].source});
              ImGui::CloseCurrentPopup();
            }
          if (choices.empty()) ImGui::TextDisabled("The mixer shows no channels");
          ImGui::EndPopup();
        }
        ImGui::EndDisabled();
      }
      ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::Spacing();
  }
  // Format (audio).
  if (exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master || exportKind_ == ExportKind::Stems) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Format");
    ImGui::SameLine(labelW);
    if (ui::dropButton("##fmt", audio::formatName(encoding_), fieldW)) ImGui::OpenPopup("##fmtlist");
    if (ImGui::BeginPopup("##fmtlist")) {
      for (std::size_t i = 0; i < std::size(kFormatChoices); ++i) {
        const auto& c = kFormatChoices[i];
        if (ui::dropItem(std::format("##f{}", i).c_str(), audio::formatName(c.enc), c.caption, sameEncoding(c.enc, encoding_))) {
          encoding_ = c.enc;
          saveSettings();
          if (!exportChosen_.empty() && (exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master))
            exportChosen_.replace_extension(audio::extension(encoding_.format));
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::EndPopup();
    }
  }
  // Loudness (one stereo file): as mixed, or to a target with a true-peak limit.
  if (exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master) {
    // An icon toggle (to a target, or as mixed) and a ruler with the target as a pin.
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Loudness");
    ImGui::SameLine(labelW);
    ImGui::BeginGroup();
    const bool on = loudness_ != Loudness::AsMixed;
    const float h = loudnessRulerHeight();
    const float ruleW = std::min(560.0f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 8.0f);
    {
      // Dark either way: on, the icon in the brand's colours; off, dimmed.
      const float sz = ImGui::GetFrameHeight();
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (h - sz) * 0.5f - 5.0f);
      const ImVec2 a = ImGui::GetCursorScreenPos();
      if (ImGui::InvisibleButton("##loudon", ImVec2(sz, sz))) {
        setLoudnessTarget(on ? std::nullopt : std::optional<double>(lastLufs_));
        saveSettings();
      }
      auto* dl = ImGui::GetWindowDrawList();
      dl->AddRectFilled(a, ImVec2(a.x + sz, a.y + sz), ImGui::IsItemHovered() ? theme::kControlHover : theme::kControl, theme::kRadiusFrame);
      const ImVec2 c(a.x + sz * 0.5f, a.y + sz * 0.5f);
      if (on) ui::drawIcon(dl, ui::Icon::Calibrate, c, sz * 0.9f, theme::kBrandElectric, theme::kBrandSpark);
      else ui::drawIcon(dl, ui::Icon::Calibrate, c, sz * 0.9f, theme::kTextMuted, theme::kTextMuted);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(on ? "To a loudness target: the whole file is turned up or down to it, and a limiter\n"
                               "keeps peaks under -1 dBTP only where they would go over. Click: as mixed"
                             : "As mixed: the file is left as it is. Click: to a loudness target");
    }
    ImGui::SameLine(0, 8.0f);
    double lufs = lastLufs_;
    const auto r = loudnessRuler("##loudruler", lufs, on, ruleW);
    if (r.changed) setLoudnessTarget(lufs);
    if (r.released) saveSettings();
    ImGui::EndGroup();
  }
  // Where.
  const auto target = exportTarget();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Save to");
  ImGui::SameLine(labelW);
  if (ui::iconSegment("##where", ui::Icon::File, false, theme::kControlOn, ui::Seg::Only)) {
    const std::string ext = exportKind_ == ExportKind::Midi      ? "mid"
                            : exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master ? audio::extension(encoding_.format)
                            : exportKind_ == ExportKind::Project ? "dawproject"
                                                                 : "";
    if (auto p = chooseExport(exportKind_ == ExportKind::Stems ? "A folder for the stems" : "Export to", target.filename().string(), ext);
        !p.empty())
      exportChosen_ = p;
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose where it goes and its name");
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tilde(target).c_str());
  ImGui::EndDisabled();

  ImGui::Spacing();
  ImGui::Separator();
  // The result (or progress).
  if (busy) {
    ImGui::TextDisabled("%s", status_.c_str());
  } else if (!exportResult_.empty()) {
    ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
    const bool bad = exportResult_.starts_with("Export:") || exportResult_.starts_with("Cannot") || exportResult_.find("CLIPPED") != std::string::npos || exportResult_.find("SILENT") != std::string::npos;
    if (bad) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", exportResult_.c_str());
    else ImGui::TextUnformatted(exportResult_.c_str());
    ImGui::PopTextWrapPos();
  }
  ImGui::BeginDisabled(busy || !possible);
  if (ImGui::Button("Export", ImVec2(100, 0)) || (!busy && possible && ImGui::IsKeyPressed(ImGuiKey_Enter))) {
    exportResult_.clear();
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (exportKind_ == ExportKind::Midi) exportMidi(target);
    else if (exportKind_ == ExportKind::Project) exportProject(target);
    else if (exportKind_ == ExportKind::Master) exportMaster(encoding_, target);
    else exportAudio(exportKind_ == ExportKind::Stems, encoding_, target);
    exportChosen_.clear();  // the next one gets a new name
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(exportResult_.empty() ? "Cancel" : "Close", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    if (livePass_.phase == LivePass::Phase::Waiting || livePass_.phase == LivePass::Phase::Running)
      cancelLivePass("Export cancelled");
    else
      ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void RecorderView::setLoudnessTarget(std::optional<double> lufs) {
  if (!lufs) {
    loudness_ = Loudness::AsMixed;
    return;
  }
  lastLufs_ = std::clamp(std::round(*lufs), kLufsMin, kLufsMax);
  loudness_ = lastLufs_ == -14.0 ? Loudness::Streaming : lastLufs_ == -16.0 ? Loudness::AppleMusic : Loudness::Own;
  ownLufs_ = lastLufs_;
}

namespace {

// What a target suits, for the ruler's caption.
const char* lufsUse(double lufs) {
  if (lufs == -14.0) return "Spotify, YouTube, Tidal";
  if (lufs == -16.0) return "Apple Music, podcasts";
  if (lufs > -12.0) return "loud: club, CD-like";
  if (lufs < -20.0) return "quiet: film, classical";
  return "your own";
}

}  // namespace

float RecorderView::loudnessRulerHeight() { return ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + 4.0f; }

RecorderView::RulerResult RecorderView::loudnessRuler(const char* id, double& lufs, bool on, float width) {
  RulerResult res;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = loudnessRulerHeight();
  ImGui::InvisibleButton(id, ImVec2(width, h));
  const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
  auto* dl = ImGui::GetWindowDrawList();
  // The scale fills the left part; what the target suits is written after it.
  const float capW = std::round(ImGui::CalcTextSize("-16 LUFS  Spotify, YouTube, Tidal").x * 0.62f);
  const float x0 = p.x + 6.0f, x1 = p.x + width - capW - 10.0f;
  const auto xOf = [&](double v) { return x0 + static_cast<float>((v - kLufsMin) / (kLufsMax - kLufsMin)) * (x1 - x0); };
  const auto valueAt = [&](float x) { return kLufsMin + (std::clamp(x, x0, x1) - x0) / (x1 - x0) * (kLufsMax - kLufsMin); };
  const float barY = p.y + 9.0f, barH = 6.0f;
  const float alpha = on ? 1.0f : 0.28f;
  auto fade = [&](ImU32 c) { return (c & 0x00FFFFFFu) | (static_cast<ImU32>(static_cast<float>(c >> 24) * alpha) << 24); };
  // Quiet to loud: the brand's electric blue into its spark orange.
  dl->AddRectFilled(ImVec2(x0 - 1, barY - 1), ImVec2(x1 + 1, barY + barH + 1), theme::kSurfaceSlot, barH);
  dl->AddRectFilledMultiColor(ImVec2(x0 + 2, barY), ImVec2(x1 - 2, barY + barH), fade(theme::kBrandElectric), fade(theme::kBrandSpark),
                              fade(theme::kBrandSpark), fade(theme::kBrandElectric));
  dl->AddCircleFilled(ImVec2(x0 + 2, barY + barH * 0.5f), barH * 0.5f, fade(theme::kBrandElectric));
  dl->AddCircleFilled(ImVec2(x1 - 2, barY + barH * 0.5f), barH * 0.5f, fade(theme::kBrandSpark));
  // Scale: a tick every 2 LU, numbers at the ends and at the two common targets.
  const float ty = barY + barH + 3.0f;
  for (int v = static_cast<int>(kLufsMin); v <= static_cast<int>(kLufsMax); v += 2) {
    const bool common = v == -16 || v == -14;
    dl->AddLine(ImVec2(xOf(v), ty), ImVec2(xOf(v), ty + (common ? 5.0f : 3.0f)), fade(common ? theme::kText : theme::kTextMuted), 1.0f);
  }
  auto label = [&](double v, const char* text, ImU32 c) {
    const float w = ImGui::CalcTextSize(text).x * 0.8f;
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.8f, ImVec2(xOf(v) - w * 0.5f, ty + 6.0f), fade(c), text);
  };
  label(kLufsMin, "-24", theme::kTextMuted);
  label(-16, "-16", theme::kTextCaption);
  label(-14, "-14", theme::kTextCaption);
  label(kLufsMax, "-6", theme::kTextMuted);
  // The target: a pin over the bar, in the spark colour.
  const float px = xOf(lufs);
  if (on) {
    const ImU32 pin = active || hovered ? theme::kText : theme::kBrandSpark;
    dl->AddTriangleFilled(ImVec2(px - 6.0f, barY - 8.0f), ImVec2(px + 6.0f, barY - 8.0f), ImVec2(px, barY - 1.0f), pin);
    dl->AddLine(ImVec2(px, barY - 1.0f), ImVec2(px, barY + barH + 1.0f), pin, 2.0f);
  }
  // Caption: the value and what it suits; as mixed: says so.
  const float cy = p.y + (h - ImGui::GetTextLineHeight()) * 0.5f - 3.0f;
  if (on) {
    const std::string v = std::format("{:.0f} LUFS", lufs);
    dl->AddText(ImVec2(x1 + 14.0f, cy - 7.0f), theme::kText, v.c_str());
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.8f, ImVec2(x1 + 14.0f, cy + ImGui::GetTextLineHeight() - 6.0f),
                theme::kTextCaption, lufsUse(lufs));
  } else {
    dl->AddText(ImVec2(x1 + 14.0f, cy), theme::kTextCaption, "As mixed");
  }
  if (!on) {
    if (hovered) ImGui::SetTooltip("As mixed: turn the target on (the icon) to set one");
    return res;
  }
  // Drag or click: the pin follows (whole LUFS; -16 and -14 hold it a little); the wheel: 1 LU.
  if (active) {
    double v = std::round(valueAt(ImGui::GetIO().MousePos.x));
    for (double common : {-16.0, -14.0})
      if (std::abs(valueAt(ImGui::GetIO().MousePos.x) - common) < 0.7) v = common;
    if (v != lufs) lufs = v, res.changed = true;
  }
  if (ImGui::IsItemDeactivated()) res.released = true;
  if (hovered) {
    if (const float w = ImGui::GetIO().MouseWheel; w != 0.0f) {
      lufs = std::clamp(std::round(lufs + w), kLufsMin, kLufsMax);
      res.changed = res.released = true;
    }
    if (!active) ImGui::SetTooltip("The target: drag the pin or scroll. -14: Spotify, YouTube, Tidal; -16: Apple Music, podcasts");
  }
  return res;
}

std::optional<double> RecorderView::exportLufs() const {
  switch (loudness_) {
    case Loudness::Streaming: return -14.0;
    case Loudness::AppleMusic: return -16.0;
    case Loudness::Own: return ownLufs_;
    case Loudness::AsMixed: break;
  }
  return std::nullopt;
}

void RecorderView::exportMidi(const std::filesystem::path& file) {
  if (!deck_ || reelName_.empty()) return;
  std::vector<midi::SmfTrack> tracks;
  for (const auto& tt : tape_)
    if (!tt.audio && !tt.mute && !tt.events.empty()) tracks.push_back({nameOf(tt.id), tt.events});
  if (tracks.empty()) {
    status_ = "Nothing to export: no MIDI track plays anything";
    return;
  }
  const auto bytes = midi::writeSmf(tracks, tempo_);
  std::ofstream f(file, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  if (!f) {
    exportResult_ = status_ = std::format("Cannot write {}", file.string());
    return;
  }
  status_ = std::format("Exported {} MIDI track{} ({}) to {}", tracks.size(), tracks.size() == 1 ? "" : "s", tempoText(tempo_),
                        file.filename().string());
  exportResult_ = status_;
  reveal(file);
}

void RecorderView::exportAudio(bool stems, const audio::Encoding& encoding, const std::filesystem::path& target) {
  if (!deck_ || reelName_.empty() || exporting_.valid()) return;
  saveNow();
  // What plays of each audio track, read from the tape now; rendered on another thread from
  // the files on disk.
  struct Job {
    std::string name;
    double volumeDb = 0, pan = 0;
    bool mute = false;
    std::vector<midi::AudioPiece> pieces;
  };
  std::vector<Job> jobs;
  double master = 0, end = 0;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    master = tape.masterDb();
    for (const auto& tt : tape.tracks()) {
      if (!tt.audio) continue;
      Job j{tt.name.empty() ? tt.id : tt.name, tt.volumeDb, tt.pan, tt.mute, midi::audioPieces(tt)};
      for (const auto& p : j.pieces) end = std::max(end, p.to);
      if (!j.pieces.empty()) jobs.push_back(std::move(j));
    }
  });
  const bool midi = std::ranges::any_of(tape_, [](const midi::TapeTrack& t) { return !t.audio && !t.mute && !t.events.empty(); });
  if (!stems) std::erase_if(jobs, [](const Job& j) { return j.mute; });
  if (jobs.empty()) {
    exportResult_ = status_ = midi ? "Nothing to export as a mix: the MIDI tracks play in Master"
                                   : "Nothing to export: no audio track holds a recording";
    return;
  }
  status_ = stems ? "Exporting the stems..." : "Exporting the mix...";
  exporting_ = std::async(std::launch::async, [jobs = std::move(jobs), master, end, stems, midi, folder = reelFolder(),
                                               target, encoding, lufs = exportLufs()]() -> std::string {
    const auto how = audio::formatName(encoding);
    const bool integer = encoding.format != audio::Format::WavFloat;
    // The loudest sample, as dBFS; over 0 is clipped in every format but float.
    auto peakOf = [](const audio::Sound& s) {
      float p = 0;
      for (const float v : s.samples) p = std::max(p, std::fabs(v));
      return p;
    };
    std::map<std::string, std::shared_ptr<const audio::Sound>> sounds;
    unsigned rate = 0;
    for (const auto& j : jobs)
      for (const auto& p : j.pieces)
        if (!sounds.contains(p.file)) {
          sounds[p.file] = audio::loadWav(folder / p.file);
          if (!sounds[p.file]) return std::format("Export: cannot read {}", p.file);
          if (rate == 0) rate = sounds[p.file]->rate;
        }
    std::error_code ec;
    auto clipsOf = [&](const Job& j, bool asRecorded) {
      std::vector<audio::AudioTape::Clip> clips;
      for (const auto& p : j.pieces) {
        const auto& snd = sounds[p.file];
        const auto [l, r] = asRecorded ? std::pair{1.0f, 1.0f} : audio::trackGains(j.volumeDb, j.pan, snd->channels, master);
        clips.push_back({snd, p.fileStart, p.from, p.to, l, r});
      }
      return clips;
    };
    const char* note = midi ? " (without the MIDI tracks: Master has them)" : "";
    if (!stems) {
      std::vector<audio::AudioTape::Clip> all;
      for (const auto& j : jobs) std::ranges::move(clipsOf(j, false), std::back_inserter(all));
      const auto& file = target;
      auto sound = audio::render(all, rate, 0, end);
      const auto level = applyLoudness(sound, lufs, integer);
      if (auto e = audio::encode(file, sound, encoding); !e.empty()) return std::format("Export: {}", e);
      reveal(file);
      return std::format("Exported the mix ({}, {}:{:04.1f}) to {}{}{}", how, static_cast<int>(end) / 60, std::fmod(end, 60.0),
                         file.filename().string(), level, note);
    }
    // Stems: every one from 0:00 to the same end, so they line up in any program; mono stays mono.
    const auto& sub = target;
    std::filesystem::create_directories(sub, ec);
    if (!std::filesystem::is_directory(sub, ec)) return std::format("Export: cannot make the folder {}", sub.string());
    std::set<std::string> used;
    std::vector<std::string> clipped;
    for (const auto& j : jobs) {
      int channels = 1;
      for (const auto& p : j.pieces) channels = std::max(channels, sounds[p.file]->channels);
      std::string name = safeName(j.name);
      for (int i = 2; used.contains(name); ++i) name = std::format("{} {}", safeName(j.name), i);
      used.insert(name);
      const auto file = sub / (name + "." + audio::extension(encoding.format));
      const auto sound = audio::render(clipsOf(j, true), rate, 0, end, channels);
      if (auto e = audio::encode(file, sound, encoding); !e.empty()) return std::format("Export: {}", e);
      if (integer && peakOf(sound) > 1.0f) clipped.push_back(j.name);
    }
    reveal(sub);
    return std::format("Exported {} stem{} ({}) to {}{}{}", jobs.size(), jobs.size() == 1 ? "" : "s", how, sub.filename().string(),
                       clipped.empty() ? std::string{} : std::format(", CLIPPED: {} (as recorded; float keeps it)", clipped.front()), note);
  });
}

std::vector<RecorderView::MasterRow> RecorderView::masterRows() const {
  std::vector<MasterRow> rows;
  for (const auto& tt : tape_) {
    if (tt.audio) {
      if (!tt.takes.empty()) rows.push_back({tt.id, tt.name.empty() ? tt.source : tt.name, tt.source, MasterRow::Kind::Audio, tt.mute, {}});
      continue;
    }
    if (tt.events.empty() || !midiSide.sound) continue;
    const auto snd = midiSide.sound(tt.id);
    const auto ref = std::ranges::find(refs_, tt.id, &MidiTrackRef::id);
    const std::string where = ref != refs_.end() && !ref->output.empty() ? ref->output : snd.deviceName;
    if (!snd.instrument.empty()) rows.push_back({tt.id, nameOf(tt.id), where, MasterRow::Kind::Soft, tt.mute, {}});
    else if (!snd.device.empty()) rows.push_back({tt.id, nameOf(tt.id), where, MasterRow::Kind::Hardware, tt.mute, snd.device});
  }
  return rows;
}

void RecorderView::exportMaster(const audio::Encoding& encoding, const std::filesystem::path& target) {
  if (!deck_ || reelName_.empty() || exporting_.valid() || livePass_.phase != LivePass::Phase::None || !midiSide.sound ||
      !midiSide.loadOffline)
    return;
  saveNow();
  // What plays, read from the tape now: the audio tracks' pieces (as the mix), each MIDI track's
  // messages for the software instrument it plays (several tracks may share one), and the
  // hardware devices the others play.
  MasterJob job;
  job.folder = reelFolder();
  job.target = target;
  job.encoding = encoding;
  job.lufs = exportLufs();
  job.instrumentsDb = midiSide.instrumentsDb ? midiSide.instrumentsDb() : 0.0;
  std::map<std::string, std::vector<audio::TimedMessage>> parts;  // by instrument
  struct Device {
    std::string port, name;  // the MIDI output's name (the key), as shown
  };
  std::vector<Device> hardware;
  double master = 0;
  auto shortOf = [](const midi::Message& m) -> std::optional<audio::ShortMessage> {
    if (m.bytes.empty() || m.status() < 0x80 || m.status() >= 0xF0) return std::nullopt;
    return audio::ShortMessage{m.status(), m.data1(), m.data2()};
  };
  double hardwareEnd = 0;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    master = tape.masterDb();
    for (const auto& tt : tape.tracks()) {
      if (tt.mute || masterOut_.contains(tt.id)) continue;
      if (tt.audio) {
        for (const auto& p : midi::audioPieces(tt)) {
          job.clips.push_back({p.file, p.fileStart, p.from, p.to, tt.volumeDb, tt.pan, master, false});
          job.end = std::max(job.end, p.to);
        }
        continue;
      }
      if (tt.events.empty()) continue;
      const auto snd = midiSide.sound(tt.id);
      if (snd.instrument.empty()) {
        if (!snd.device.empty()) {
          hardwareEnd = std::max(hardwareEnd, tt.events.back().time);
          if (std::ranges::none_of(hardware, [&](const auto& d) { return d.port == snd.device; }))
            hardware.push_back({snd.device, snd.deviceName.empty() ? snd.device : snd.deviceName});
        }
        continue;
      }
      auto& list = parts[snd.instrument];
      auto put = [&](double t, midi::Message m) {
        if (snd.channel > 0) m.setChannel(snd.channel);
        if (const auto sm = shortOf(m)) list.push_back({t, *sm});
      };
      for (const auto& m : snd.setup) put(0, m);  // its sound first, as when the rig loads
      for (const auto& e : tt.events) put(e.time, e.msg);
      job.end = std::max(job.end, tt.events.back().time);
    }
  });
  for (auto& [id, list] : parts) std::ranges::stable_sort(list, {}, &audio::TimedMessage::time);
  const bool live = !hardware.empty();
  if (job.clips.empty() && parts.empty() && !live) {
    exportResult_ = status_ = "Nothing to export: every track is off";
    return;
  }
  // Where the hardware comes back: every device needs its channel.
  std::vector<LivePass::Device> devices;
  std::vector<AudioSide::Capture> capture;
  if (live) {
    if (!audio.setCapture || !midiSide.deviceReturn) return;
    for (const auto& d : hardware) {
      const auto r = midiSide.deviceReturn(d.port);
      if (r.channel.empty()) {
        exportResult_ = status_ = std::format("Export: choose where {} comes back into the interface", d.name);
        return;
      }
      // Two devices into one channel (a submixer): recorded once.
      if (std::ranges::any_of(devices, [&](const auto& x) { return x.channel == r.channel; })) continue;
      const auto id = std::format("export:{}", devices.size() + 1);
      devices.push_back({id, r.channel, d.name});
      capture.push_back({id, std::format("Export {}", d.name), r.input});
    }
  }
  // The instruments, loaded here (plug-ins load on the main thread) at the stream's rate.
  job.rate = midiSide.rate && midiSide.rate() > 0 ? midiSide.rate() : 48000;
  exportInstruments_.clear();
  for (auto& [id, list] : parts) {
    auto inst = midiSide.loadOffline(id, job.rate);
    if (!inst) {
      exportResult_ = status_ = std::format("Export: {}", inst.error());
      exportInstruments_.clear();
      return;
    }
    job.players.emplace_back(inst->get(), std::move(list));
    exportInstruments_.push_back(std::move(*inst));
  }
  if (!live) {
    status_ = "Exporting the master...";
    exporting_ = std::async(std::launch::async, [job = std::move(job)]() mutable { return renderMaster(std::move(job)); });
    return;
  }
  // The real-time pass: the inputs are set up now, the tape starts once they are ready.
  livePass_ = LivePass{};
  livePass_.phase = LivePass::Phase::Waiting;
  livePass_.job = std::move(job);
  livePass_.devices = std::move(devices);
  livePass_.end = std::max({hardwareEnd, livePass_.job.end, 0.5});
  livePass_.since = std::chrono::steady_clock::now();
  audio.setCapture(std::move(capture));
  status_ = "Getting the inputs ready...";
}

void RecorderView::cancelLivePass(const std::string& why) {
  if (livePass_.phase == LivePass::Phase::None) return;
  livePass_.cancelled = true;
  livePass_.why = why;
  if (livePass_.phase == LivePass::Phase::Waiting) {
    audio.setCapture({});
    livePass_ = LivePass{};
    exportInstruments_.clear();
    exportResult_ = status_ = why;
    return;
  }
  if (livePass_.phase == LivePass::Phase::Running) {
    deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
      if (tape.playing()) tape.pause(now, out);
      livePass_.written = audio.stopCapture();
      tape.setLoop(livePass_.loop);
      tape.setStopAtEnd(true);
      if (livePass_.click) {
        auto t = tape.tempo();
        t.click = true;
        tape.setTempo(t);
      }
    });
    livePass_.phase = LivePass::Phase::Closing;
  }
}

void RecorderView::updateLivePass() {
  using Phase = LivePass::Phase;
  if (livePass_.phase == Phase::None || !deck_) return;
  const auto waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - livePass_.since).count();
  if (livePass_.phase == Phase::Waiting) {
    if (!audio.captureReady || !audio.captureReady()) {
      if (waited < 8) return;  // the stream may have to open first
      std::string why = "the inputs aren't ready";
      for (const auto& d : livePass_.devices)
        if (const auto p = audio.problem ? audio.problem(d.id) : std::string{}; !p.empty()) why = std::format("{}: {}", d.name, p);
      cancelLivePass(std::format("Export: {}", why));
      return;
    }
    // From 0:00, without the loop and the click (a MIDI click could be on a recorded module).
    deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
      livePass_.loop = tape.markers().loop;
      livePass_.click = tape.tempo().click;
      tape.setLoop(false);
      tape.setStopAtEnd(false);  // on past the end, through the hardware's tail
      if (livePass_.click) {
        auto t = tape.tempo();
        t.click = false;
        tape.setTempo(t);
      }
      tape.locate(0, now, out);
      tape.play(now);
      audio.startCapture(0);
    });
    livePass_.phase = Phase::Running;
    livePass_.since = std::chrono::steady_clock::now();
    sync();
    return;
  }
  if (livePass_.phase == Phase::Running) {
    sync();
    const double pos = playhead_;
    // Stopped before the end: cancelled. At or past it: done (as if the tail ended).
    if (recording_ || (!playing_ && pos < livePass_.end)) {
      cancelLivePass("Export cancelled: the tape was stopped before the end");
      return;
    }
    const double dt = std::max(0.0, pos - livePass_.lastPos);
    livePass_.lastPos = pos;
    status_ = std::format("Recording the hardware in real time: {} of {}", clock(std::min(pos, livePass_.end)), clock(livePass_.end));
    if (pos < livePass_.end) return;
    // Past the end: on until every input has been quiet (-60 dB) for half a second, 10 s at most.
    float level = 0;
    for (const auto& d : livePass_.devices) level = std::max(level, audio.level ? audio.level(d.id) : 0.0f);
    livePass_.quietFor = level < 0.001f ? livePass_.quietFor + dt : 0.0;
    if (playing_ && livePass_.quietFor < 0.5 && pos < livePass_.end + 10) return;
    deck_->edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
      livePass_.stoppedAt = tape.position(now);
      if (tape.playing()) tape.pause(now, out);
      livePass_.written = audio.stopCapture();
      // An input that recorded nothing at all: say so rather than export silence.
      for (const auto& d : livePass_.devices)
        if (std::ranges::none_of(livePass_.written, [&](const auto& w) { return w.id == d.id; })) {
          livePass_.cancelled = true;
          livePass_.why = std::format("Export: nothing was recorded from {} ({}): try again", d.name, d.channel);
        }
      tape.setLoop(livePass_.loop);
      tape.setStopAtEnd(true);
      if (livePass_.click) {
        auto t = tape.tempo();
        t.click = true;
        tape.setTempo(t);
      }
      tape.locate(0, now, out);
    });
    livePass_.phase = Phase::Closing;
    status_ = "Mixing the master...";
    sync();
    return;
  }
  // Closing: once the files are written, mix (or, cancelled, delete them).
  if (audio.captureWriting && audio.captureWriting()) return;
  audio.setCapture({});
  auto job = std::move(livePass_.job);
  if (livePass_.cancelled) {
    std::error_code ec;
    for (const auto& w : livePass_.written) std::filesystem::remove(job.folder / w.file, ec);
    exportResult_ = status_ = livePass_.why;
    livePass_ = LivePass{};
    exportInstruments_.clear();
    return;
  }
  std::vector<std::string> muted;
  for (const auto& w : livePass_.written) {
    const auto it = std::ranges::find(livePass_.devices, w.id, &LivePass::Device::id);
    const auto mix = it != livePass_.devices.end() && audio.channelMix ? audio.channelMix(it->channel) : std::nullopt;
    // As heard: its mixer channel's fader and pan (unity in the middle when not known).
    const auto m = mix.value_or(AudioSide::ChannelMix{});
    if (m.mute) {
      if (it != livePass_.devices.end()) muted.push_back(it->name);
      std::error_code ec;
      std::filesystem::remove(job.folder / w.file, ec);
      continue;
    }
    job.clips.push_back({w.file, w.fileStart, 0, livePass_.stoppedAt, m.db, m.pan, 0, true,
                         it != livePass_.devices.end() ? it->name : w.id});
  }
  job.end = std::max(job.end, livePass_.stoppedAt);
  if (!muted.empty()) {
    std::string names;
    for (const auto& n : muted) names += (names.empty() ? "" : ", ") + n;
    job.note += std::format(" ({} muted on the mixer: left out)", names);
  }
  livePass_ = LivePass{};
  exporting_ = std::async(std::launch::async, [job = std::move(job)]() mutable { return renderMaster(std::move(job)); });
}

std::string RecorderView::renderMaster(MasterJob job) {
  // Delete the captures however this ends.
  struct Cleanup {
    const MasterJob& job;
    ~Cleanup() {
      std::error_code ec;
      for (const auto& c : job.clips)
        if (c.remove) std::filesystem::remove(job.folder / c.file, ec);
    }
  } cleanup{job};
  // Plug-ins that load their sounds in the background get a moment first.
  if (!job.players.empty()) std::this_thread::sleep_for(std::chrono::seconds(1));
  std::map<std::string, std::shared_ptr<const audio::Sound>> sounds;
  std::vector<audio::AudioTape::Clip> tapeClips;
  for (const auto& c : job.clips) {
    auto& snd = sounds[c.file];
    if (!snd) snd = audio::loadWav(job.folder / c.file);
    if (!snd) return std::format("Export: cannot read {}", c.file);
    // Another rate than the export's: read between its samples, as playback does.
    const auto [l, r] = audio::trackGains(c.volumeDb, c.pan, snd->channels, c.masterDb);
    tapeClips.push_back({snd, c.fileStart, c.from, c.to, l, r});
  }
  // What came back from the hardware: its level as recorded, and its fader (a silent one is
  // a cable, a channel or a device not sending).
  for (const auto& c : job.clips) {
    if (!c.remove) continue;
    float peak = 0;
    for (const float v : sounds[c.file]->samples) peak = std::max(peak, std::fabs(v));
    if (peak < 1e-4f) job.note += std::format("; {} came back SILENT: check its cable and mixer channel", c.name);
    else job.note += std::format("; {} recorded at {:.0f} dB, fader {:+.1f} dB", c.name, 20.0 * std::log10(peak), c.volumeDb);
  }
  audio::Sound mix = audio::render(tapeClips, job.rate, 0, job.end);
  for (auto& [inst, events] : job.players) {
    auto played = audio::renderOffline(*inst, events, job.rate, job.end);
    if (const float g = audio::Rack::gainOf(job.instrumentsDb); g != 1.0f)  // as they play live
      for (auto& v : played.samples) v *= g;
    audio::mixInto(mix, played);
  }
  const auto level = applyLoudness(mix, job.lufs, job.encoding.format != audio::Format::WavFloat);
  if (auto e = audio::encode(job.target, mix, job.encoding); !e.empty()) return std::format("Export: {}", e);
  reveal(job.target);
  const double secs = static_cast<double>(mix.frames()) / job.rate;
  return std::format("Exported the master ({}, {}:{:04.1f}) to {}{}{}", audio::formatName(job.encoding), static_cast<int>(secs) / 60,
                     std::fmod(secs, 60.0), job.target.filename().string(), level, job.note);
}

void RecorderView::exportProject(const std::filesystem::path& file) {
  if (!deck_ || reelName_.empty() || exporting_.valid()) return;
  saveNow();
  midi::DawExport e{.title = reelName_, .application = "Tormix", .version = std::string(tormix::version())};
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    e.tracks = tape.tracks();
    e.masterDb = tape.masterDb();
    e.tempo = tape.tempo();
  });
  // Names and colours now (the view's), the files' formats on the export's thread.
  std::map<std::string, std::pair<std::string, std::uint32_t>> names;
  for (const auto& t : e.tracks) {
    const auto it = std::ranges::find(refs_, t.id, &MidiTrackRef::id);
    names[t.id] = {nameOf(t.id), it != refs_.end() ? it->color : 0u};
  }
  e.nameOf = [names](const std::string& id) { return names.at(id).first; };
  e.colorOf = [names](const std::string& id) { return names.at(id).second; };
  e.folder = reelFolder();
  e.audioFile = [folder = e.folder](const std::string& f) -> std::optional<midi::DawAudioFile> {
    const auto s = audio::loadWav(folder / f);
    if (!s) return std::nullopt;
    return midi::DawAudioFile{s->channels, s->rate, static_cast<double>(s->frames()) / s->rate};
  };
  status_ = "Exporting the project...";
  exporting_ = std::async(std::launch::async, [e = std::move(e), file]() -> std::string {
    if (auto r = midi::writeDawProject(file, e); !r) return std::format("Export: {}", r.error());
    reveal(file);
    return std::format("Exported the project ({}) to {}. In Cubase 14: File > Import > DAWproject", tempoText(e.tempo),
                       file.filename().string());
  });
}

// ---------- tempo ----------

void RecorderView::setTempo(const midi::TapeTempo& t) {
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
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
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

void RecorderView::drawTempo(Toolbar& tb) {
  const auto here = tempo_.at(std::max(0.0, playhead_));  // the tempo where the playhead is
  const std::string value = std::format("{:g} {}/{}", here.bpm, here.beats, here.unit);
  (void)tb;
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

// Project settings (docs/PROJECT_PLAN.md): the reel's own settings, in a window with pages.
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
  std::copy_n(projectName_.begin(), std::min(projectName_.size(), buf.size() - 1), buf.begin());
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
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Show the reel's folder in Finder");
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "%s", tilde(folder).c_str());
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
                                       : std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() - taps_.back();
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
    return gm.empty() ? std::format("Note {}", noteName(i)) : gm;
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
          if (ui::dropItem(std::format("##n{}", n).c_str(), soundLabel(n), std::format("{}  {}", noteName(n), n), n == v))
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
  if (name.find_first_of("/\\:") != std::string::npos || name.front() == '.') return "No / \\ : or leading dot, please";
  if (name == reelName_) return {};
  if (recording_) return "Not while recording";
  if (exporting_.valid() || livePass_.phase != LivePass::Phase::None) return "Not while exporting";  // its files go into this folder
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

void RecorderView::saveNow() {
  if (!deck_ || reelsDir_.empty() || reelName_.empty()) return;
  std::vector<midi::TapeTrack> tracks;
  midi::TapeMarkers markers;
  midi::TapeTempo tempo;
  double master = 0;
  std::uint64_t version = 0;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    version = tape.version();
    if (version != savedVersion_) tracks = tape.tracks(), markers = tape.markers(), master = tape.masterDb(), tempo = tape.tempo();
  });
  if (version == savedVersion_) return;
  // Nothing recorded on a reel that has never been saved: no folder yet.
  const bool anything = std::ranges::any_of(tracks, [](const midi::TapeTrack& t) { return !t.events.empty() || t.audio; });
  if (!anything && !std::filesystem::exists(reelsDir_ / reelName_)) {
    savedVersion_ = version;
    return;
  }
  if (auto r = midi::saveReel(reelsDir_ / reelName_, tracks, [&](const std::string& id) { return nameOf(id); }, markers, master, tempo);
      !r) {
    status_ = r.error();  // not saved: tried again at the next change
    return;
  }
  savedVersion_ = version;
}

void RecorderView::loadSettings() {
  // The recorder's own settings, next to the reels: pre-roll and ARMED's seconds.
  std::ifstream f(reelsDir_ / "recorder.json");
  const auto j = nlohmann::json::parse(f, nullptr, false);
  if (j.is_object()) {
    preRoll_ = std::clamp(j.value("preRoll", j.value("countIn", 0.0)), 0.0, 16.0);
    preRollBars_ = std::clamp(j.value("preRollBars", 0), 0, 2);
    armedSeconds_ = std::clamp(j.value("armedSeconds", 15.0), 5.0, 600.0);
    lower_ = j.value("lower", std::string()) == "mixer" ? Lower::Mixer : Lower::Sound;
    exportDir_ = j.value("exportDir", std::string());
    if (const auto e = j.find("export"); e != j.end() && e->is_object()) {
      const int fmt = e->value("format", 0);
      if (fmt >= 0 && fmt <= static_cast<int>(audio::Format::Ogg)) encoding_.format = static_cast<audio::Format>(fmt);
      encoding_.mp3Kbps = e->value("mp3Kbps", 320);
      encoding_.oggQuality = e->value("oggQuality", 8.0f);
      const int loud = e->value("loudness", 0);
      if (loud >= 0 && loud <= static_cast<int>(Loudness::Own)) loudness_ = static_cast<Loudness>(loud);
      ownLufs_ = std::clamp(e->value("ownLufs", -12.0), kLufsMin, kLufsMax);
      lastLufs_ = loudness_ == Loudness::Streaming ? -14.0 : loudness_ == Loudness::AppleMusic ? -16.0 : ownLufs_;
    }
  }
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tape.setPreRoll(preRoll_);
    tape.setArmedSeconds(armedSeconds_);
  });
}

void RecorderView::saveSettings() {
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tape.setPreRoll(preRoll_);
    tape.setArmedSeconds(armedSeconds_);
  });
  std::error_code ec;
  std::filesystem::create_directories(reelsDir_, ec);
  std::ofstream f(reelsDir_ / "recorder.json", std::ios::trunc);
  f << nlohmann::json{{"preRoll", preRoll_},
                      {"preRollBars", preRollBars_},
                      {"armedSeconds", armedSeconds_},
                      {"lower", lower_ == Lower::Mixer ? "mixer" : "sound"},
                      {"exportDir", exportDir_.string()},
                      {"export", {{"format", static_cast<int>(encoding_.format)}, {"mp3Kbps", encoding_.mp3Kbps}, {"oggQuality", encoding_.oggQuality},
                                  {"loudness", static_cast<int>(loudness_)}, {"ownLufs", ownLufs_}}}}
           .dump(1)
    << '\n';
}

// ---------- tracks ----------

bool RecorderView::recordMarked(const std::string& id) const {
  const auto it = std::ranges::find(tape_, id, &midi::TapeTrack::id);
  return it != tape_.end() && it->record;
}

void RecorderView::toggleRecordMark(const std::string& id) {
  editTrack(id, [](midi::TapeTrack& t) { t.record = !t.record; });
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
  return it != tape_.end() && !it->events.empty();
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
  if (!deck_ || livePass_.phase != LivePass::Phase::None) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.record(now, out); });
  sync();
  if (!recording_ && !armed_ && std::ranges::none_of(tape_, &midi::TapeTrack::record))
    status_ = "Nothing to record: mark a track with its red dot first";
}

void RecorderView::punch() {
  if (recording_) punchOut();
  else punchIn();
}

void RecorderView::punchIn() {
  if (!deck_ || livePass_.phase != LivePass::Phase::None) return;
  deck_->edit([](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) { tape.punchIn(now, out); });
  sync();
  if (!recording_ && !armed_ && std::ranges::none_of(tape_, &midi::TapeTrack::record))
    status_ = "Nothing to record: mark a track with its red dot first";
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
  if (selTrack_.empty() || !selTake_) {
    status_ = "Select a take first: click it";
    return;
  }
  editTape([&](midi::Tape& t) { return t.deleteTake(selTrack_, selTake_); });
  selTake_ = 0;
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
        std::vector<std::pair<double, double>> next;
        for (const auto& [x, y] : parts) {
          if (os.end <= x || os.begin >= y) {
            next.emplace_back(x, y);
            continue;
          }
          if (os.begin > x) next.emplace_back(x, os.begin);
          if (os.end < y) next.emplace_back(os.end, y);
        }
        parts = std::move(next);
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
      drag_ = Drag{nearEdge(*box).value_or(Drag::Kind::Move), t.id, box->id, tm, box->begin, box->end, tm};
    } else {
      selTake_ = 0;
      scrubbing_ = true;
    }
  }
  if (active) {
    if (drag_ && drag_->track == t.id) {
      drag_->now = snapDrag(*drag_, tm);
      const double d = drag_->now - drag_->grabbedAt;
      if (std::abs(d) > 0.005) ImGui::SetTooltip("%s%.2f s", d > 0 ? "+" : "", d);
    } else if (scrubbing_ && std::abs(tm - playhead_) > 1e-3) {
      locate(tm);
    }
  }
  if (ImGui::IsItemDeactivated() && drag_ && drag_->track == t.id) {
    const Drag d = *drag_;
    drag_.reset();
    snapLine_.reset();
    const double by = d.now - d.grabbedAt;
    if (std::abs(by) > 0.005) {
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

void RecorderView::drawEditTools() {
  const std::array<std::tuple<const char*, ui::Icon, Tool, const char*>, 2> tools{
      {{"##ptr", ui::Icon::Pointer, Tool::Select, "Select: click a take to select it, drag it to move it,\ndrag its edge to trim it. Edges snap to other takes,\nthe markers and the playhead (hold Cmd: no snapping)"},
       {"##razor", ui::Icon::Razor, Tool::Razor, "Cut: click a take to cut it there\n(C cuts at the playhead)"}}};
  for (std::size_t i = 0; i < tools.size(); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const auto& [id, icon, tool, tip] = tools[i];
    if (ui::iconSegment(id, icon, tool_ == tool, theme::kControlOn, segPos(i, tools.size()))) tool_ = tool;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
  }
  ImGui::SameLine(0, 6);
  ImGui::BeginDisabled(!selTake_);
  if (ui::iconSegment("##del", ui::Icon::Trash, false, theme::kControlOn, ui::Seg::First)) deleteSelected();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Delete the selected take  (Backspace)");
  ImGui::SameLine(0, 1);
  ImGui::BeginDisabled(!canUndo_);
  if (ui::iconSegment("##undo", ui::Icon::Undo, false, theme::kControlOn, ui::Seg::Middle)) undo();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Undo the last take or edit  (Cmd+Z)");
  ImGui::SameLine(0, 1);
  ImGui::BeginDisabled(!canRedo_);
  if (ui::iconSegment("##redo", ui::Icon::Redo, false, theme::kControlOn, ui::Seg::Last)) redo();
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Redo  (Cmd+Shift+Z)");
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
      lanesDirty_ = true;
    }
  });
  length_ = std::max(length_, playhead_);
  if (lanesDirty_) {
    rebuildLanes();
    lanesDirty_ = false;
    // Saved a second after a change; while changes keep coming (recording), at least every 10 s.
    const auto now = std::chrono::steady_clock::now();
    if (saveAt_ == std::chrono::steady_clock::time_point{}) firstUnsaved_ = now;
    saveAt_ = std::min(now + std::chrono::seconds(1), firstUnsaved_ + std::chrono::seconds(10));
  }
}

void RecorderView::update(double) {
  if (!deck_) return;
  if (!started_) {
    started_ = true;
    loadSettings();
    loadLatestReel();
  }
  if (pendingTempo_ && !ImGui::IsAnyItemActive()) setTempo(*pendingTempo_);  // the drag is over
  sync();
  if (audio.takeErrors)
    if (const auto errors = audio.takeErrors(); !errors.empty()) {
      status_ = "Recording: " + errors.front();
      if (errors.size() > 1) status_ += std::format(" (and {} more)", errors.size() - 1);
    }
  if (recording_ && !wasRecording_ && livePass_.phase == LivePass::Phase::None && links.recordingStarted)
    links.recordingStarted(reelFolder());
  wasRecording_ = recording_;
  if (preRollBars_ > 0 && std::abs(preRoll_ - preRollBars_ * tempo_.barSeconds(std::max(0.0, playhead_))) > 1e-6) {  // a reel with another tempo
    preRoll_ = preRollBars_ * tempo_.barSeconds(std::max(0.0, playhead_));
    saveSettings();
  }
  if (exporting_.valid() && exporting_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    exportResult_ = status_ = exporting_.get();
    exportInstruments_.clear();
  }
  updateLivePass();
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

// ---------- drawing ----------

void RecorderView::drawReelMenu() {
  const float w = 128.0f;
  if (ui::dropButton("##reel", reelName_.empty() ? std::string("Reel") : reelName_, w, {.icon = ui::Icon::Tape}))
    ImGui::OpenPopup("##reels");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The reel: what's on the tape, saved by itself.\nNew, open, export, undo the last take; its name and tempo in project settings");
  Toolbar::popupBelowItem();
  if (ImGui::BeginPopup("##reels")) {
    if (ImGui::MenuItem("New reel")) newReel();
    if (ImGui::MenuItem("Undo the last take", "Cmd+Z", false, canUndo_)) undo();
    if (ImGui::MenuItem("Show in Finder", nullptr, false, std::filesystem::exists(reelsDir_ / reelName_))) {
      saveNow();
#ifdef __APPLE__
      showInFinder((reelsDir_ / reelName_).string(), false);
#endif
    }
    if (ImGui::MenuItem("Export...", "Cmd+E", false, !recording_)) showExport_ = true;
    if (ImGui::MenuItem("Project settings...", "name, tempo, click")) openProject("reel");
    const auto reels = midi::listReels(reelsDir_);
    if (!reels.empty()) {
      ImGui::Separator();
      ImGui::TextDisabled("Open");
      for (const auto& r : reels) {
        const auto name = r.filename().string();
        if (ImGui::MenuItem(name.c_str(), nullptr, name == reelName_) && name != reelName_) {
          openReel(r);
          if (links.opened && reelName_ == name) links.opened(r);
        }
      }
    }
    ImGui::EndPopup();
  }
}

void RecorderView::drawToolbar(Toolbar& tb) {
  tb.beginGroup("REEL", 128.0f + ui::iconSegmentWidth() + 4.0f);
  drawReelMenu();
  ImGui::SameLine(0, 4);
  ImGui::BeginDisabled(recording_);
  if (ui::iconSegment("##export", ui::Icon::Export, false, theme::kControlOn, ui::Seg::Only)) showExport_ = true;
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Export  (Cmd+E)\nThe MIDI tracks as a MIDI file, or the audio as a mix or stems:\nWAV, FLAC, MP3 or OGG");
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
      {"##rew", ui::Icon::Rewind, false, theme::kControlOn, tempo_.bars ? "Back a bar  (,)" : "Wind back 5 s  (,)"},
      {"##fwd", ui::Icon::Forward, false, theme::kControlOn, tempo_.bars ? "Forward a bar  (.)" : "Wind forward 5 s  (.)"},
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
    if (ui::iconSegment(b.id, b.icon, b.on, b.onColor, segPos(i, std::size(buttons)))) {
      switch (i) {
        case 0: windStep(-1); break;
        case 1: windStep(1); break;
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
  drawTempo(tb);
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
void RecorderView::drawMarkers(ImDrawList* dl, ImVec2 a, ImVec2 b, float lanesBottom) {
  (void)lanesBottom;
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
        const float h = half * waveHeight(std::pow(10.0f, db / 20.0f));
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
    const float db = level > 1e-6f ? 20.0f * std::log10(level) : ui::kMeterFloorDb;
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
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click: show it below.  Right-click: more");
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
  // Last: toggling may remove this track (an empty audio track), so `t` is not used after.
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
    if (ImGui::IsKeyChordPressed(ImGuiMod_Super | ImGuiKey_Z)) undo();
    if (ImGui::IsKeyChordPressed(ImGuiMod_Super | ImGuiKey_E) && !recording_) showExport_ = true;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Super | ImGuiMod_Shift | ImGuiKey_Z)) redo();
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
  drawMarkers(dl, ImVec2(x0, origin.y), ImVec2(x1, timeBottom), origin.y + topH - kTimeBar);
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
    for (std::size_t i = 0; i < tracks_.size(); ++i) {
      auto& t = tracks_[i];
      ImGui::PushID(t.id.c_str());
      const float h = laneHeight(t), ch = controlHeight(t);
      const ImVec2 la(x0, y), lb(x1, y + kLaneHeight - 1.0f), all(x1, y + h - 1.0f - ch);
      ldl->AddRectFilled(la, all, i % 2 ? theme::kSurfaceWell : theme::kSurfaceSlot);
      drawTakes(ldl, t, la, all);
      drawLaneContent(ldl, t, la, lb, false);
      handleLane(t, la, all, x0);
      if (ch > 0) drawControlLane(ldl, t, ImVec2(x0, y + h - ch), ImVec2(x1, y + h - 2.0f), x0);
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
    const float db = level > 1e-6f ? 20.0f * std::log10(level) : -120.0f;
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
    if (r.record) {
      toggleRecordMark(id);
      continue;  // may have removed it
    }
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
