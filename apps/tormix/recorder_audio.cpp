#include "recorder_audio.hpp"
#include "tormix/audio/devices.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/text.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <numbers>

#include "tormix/audio/output.hpp"

namespace tormix::desktop {

namespace {

// The first number in a label ("USB 3/4" -> 3); 0 when none.
int firstNumber(const std::string& s) {
  int n = 0;
  bool in = false;
  for (const char c : s) {
    if (std::isdigit(static_cast<unsigned char>(c))) n = n * 10 + (c - '0'), in = true;
    else if (in) break;
  }
  return n;
}

using platform::lower;

}  // namespace

void RecorderAudio::start(const std::vector<std::string>& tracks, double at, std::optional<double> caughtFrom) {
  tape_.start(tracks, at, caughtFrom.value_or(NAN));
}

std::string RecorderAudio::inputOwner(std::string_view trackId) {
  // "in:<device id>:<channel>"
  if (!trackId.starts_with("in:")) return {};
  const auto rest = trackId.substr(3);
  const auto colon = rest.rfind(':');
  return colon == std::string_view::npos ? std::string{} : std::string(rest.substr(0, colon));
}

void RecorderAudio::startCapture(double at) {
  std::vector<std::string> ids;
  for (const auto& c : capture_) ids.push_back(c.id);
  tape_.start(ids, at);
}

std::vector<audio::AudioTape::Written> RecorderAudio::stopCapture() {
  auto written = tape_.stop();
  for (const auto& w : written) captureOpen_.insert(w.file);
  return written;
}

std::vector<midi::TapeAudio::Written> RecorderAudio::stop() {
  std::vector<Written> out;
  auto written = tape_.stop();
  std::lock_guard lock(writingMutex_);
  for (auto& w : written) {
    writing_.insert(w.file);
    out.push_back({std::move(w.track), std::move(w.file), w.fileStart});
  }
  return out;
}

audio::AudioTape::Source RecorderAudio::resolve(const Track& t, const Stream& stream, std::string& why) {
  audio::AudioTape::Source s{.track = t.id, .name = t.name.empty() ? t.source : t.name};
  std::string label = t.source;
  if (lower(label).starts_with("play ")) {
    // Any interface's playback channel (docs/INTERFACES.md): what Tormix plays there, and on
    // Linux the other programs' sound on Play 1/2.
    const int pair = firstNumber(t.source) - 1;
    if (pair == stream.instrumentsPair || (pair == 0 && stream.computerOnFirstPair)) s.instrumentsPair = pair;
    else why = std::format("{} carries only what Tormix plays: its instruments play on {}/{}", t.source,
                           stream.instrumentsPair + 1, stream.instrumentsPair + 2);
    return s;
  }
  if (lower(label).starts_with("usb")) {
    // A USB channel is playback from an app. Tormix's own instruments: straight from Tormix.
    if (firstNumber(t.source) - 1 == stream.instrumentsPair) {
      s.instrumentsPair = stream.instrumentsPair;
      return s;
    }
    // Another app's: the app sends it to a loopback of the interface, recorded as an input.
    auto it = stream.loopbacks.find(t.id);
    if (it == stream.loopbacks.end() || it->second.input.empty()) {
      why = it == stream.loopbacks.end() || it->second.why.empty() ? std::format("Connecting {} to a loopback...", t.source)
                                                                    : it->second.why;
      return s;
    }
    label = it->second.input;
  }
  if (stream.device.empty()) {
    why = "The audio stream isn't open";
    return s;
  }
  // Another interface's input: the stream has a channel by that label too ("In 1"), but not this one.
  if (const auto owner = inputOwner(t.id); !owner.empty() && !stream.mixer.empty() && owner != stream.mixer) {
    why = std::format("{} is on another interface: Tormix's audio runs on {} (Settings > Audio)", t.source, stream.device);
    return s;
  }
  if (stream.inputs == 0) {
    why = "Tormix has no access to the inputs (System Settings > Privacy > Microphone)";
    return s;
  }
  s.inputs = audio::inputsFor(inputNames_, label);
  std::erase_if(s.inputs, [&](int i) { return i >= stream.inputs; });  // the stream doesn't open them all
  if (s.inputs.empty()) why = std::format("No input of {} matches {}", stream.device, label);
  return s;
}

void RecorderAudio::update(midi::Deck& deck, const std::filesystem::path& reelFolder, const Stream& stream) {
  // The tape's audio tracks (copied when they change: they hold no events).
  std::vector<std::string> recording, armed;
  midi::TapeTempo tempo;
  bool preview = false;
  double armedSeconds = 0;
  deck.edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    recording = tape.recordingAudio();
    tempo = tape.tempo();
    preview = tape.clickPreview();
    // ARMED keeps the marked audio tracks' last seconds (and a silence before them).
    if (tape.armed()) {
      armedSeconds = tape.armedSeconds() + midi::Tape::kSilence;
      for (const auto& tt : tape.tracks())
        if (tt.audio && tt.record) armed.push_back(tt.id);
    }
    if (tape.version() == version_) return;
    version_ = tape.version();
    masterDb_ = tape.masterDb();
    tracks_.clear();
    for (const auto& tt : tape.tracks())
      if (tt.audio) {
        Track t{tt.id, tt.name, tt.source, tt.mute, tt.volumeDb, tt.pan, midi::audioPieces(tt), {}};
        for (const auto& k : tt.takes)
          if (!k.file.empty()) t.files.push_back(k.file);
        tracks_.push_back(std::move(t));
      }
  });
  // The built-in click wants the stream too (it sounds in Tormix's own pair); a MIDI click
  // plays on its track's module (the deck sends it).
  const bool builtIn = tempo.clickTrack.empty();
  wanted_ = !tracks_.empty() || !capture_.empty() || (builtIn && (tempo.click || preview));
  std::vector<audio::AudioTape::ClickSection> sections;
  for (const auto& sec : tempo.sections())
    sections.push_back({sec.start, sec.mark.beatSeconds(), sec.firstBeat, sec.mark.beats});
  tape_.setClick({.on = builtIn && tempo.click,
                  .sections = std::move(sections),
                  .gain = static_cast<float>(platform::faderGain(tempo.clickDb)),
                  .pair = stream.instrumentsPair,
                  .sound1 = tempo.clickSound1,
                  .sound2 = tempo.clickSound2,
                  .preview = builtIn && preview});
  if (reelFolder != folder_) {
    // Another reel (or this one renamed): its files load from there. Loads still running
    // finish in the background instead of holding up this frame.
    folder_ = reelFolder;
    tape_.setFolder(folder_);
    for (auto& [path, f] : files_)
      if (f.loading.valid()) retired_.push_back(std::move(f.loading));
    files_.clear();
    ++loadedCount_;  // the waveforms shown go too
    published_.reset();
  }
  std::erase_if(retired_, [](const auto& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
  if (stream.device != device_ || namesVersion_ != audio::cardChannelNamesVersion()) {
    device_ = stream.device;
    namesVersion_ = audio::cardChannelNamesVersion();
    inputNames_ = device_.empty() ? std::vector<std::string>{} : audio::inputNames(device_);
  }

  // Where each track records from.
  std::vector<audio::AudioTape::Source> sources;
  problems_.clear();
  for (const auto& t : tracks_) {
    std::string why;
    auto s = resolve(t, stream, why);
    if (!why.empty()) problems_[t.id] = why;
    else sources.push_back(std::move(s));
  }
  captureReady_ = true;
  for (const auto& c : capture_) {
    std::string why;
    auto s = resolve(Track{c.id, c.name, c.input, false, 0, 0, {}, {}}, stream, why);
    if (!why.empty()) {
      problems_[c.id] = why;
      captureReady_ = false;
    } else {
      sources.push_back(std::move(s));
    }
  }
  tape_.setSources(std::move(sources));
  tape_.setArmed(std::move(armed), armedSeconds);

  // Takes whose files closed can load now.
  for (const auto& [path, error] : tape_.takeFinished()) {
    const auto name = path.filename().string();
    if (!error.empty()) errors_.push_back(error);
    if (captureOpen_.erase(name) > 0) continue;  // the export's: it reads it itself
    {
      std::lock_guard lock(writingMutex_);
      writing_.erase(name);
    }
    files_.erase(path);  // loaded again, whole
    ++loadedCount_;
  }
  for (auto& [name, f] : files_)
    if (!f.ready && f.loading.valid() && f.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      f.loaded = f.loading.get();
      f.ready = true;
      ++loadedCount_;
      published_.reset();  // something more to play
    }
  for (const auto& t : tracks_)
    for (const auto& f : t.files) load(f);

  recording_ = std::move(recording);
  publishPlayback(stream.instrumentsPair);
  fallMeters();
  tape_.idle();
}

void RecorderAudio::load(const std::string& file) {
  if (folder_.empty() || files_.contains(folder_ / file)) return;
  {
    std::lock_guard lock(writingMutex_);
    if (writing_.contains(file)) return;
  }
  auto& f = files_[folder_ / file];
  f.loading = std::async(std::launch::async, [path = folder_ / file] {
    Loaded l;
    l.sound = audio::loadWav(path);
    if (l.sound) l.peaks = audio::peaks(*l.sound, kPeakRate);
    return l;
  });
}

void RecorderAudio::publishPlayback(int pair) {
  // What plays: every piece of the tracks not muted and not being recorded, once loaded.
  std::vector<audio::AudioTape::Clip> clips;
  std::vector<std::string> meters;
  for (const auto& t : tracks_) {
    meters.push_back(t.id);
    if (t.mute || std::ranges::contains(recording_, t.id)) continue;
    for (const auto& p : t.pieces) {
      auto it = files_.find(folder_ / p.file);
      if (it == files_.end() || !it->second.ready || !it->second.loaded.sound) continue;
      const auto [l, r] = audio::trackGains(t.volumeDb, t.pan, it->second.loaded.sound->channels, masterDb_);
      clips.push_back({it->second.loaded.sound, p.fileStart, p.from, p.to, l, r, static_cast<int>(meters.size()) - 1});
    }
  }
  // Published again only when it changed (compared as values: nothing formatted per frame).
  auto same = [](const audio::AudioTape::Clip& a, const audio::AudioTape::Clip& b) {
    return a.sound == b.sound && a.fileStart == b.fileStart && a.from == b.from && a.to == b.to && a.left == b.left &&
           a.right == b.right && a.meter == b.meter;
  };
  if (published_ && published_->pair == pair && published_->meters == meters &&
      std::ranges::equal(published_->clips, clips, same))
    return;
  published_ = Published{pair, clips, meters};
  tape_.setPlayback(std::move(clips), pair, std::move(meters));
}

float RecorderAudio::level(const std::string& track) const {
  auto it = levels_.find(track);
  return it == levels_.end() ? 0.0f : it->second;
}

void RecorderAudio::fallMeters() {
  // Peak hold falling back at 38 dB a second. Once a frame, here, so the view and the
  // controllers read the same levels.
  constexpr float kFallDbPerSec = 38.0f;
  const double now = platform::steadySeconds();
  const auto dt = static_cast<float>(std::clamp(now - (lastFall_ > 0 ? lastFall_ : now), 0.0, 0.25));
  lastFall_ = now;
  auto fall = [&](float& held, float level) { held = platform::meterFall(held, level, dt, kFallDbPerSec); };
  for (const auto& t : tracks_) {
    fall(levels_[t.id], tape_.takeLevel(t.id));
    fall(playLevels_[t.id], tape_.takePlayLevel(t.id));
  }
  for (const auto& c : capture_) fall(levels_[c.id], tape_.takeLevel(c.id));
  fall(masterShown_, tape_.takeMasterLevel());
}

const std::vector<float>* RecorderAudio::peaks(const std::string& file) const {
  auto it = files_.find(folder_ / file);
  return it == files_.end() || !it->second.ready ? nullptr : &it->second.loaded.peaks;
}

float RecorderAudio::playLevel(const std::string& track) const {
  auto it = playLevels_.find(track);
  return it == playLevels_.end() ? 0.0f : it->second;
}

std::shared_ptr<const audio::Sound> RecorderAudio::sound(const std::string& file) const {
  auto it = files_.find(folder_ / file);
  return it == files_.end() || !it->second.ready ? nullptr : it->second.loaded.sound;
}

std::string RecorderAudio::problem(const std::string& track) const {
  auto it = problems_.find(track);
  return it == problems_.end() ? std::string{} : it->second;
}

}  // namespace tormix::desktop
