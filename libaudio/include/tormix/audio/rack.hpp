#pragma once
// The software instruments that play: the audio output and the instruments loaded into it,
// each into its stereo pair (docs/VST3_PLAN.md, step 4).
//
// Threads: everything on the main thread, except send() (the MIDI thread) and the audio
// thread inside. Instruments can be added and removed while audio runs: the audio thread
// works from a snapshot of the list, and an instrument is destroyed only after the audio
// thread has moved past every snapshot that had it.

#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/instrument.hpp"
#include "tormix/audio/output.hpp"
#include "tormix/audio/soft_mixer.hpp"

namespace tormix::audio {

class Rack {
 public:
  Rack();
  ~Rack();
  Rack(const Rack&) = delete;
  Rack& operator=(const Rack&) = delete;

  // The audio output. Instruments are loaded at its rate and buffer; open it first. Closing
  // it (a DAW wants the interface) keeps the instruments loaded; they don't run until it opens
  // again (at the same rate; another rate needs them loaded again).
  std::expected<void, std::string> open(const Output::Settings& settings);
  void close();
  [[nodiscard]] const Output& output() const { return output_; }
  float takePeakLoad() { return output_.takePeakLoad(); }

  struct Spec {
    std::string id;                 // the rig's id for it
    std::filesystem::path file;     // .vst3
    std::string classId;
    int pair = 2;                   // first output, 0-based
    std::filesystem::path state;    // load this .vstpreset if it exists ...
    std::filesystem::path preset;   // ... else this one, else the plug-in's first preset
  };
  // Loads an instrument (replacing one with the same id). Needs the output open.
  std::expected<void, std::string> add(const Spec& spec);
  void remove(const std::string& id);
  void setPair(const std::string& id, int pair);
  [[nodiscard]] bool has(const std::string& id) const;
  [[nodiscard]] std::vector<std::string> ids() const;
  [[nodiscard]] Instrument* instrument(const std::string& id);  // main thread
  // The preset file add() loaded (the one given, or the plug-in's first); "" when it loaded
  // Tormix's saved state or nothing.
  [[nodiscard]] std::filesystem::path loadedPreset(const std::string& id) const;
  [[nodiscard]] const Instrument* instrument(const std::string& id) const;
  // Saves the instrument's sound and settings as a .vstpreset (the folder is made).
  std::expected<void, std::string> saveState(const std::string& id, const std::filesystem::path& file);

  // Main thread, each frame: lets the instruments tell their editors what changed.
  void idle();

  // MIDI thread: a message for an instrument; dropped when it isn't loaded.
  void send(const std::string& id, std::span<const std::uint8_t> bytes);
  void panic();

  // The recorder's audio: it hears the inputs and the instruments, and adds the tape's audio
  // (after the instruments, each block). Set or cleared on the main thread; the tape must
  // outlive the stream or be cleared first.
  void setTap(AudioTape* tap);

  // The instruments' level (dB) into the output, applied to their sum before the recorder
  // hears it. Any thread.
  void setLevelDb(double db);
  [[nodiscard]] static float gainOf(double db);

  // Off: the instruments are silent (the device's latency is over the limit). Any thread.
  void setInstrumentsOn(bool on) { instrumentsOn_.store(on, std::memory_order_relaxed); }
  [[nodiscard]] bool instrumentsOn() const { return instrumentsOn_.load(std::memory_order_relaxed); }

  // Tormix's software mixer for the device it plays on (docs/AUDIO_DEVICES_PLAN.md): when
  // there is one, everything Tormix plays goes in as its playback channels and the mixer
  // makes the outputs. Main thread, each frame: picks up a mixer that came or went.
  void syncMixer();
  [[nodiscard]] bool hostsMixer() const { return mixer_ != nullptr; }

 private:
  struct Entry {
    std::unique_ptr<Instrument> instrument;
    std::atomic<int> pair{2};
    std::filesystem::path preset;
  };
  struct Snapshot {
    std::vector<std::pair<Instrument*, const std::atomic<int>*>> list;
  };
  // Main thread: a new snapshot for the audio thread; frees the old one (and `gone`, an entry
  // that left it) once the audio thread can't be using them.
  void publish(std::unique_ptr<Entry> gone = {});
  struct Parked {  // what a stalled stream may still be using, until it has run `after` blocks
    std::uint64_t after = 0;
    std::unique_ptr<Snapshot> snapshot;
    std::unique_ptr<Entry> entry;
    std::shared_ptr<SoftMixer> mixer;
  };
  std::vector<Parked> parked_;
  void render(const float* in, int inChannels, float* out, int channels, int frames);
  std::atomic<float> gain_{1.0f};
  std::atomic<bool> instrumentsOn_{true};
  // Until the audio thread has finished two more blocks; when it stalls (no callbacks for a
  // while), gives up and returns the block count to wait for instead.
  [[nodiscard]] std::optional<std::uint64_t> waitBlocks();
  std::shared_ptr<SoftMixer> mixer_;
  std::atomic<SoftMixer*> mixerRt_{nullptr};
  unsigned mixerGen_ = ~0u;
  std::vector<float> play_;  // what Tormix plays, before the mixer (audio thread)

  Output output_;
  std::map<std::string, std::unique_ptr<Entry>> entries_;  // main thread changes it under sendMutex_
  mutable std::mutex sendMutex_;                           // the MIDI thread reads entries_ under it
  std::atomic<Snapshot*> snapshot_{nullptr};
  std::atomic<std::uint64_t> blocks_{0};                   // audio callbacks finished
  std::atomic<AudioTape*> tap_{nullptr};
};

}  // namespace tormix::audio
