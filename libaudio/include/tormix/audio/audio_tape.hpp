#pragma once
// The recorder's audio (docs/RECORDER.md, "Audio"): records the audio tracks' inputs to
// WAV files and plays the tape's audio takes, inside the interface's stream (Rack calls
// process() on the audio thread).
//
// Threads:
// - main thread: sources, playback clips, the clock, loading sounds;
// - the tape (under its lock): start() and stop(), which only set things up and return;
// - the audio thread: process(), which copies inputs into ring buffers and mixes the clips;
// - a writer thread: empties the ring buffers into the files and closes them.
// The audio thread never locks, allocates or touches files. What it reads is published as
// snapshots that are freed only after it has moved past them.

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <stop_token>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tormix/platform/clock.hpp"

namespace tormix::audio {

// A sound file in memory: interleaved floats.
struct Sound {
  std::vector<float> samples;
  int channels = 1;
  unsigned rate = 48000;
  [[nodiscard]] std::size_t frames() const { return channels > 0 ? samples.size() / static_cast<std::size_t>(channels) : 0; }
};
// WAV files: 32-bit float when written; 16/24-bit PCM and 32-bit float when read.
std::shared_ptr<const Sound> loadWav(const std::filesystem::path& file);
// A WAV file's format and length, read from its header only (loadWav reads it all).
struct WavInfo {
  int channels = 0;
  unsigned rate = 0;
  std::uint64_t frames = 0;
  [[nodiscard]] double seconds() const { return rate > 0 ? static_cast<double>(frames) / rate : 0.0; }
};
std::optional<WavInfo> wavInfo(const std::filesystem::path& file);
// saveWav's error says what failed, with the file's path.
[[nodiscard]] std::expected<void, std::string> saveWav(const std::filesystem::path& file, const Sound& sound);
// The loudest level per 1/`perSecond` s (0..1), for drawing a waveform.
std::vector<float> peaks(const Sound& sound, double perSecond);

// A track's left and right gains on playback: its volume (-60 dB = off) times the master's;
// a mono take is placed by pan (constant power, 1 in the middle: as recorded), a stereo one
// balanced (the other side turned down).
std::pair<float, float> trackGains(double volumeDb, double pan, int channels, double masterDb = 0);

// The built-in click's sounds, by number: their names, and a sample `t` seconds into one
// (about -1..1, silent after kClickLength).
std::span<const char* const> clickSoundNames();
constexpr double kClickLength = 0.15;
float clickSample(int sound, double t);

class AudioTape {
 public:
  AudioTape();
  ~AudioTape();
  AudioTape(const AudioTape&) = delete;
  AudioTape& operator=(const AudioTape&) = delete;

  // ---- main thread ----
  // What an audio track records: one or two of the interface's inputs (0-based), or the
  // software instruments' pair (their sound before the tape is added).
  struct Source {
    std::string track;
    std::string name;          // for its file names ("Vocal")
    std::vector<int> inputs;   // 1 (mono) or 2 (stereo)
    int instrumentsPair = -1;  // >= 0: record this output pair instead (Tormix's instruments)
    bool operator==(const Source&) const = default;
  };
  void setSources(std::vector<Source> sources);
  void setFolder(std::filesystem::path folder);  // where takes are written (made when needed)
  // Where the tape is: `playing`, and at steady-clock seconds `wall` it was at `position`.
  void setClock(bool playing, double position, double wall);
  // What plays: pieces of sounds, by tape time, into output pair `pair`. Each piece fades in
  // and out over kFade at its ends (shorter for very short pieces), so take borders don't click.
  static constexpr double kFade = 0.005;
  struct Clip {
    std::shared_ptr<const Sound> sound;
    double fileStart = 0;  // the tape time of the sound's first sample
    double from = 0, to = 0;
    float left = 1, right = 1;  // gains into the pair (the track's volume and pan, the master)
    int meter = -1;             // which of the playback meters it shows on
  };
  // `meters`: names for the playback meters (the tracks), each clip's `meter` indexes them.
  void setPlayback(std::vector<Clip> clips, int pair, std::vector<std::string> meters = {});
  // A clip's fade at tape time t: 0 at its ends, 1 inside it.
  static float fadeAt(const Clip& clip, double t) {
    const double fade = std::min(kFade, (clip.to - clip.from) / 4);
    return fade > 0 ? static_cast<float>(std::clamp(std::min(t - clip.from, clip.to - t) / fade, 0.0, 1.0)) : 1.0f;
  }
  // The playback level of a track (0..1, the peak since the last call), after its fader;
  // and of the whole tape.
  float takePlayLevel(const std::string& meter);
  float takeMasterLevel() { return masterPeak_.exchange(0, std::memory_order_relaxed); }
  // The click (docs/RECORDER.md, "Tempo and the click"): a short tick on every beat while the
  // tape runs, the first beat of a bar higher, into output pair `pair`, mixed after the inputs
  // are recorded (so it is never on a take). The sections place the beats.
  // The tempo map as the click needs it: from `start` (tape time), a beat every `beatSeconds`,
  // `beats` a bar, the first numbered `firstBeat` (counted from 0:00; bars start there).
  struct ClickSection {
    double start = 0, beatSeconds = 0.5;
    long firstBeat = 0;
    int beats = 4;
    bool operator==(const ClickSection&) const = default;
  };
  struct Click {
    bool on = false;
    std::vector<ClickSection> sections{ClickSection{}};
    float gain = 0.5f;
    int pair = 2;
    int sound1 = 0, sound2 = 1;  // beat 1, the other beats (clickSoundNames)
    bool preview = false;        // tick with the tape stopped (listening to the sounds)
  };
  void setClick(const Click& c);
  // The stream's rate and latency (seconds, input + output), from the open stream.
  void setStream(unsigned rate, double latency);
  // The clock it reads (steady seconds); tests give one of their own. Set before use.
  using Clock = double (*)();
  void useClock(Clock now) { now_.store(now); }
  // An input meter per source (0..1, the peak since the last call).
  float takeLevel(const std::string& track);
  // Takes written and closed since the last call (their files can be loaded now). `error`:
  // what went wrong (the file couldn't be written, silence fills a stretch the disk was too slow
  // for or the stream was interrupted, its rate changed); empty when all is well.
  struct Finished {
    std::filesystem::path path;
    std::string error;
  };
  std::vector<Finished> takeFinished();
  // Main thread, every frame: frees what the audio thread no longer uses.
  void idle();

