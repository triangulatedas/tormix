#include "recorder_audio.hpp"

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

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

void RecorderAudio::start(const std::vector<std::string>& tracks, double at) { tape_.start(tracks, at); }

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
  if (stream.inputs == 0) {
    why = "Tormix has no access to the inputs (System Settings > Privacy > Microphone)";
    return s;
  }
  s.inputs = audio::inputsFor(inputNames_, label);
  if (s.inputs.empty()) why = std::format("No input of {} matches {}", stream.device, label);
  std::erase_if(s.inputs, [&](int i) { return i >= stream.inputs; });
  return s;
}

void RecorderAudio::update(midi::Deck& deck, const std::filesystem::path& reelFolder, const Stream& stream) {
  // The tape's audio tracks (copied when they change: they hold no events).
  std::vector<std::string> recording;
  deck.edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    recording = tape.recordingAudio();
    if (tape.version() == version_) return;
    version_ = tape.version();
    masterDb_ = tape.masterDb();
    tracks_.clear();
    for (const auto& tt : tape.tracks())
      if (tt.audio) tracks_.push_back({tt.id, tt.name, tt.source, tt.mute, tt.volumeDb, tt.pan, midi::audioPieces(tt)});
  });
  wanted_ = !tracks_.empty();
  if (reelFolder != folder_) {
    folder_ = reelFolder;
    tape_.setFolder(folder_);
    files_.clear();  // another reel: its own files
    playbackKey_.clear();
  }
  if (stream.device != device_) {
    device_ = stream.device;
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
  tape_.setSources(std::move(sources));

  // Takes whose files closed can load now.
  for (const auto& path : tape_.takeFinished()) {
    const auto name = path.filename().string();
    {
      std::lock_guard lock(writingMutex_);
      writing_.erase(name);
    }
    files_.erase(name);  // loaded again, whole
  }
  for (auto& [name, f] : files_)
    if (!f.ready && f.loading.valid() && f.loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      f.loaded = f.loading.get();
      f.ready = true;
      playbackKey_.clear();  // something more to play
    }
  for (const auto& t : tracks_)
    for (const auto& p : t.pieces) load(p.file);

  recording_ = std::move(recording);
  publishPlayback(stream.instrumentsPair);
  fallMeters();
  tape_.idle();
}

void RecorderAudio::load(const std::string& file) {
  if (folder_.empty() || files_.contains(file)) return;
  {
    std::lock_guard lock(writingMutex_);
    if (writing_.contains(file)) return;
  }
  auto& f = files_[file];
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
  const double master = masterDb_ <= -60.0 ? 0.0 : std::pow(10.0, masterDb_ / 20.0);
  std::string key = std::format("{}|{:.4f}|", pair, master);
  for (const auto& t : tracks_) {
    meters.push_back(t.id);
    if (t.mute || std::ranges::contains(recording_, t.id)) continue;
    for (const auto& p : t.pieces) {
      auto it = files_.find(p.file);
      if (it == files_.end() || !it->second.ready || !it->second.loaded.sound) continue;
      // Volume, and pan: a mono take is placed (constant power, so it is as loud in the middle
      // as at a side); a stereo one is balanced (the other side turned down).
      const double gain = master * (t.volumeDb <= -60.0 ? 0.0 : std::pow(10.0, t.volumeDb / 20.0));
      const double pan = std::clamp(t.pan, -1.0, 1.0);
      double l = 1, r = 1;
      if (it->second.loaded.sound->channels == 1) {
        const double angle = (pan + 1.0) * std::numbers::pi / 4.0;
        l = std::cos(angle) * std::numbers::sqrt2;  // 1 at the middle: as recorded
        r = std::sin(angle) * std::numbers::sqrt2;
      } else {
        l = pan > 0 ? 1.0 - pan : 1.0;
        r = pan < 0 ? 1.0 + pan : 1.0;
      }
      clips.push_back({it->second.loaded.sound, p.fileStart, p.from, p.to, static_cast<float>(gain * l), static_cast<float>(gain * r),
                       static_cast<int>(meters.size()) - 1});
      key += std::format("{}@{:.6f}:{:.6f}-{:.6f}x{:.4f}/{:.4f};", p.file, p.fileStart, p.from, p.to, gain * l, gain * r);
    }
  }
  if (key == playbackKey_) return;
  playbackKey_ = key;
  tape_.setPlayback(std::move(clips), pair, std::move(meters));
}

float RecorderAudio::level(const std::string& track) const {
  auto it = levels_.find(track);
  return it == levels_.end() ? 0.0f : it->second;
}

void RecorderAudio::fallMeters() {
  // Peak hold with a fall of about 20 dB a second (at 60 frames a second). Once a frame, here,
  // so the view and the controllers read the same levels.
  for (const auto& t : tracks_) {
    auto& in = levels_[t.id];
    in = std::max(tape_.takeLevel(t.id), in * 0.93f);
    auto& play = playLevels_[t.id];
    play = std::max(tape_.takePlayLevel(t.id), play * 0.93f);
  }
  masterShown_ = std::max(tape_.takeMasterLevel(), masterShown_ * 0.93f);
}

const std::vector<float>* RecorderAudio::peaks(const std::string& file) const {
  auto it = files_.find(file);
  return it == files_.end() || !it->second.ready ? nullptr : &it->second.loaded.peaks;
}

float RecorderAudio::playLevel(const std::string& track) const {
  auto it = playLevels_.find(track);
  return it == playLevels_.end() ? 0.0f : it->second;
}

const audio::Sound* RecorderAudio::sound(const std::string& file) const {
  auto it = files_.find(file);
  return it == files_.end() || !it->second.ready ? nullptr : it->second.loaded.sound.get();
}

std::string RecorderAudio::problem(const std::string& track) const {
  auto it = problems_.find(track);
  return it == problems_.end() ? std::string{} : it->second;
}

}  // namespace tormix::desktop
