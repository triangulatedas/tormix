#pragma once
// The recorder's audio tracks in the app (docs/RECORDER.md, "Audio"): the tape's audio
// side (libmidi's TapeAudio) on top of libaudio's AudioTape. Each frame it works out where
// each audio track records from (an input of the interface by the mixer's label, or Tormix's
// own instruments), what plays back (the takes' files, loaded in the background) and tells
// the software instruments' stream that it needs the inputs.

#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/midi/deck.hpp"

namespace tormix::desktop {

class RecorderAudio : public midi::TapeAudio {
 public:
  static constexpr double kPeakRate = 100.0;  // waveform points per second

  // ---- the tape (its thread, under its lock) ----
  void start(const std::vector<std::string>& tracks, double at, std::optional<double> caughtFrom) override;
  std::vector<std::pair<double, double>> armedSound(const std::vector<std::string>& tracks, double since) override {
    return tape_.armedSound(tracks, since);
  }
  std::vector<Written> stop() override;
  void clock(bool playing, double position, double now) override { tape_.setClock(playing, position, now); }

  // ---- main thread ----
  struct Stream {
    std::string device;       // the open stream's device; "" = not open
    int inputs = 0;           // its inputs (0: opened without them)
    int instrumentsPair = 2;  // where Tormix's instruments play: recorded from there, and played back into it
    // USB tracks of other apps: the interface's loopback each is sent to by the app ("Loopback
    // 1", recorded like an input), or why it couldn't be. By track id.
    struct Loopback {
      std::string input, why;
    };
    std::map<std::string, Loopback> loopbacks;
    // Linux: other programs play into Tormix (computer_sound.hpp) on Play 1/2 of this device.
    bool computerOnFirstPair = false;
    // The mixer device (DeviceInfo::id) whose interface the stream is open on; "" = none known.
    // A track of another one's input ("in:<device>:<n>") can't record from this stream.
    std::string mixer;
  };
  // The mixer device an input track belongs to ("in:quantum-QT9:11" -> "quantum-QT9"); "" for others.
  [[nodiscard]] static std::string inputOwner(std::string_view trackId);
  // Every frame: follows the tape's audio tracks and the reel's folder.
  void update(midi::Deck& deck, const std::filesystem::path& reelFolder, const Stream& stream);
  // ---- the master export's real-time pass (docs/EXPORT.md, "Master"; main thread) ----
  // Inputs recorded besides the audio tracks, by ids that aren't on the tape ("export:1"),
  // resolved like an audio track's (problem(id) says why one can't record). They keep the
  // stream open with its inputs; level(id) meters them.
  struct Capture {
    std::string id, name, input;  // input: the mixer channel's hardware label ("In 5/6")
  };
  // Not ready until the next update() has made each one a source (the answer from before
  // would let the tape start with nothing recording).
  void setCapture(std::vector<Capture> capture) {
    capture_ = std::move(capture);
    captureReady_ = false;
  }
  // Every capture is a source now (after an update() that resolved them all).
  [[nodiscard]] bool captureReady() const { return captureReady_; }
  // Under the tape's lock (in Deck::edit), right after the tape starts; and after it stops.
  void startCapture(double at);
  std::vector<audio::AudioTape::Written> stopCapture();
  // Its files aren't all closed yet (after stopCapture()).
  [[nodiscard]] bool captureWriting() const { return !captureOpen_.empty(); }
  // What went wrong writing takes since the last call (for the status line).
  [[nodiscard]] std::vector<std::string> takeErrors() { return std::exchange(errors_, {}); }

  // The tape has audio tracks: the stream should be open, with its inputs.
  [[nodiscard]] bool wanted() const { return wanted_; }
  audio::AudioTape& tape() { return tape_; }

  // For the view: a track's input level (0..1, falling), a take file's waveform (kPeakRate
  // points a second, from its first sample; null until loaded), and why a track can't
  // record ("" = it can).
  [[nodiscard]] float level(const std::string& track) const;
  // Playback levels (0..1, falling): a track's after its fader, and the whole tape's.
  [[nodiscard]] float playLevel(const std::string& track) const;
  [[nodiscard]] float masterLevel() const { return masterShown_; }
  [[nodiscard]] const std::vector<float>* peaks(const std::string& file) const;
  [[nodiscard]] std::uint64_t loadedCount() const { return loadedCount_; }  // goes up as files finish loading
  [[nodiscard]] std::shared_ptr<const audio::Sound> sound(const std::string& file) const;  // null until loaded
  [[nodiscard]] std::string problem(const std::string& track) const;

 private:
  struct Loaded {
    std::shared_ptr<const audio::Sound> sound;
    std::vector<float> peaks;
  };
  struct File {
    std::future<Loaded> loading;
    Loaded loaded;
    bool ready = false;
  };
  struct Track {
    std::string id, name, source;
    bool mute = false;
    double volumeDb = 0, pan = 0;
    std::vector<midi::AudioPiece> pieces;
    std::vector<std::string> files;  // every take's file, the covered ones too (their rows show their waves)
  };
  // Where a track records from; sets `why` when it can't.
  audio::AudioTape::Source resolve(const Track& t, const Stream& stream, std::string& why);
  void load(const std::string& file);
  void publishPlayback(int pair);
  void fallMeters();  // once a frame
  double lastFall_ = 0;  // when fallMeters() last ran (steady seconds)

  audio::AudioTape tape_;
  std::filesystem::path folder_;
  std::uint64_t version_ = ~0ull;
  std::vector<Track> tracks_;
  std::vector<std::string> recording_;
  double masterDb_ = 0;
  bool wanted_ = false;
  std::string device_;
  std::vector<std::string> inputNames_;  // the device's inputs, as the system (or its mixer backend) names them
  unsigned namesVersion_ = 0;            // audio::cardChannelNamesVersion() when read
  std::map<std::string, std::string> problems_;
  std::map<std::filesystem::path, File> files_;  // by path: a file of another reel never stands in
  std::uint64_t loadedCount_ = 0;
  std::vector<std::future<Loaded>> retired_;      // loads of a reel no longer open, left to finish
  std::map<std::string, float> levels_;   // falling meters
  std::map<std::string, float> playLevels_;
  float masterShown_ = 0;
  // What was last published for playback (nullopt: publish again).
  struct Published {
    int pair = 0;
    std::vector<audio::AudioTape::Clip> clips;
    std::vector<std::string> meters;
  };
  std::optional<Published> published_;
  std::vector<Capture> capture_;
  bool captureReady_ = false;
  std::set<std::string> captureOpen_;     // capture files not closed yet
  std::vector<std::string> errors_;       // takeErrors()

  std::mutex writingMutex_;               // the tape's thread adds, the main thread removes
  std::set<std::string> writing_;         // files not closed yet: not loaded until they are
};

}  // namespace tormix::desktop