  // ARMED (docs/RECORDER.md, "ARMED"): while on, these tracks' inputs are kept for the last
  // `seconds` (steady-clock time), so a recording can start back in time. Empty: off.
  void setArmed(std::vector<std::string> tracks, double seconds);
  // Where the ARMED tracks among `tracks` sounded since `since` (steady-clock seconds): spans
  // where any was over kArmedThreshold, in 10 ms steps. Any thread.
  static constexpr float kArmedThreshold = 0.00316f;  // -50 dBFS
  [[nodiscard]] std::vector<std::pair<double, double>> armedSound(const std::vector<std::string>& tracks, double since) const;

  // ---- the tape ----
  // Records `tracks` from the next block on. `caughtFrom` (steady-clock seconds, NaN: none):
  // ARMED caught them from then on, so each file starts with what they played since then.
  void start(const std::vector<std::string>& tracks, double caughtFrom = NAN);
  struct Written {
    std::string track;
    std::string file;  // its name in the folder
    double fileStart = 0;
  };
  std::vector<Written> stop();
  [[nodiscard]] bool recording() const { return recording_.load(std::memory_order_relaxed) != nullptr; }

  // ---- audio thread ----
  void process(const float* in, int inChannels, float* out, int channels, int frames);

 private:
  struct Ring;
  struct Writer;
  struct PreBuffer;
  struct Sources {
    std::vector<Source> list;
    std::unique_ptr<std::atomic<float>[]> peaks;  // one per source
    std::vector<std::shared_ptr<PreBuffer>> pre;  // per source: ARMED's buffer, or null
  };
  void publishSources();  // under mutex_: sourceList_ and the ARMED buffers, to the audio thread
  std::vector<std::string> armedTracks_;          // under mutex_
  double armedSeconds_ = 0;
  unsigned armedRate_ = 0;
  std::map<std::string, std::shared_ptr<PreBuffer>> preBuffers_;  // under mutex_, by track
  struct Recording {
    std::vector<Writer*> writers;  // owned by writers_
    // Each writer's input, fixed for the take (the sources may change meanwhile): channels a
    // and b (-1: mono) of the input, or of the output (Tormix's instruments).
    struct Input {
      int a = -1, b = -1;
      bool fromOutput = false;
    };
    std::vector<Input> input;
    std::uint64_t seq = 0;         // the clock it starts with (a block on an older one waits)
  };
  struct Playback {
    std::vector<Clip> clips;
    int pair = 2;
    std::vector<std::string> meterNames;
    std::unique_ptr<std::atomic<float>[]> meters;
  };
  std::atomic<float> masterPeak_{0};
  // The click: set by the main thread, read by the audio thread.
  std::atomic<bool> clickOn_{false};
  struct ClickMap {
    std::vector<ClickSection> sections;
  };
  std::atomic<ClickMap*> clickMap_{nullptr};
  std::vector<ClickSection> clickPublished_;  // the main thread's: what clickMap_ holds
  std::atomic<int> clickPair_{2};
  std::atomic<float> clickGain_{0.5f};
  std::atomic<int> clickSound1_{0}, clickSound2_{1};
  std::atomic<bool> clickPreview_{false};
  double previewPos_ = 0;  // the audio thread's: time on the listening click's own clock
  // The audio thread's: the beat last heard, and the tick sounding now.
  long lastBeat_ = 0;
  bool clickRunning_ = false;
  double tickT_ = -1;  // seconds into the tick; < 0: none
  int tickSound_ = 0;
  float tickAmp_ = 1;
  // One block of the stream; `heard`: when its first frame was (steady-clock seconds).
  struct Block {
    const float* in;
    int inChannels;
    float* out;
    int channels, frames;
    double rate, dur, heard;
  };
  // process() by part, on the audio thread.
  void followClock(bool playing, double dur);
  void record(const Recording& rec, const Block& b, double pos);
  void beginWriter(Writer& w, const Block& b, double pos);
  void meterSources(const Sources& src, const Block& block);
  static void keepArmed(PreBuffer& pre, const float* buf, int stride, int a, int b, const Block& block);
  void play(const Playback& pb, const Block& b, double at);
  void mixClip(const Playback& pb, const Clip& clip, double from, int n, double rate);
  void mixClick(double at, float* out, int channels, int frames, double rate);
  // A beat this close before where the click starts (the tape just started on it) still ticks.
  static constexpr double kClickCatchUp = 0.1;
  // The audio thread's: each playback meter's (track's) gains as they ramp to a new fader or
  // pan (no zipper noise), and the tape's own mix of a block (for its true master level).
  static constexpr int kRamped = 64;
  static constexpr int kMixFrames = 4096;
  std::array<std::array<float, 2>, kRamped> gain_{};
  std::array<bool, kRamped> gainSet_{};
  std::unique_ptr<float[]> mix_ = std::make_unique<float[]>(2 * kMixFrames);
  template <class T>
  struct Retired {
    std::unique_ptr<T> ptr;
    std::uint64_t after;  // freed once the audio thread finished this many blocks ...
    double until;         // ... or by this steady-clock time (the stream has stopped)
  };
  void writerLoop(std::stop_token stop);
  bool serviceWriter(Writer& w, std::vector<float>& chunk, bool leaving);
  void finish(std::unique_ptr<Recording> rec, std::vector<Written>& out);
  template <class T>
  void publish(std::atomic<T*>& slot, std::unique_ptr<T> next, std::vector<Retired<T>>& retired);

  std::atomic<Sources*> sources_{nullptr};
  std::atomic<Recording*> recording_{nullptr};
  std::atomic<Playback*> playback_{nullptr};
  std::vector<Retired<Sources>> retiredSources_;
  std::vector<Retired<Recording>> retiredRecordings_;
  std::vector<Written> unclaimed_;  // a recording another start() finished: the next stop() returns it
  std::vector<Retired<Playback>> retiredPlayback_;
  std::vector<Retired<ClickMap>> retiredClickMaps_;
  std::atomic<std::uint64_t> blocks_{0};

  // The clock, as the tape set it (a sequence number tells the audio thread it changed).
  std::atomic<bool> playing_{false};
  std::atomic<double> clockPos_{0}, clockWall_{0};
  std::atomic<std::uint64_t> clockSeq_{0};
  // The audio thread's own idea of where the tape is (it counts samples between changes).
  double audioPos_ = 0;
  std::uint64_t seenSeq_ = ~0ull;
  std::atomic<unsigned> rate_{48000};
  std::atomic<double> latency_{0};

  std::atomic<Clock> now_{&platform::steadySeconds};
  std::filesystem::path folder_;
  std::vector<Source> sourceList_;  // main thread's copy, for start()
  mutable std::mutex mutex_;        // writers_, finished_, sourceList_, folder_
  std::vector<std::unique_ptr<Writer>> writers_;
  std::vector<Finished> finished_;
  std::condition_variable_any wake_;
  std::jthread thread_;  // last: everything it uses exists before it starts
};

// Plays clips offline, as fast as it can (for export): tape time `from` to `to` at `rate`, into
// `channels` (1 or 2; mono sums both sides' gains / 2), with the same fades as playback.
Sound render(const std::vector<AudioTape::Clip>& clips, unsigned rate, double from, double to, int channels = 2);

}  // namespace tormix::audio
