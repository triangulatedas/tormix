#pragma once
// Software instruments in the app (docs/VST3_PLAN.md, step 5): keeps the loaded VST3
// instruments in line with the rig, plays them into the audio interface, lets go of the
// interface while a DAW has the devices, saves each one's sound next to the rig, and draws
// the "Add a software instrument" window, the list in the Instruments window and the
// plug-ins' own editor windows.

#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "tormix/audio/plugins.hpp"
#include "tormix/audio/rack.hpp"
#include "tormix/midi/engine.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::desktop {

struct PluginWindow;

// The interface's outputs as the app's mixer knows them.
struct AudioPair {
  int first = 0;     // 0-based output
  std::string name;  // "USB 3/4", or the strip's name ("Spotify")
  bool usable = true;  // the interface mixes it (the Quantum in Analog + ADAT: USB 1-4 only)
  std::string why;     // when not usable
};
struct AudioTarget {
  std::string device;             // the audio device ("Quantum HD 8"); "" = the system output
  std::vector<AudioPair> pairs;   // empty = not known: any pair
};

class SoftSynths {
 public:
  // `rigFolder`: where the instruments' sounds are saved ("Plugins/"). enabled = false: no
  // audio at all (screenshots next to the real app).
  SoftSynths(std::filesystem::path rigFolder, bool enabled);
  ~SoftSynths();
  SoftSynths(const SoftSynths&) = delete;
  SoftSynths& operator=(const SoftSynths&) = delete;

  // Every frame: loads what the rig has and isn't loaded, unloads what it no longer has,
  // follows output pairs, and opens or closes the audio output (closed while `paused`, i.e.
  // a DAW has the devices, and while there are no instruments).
  void update(const midi::Rig& rig, midi::Engine& engine, const AudioTarget& target, bool paused);
  // Saves every loaded instrument's sound into Plugins/<id>.vstpreset and points the rig at
  // it. Returns true when the rig changed.
  bool saveStates(midi::Rig& rig);
  // An editor was closed since the last call (its sound may have changed: save).
  bool takeStatesChanged() { return std::exchange(statesChanged_, false); }
  void panic() { rack_.panic(); }
  void detach(midi::Engine& engine);  // before the engine goes

  [[nodiscard]] bool loaded(const std::string& id) const { return rack_.has(id); }
  [[nodiscard]] std::string problem(const std::string& id) const;  // why it isn't playing; "" = fine
  [[nodiscard]] std::string audioText() const;  // "Quantum HD 8 · 48 kHz · 2.7 ms", or why not
  [[nodiscard]] const std::string& status() const { return status_; }

  // The "Add a software instrument" window. Returns the instrument to add (the caller puts
  // it in the rig; update() loads it).
  std::optional<midi::SoftInstrument> drawAddWindow(bool* open, const midi::Rig& rig, const AudioTarget& target);
  // The rig's instruments, for the Instruments window: pair, sound, editor, remove. Returns
  // the id to remove, if the user asked.
  std::optional<std::string> drawList(midi::Rig& rig, const AudioTarget& target, bool* changed);
  void openEditor(const midi::SoftInstrument& si);
  // The sounds the instrument names itself for the part on `channel` (1-16), as a sound list
  // like a hardware module's (program; bank select MSB past 128); nullptr when it names none.
  [[nodiscard]] const midi::InstrumentProfile* soundList(const std::string& id, int channel);
  // A program change switches its sounds (named or not).
  [[nodiscard]] bool takesProgramChange(const std::string& id, int channel) const;
  // Its presets as menu items (in an open popup or combo); loads the one picked. True when
  // one was loaded.
  bool presetItems(midi::SoftInstrument& si);

 private:
  struct Failure {
    std::string key;  // what failed to load (file + id + pair): retried when it changes
    std::string error;
  };
  [[nodiscard]] static std::string specKey(const midi::SoftInstrument& si);
  void startScan(bool rescan);
  void closeEditor(const std::string& id);
  bool pairCombo(const char* id, int& first, const AudioTarget& target, float width);
  // Device, buffer, latency, how busy the audio thread is. True when a setting changed.
  bool drawAudioSettings(midi::Rig& rig, const AudioTarget& target);

  audio::Rack rack_;
  std::filesystem::path rigFolder_;
  bool enabled_ = true;
  bool attached_ = false;
  bool wasPaused_ = false;
  unsigned loadedRate_ = 0, loadedFrames_ = 0;  // what the loaded instruments are set up for
  audio::Output::Settings opened_;                // what the output was opened with
  std::map<std::string, std::filesystem::path> reloadState_;  // sounds saved to load back
  std::string device_;
  std::chrono::steady_clock::time_point retryAudioAt_{};
  std::string audioError_;
  std::map<std::string, Failure> failed_;
  std::string status_;
  bool statesChanged_ = false;

  // Scanning (a background thread; the list is read under the mutex).
  mutable std::mutex scanMutex_;
  std::vector<audio::plugins::Plugin> scanned_;
  bool scanning_ = false, scannedOnce_ = false;
  std::string scanStatus_;
  std::jthread scanThread_;

  // The add window.
  std::array<char, 64> search_{};
  std::optional<audio::plugins::Plugin> chosen_;
  int addPair_ = -1;

  // Sound lists made from the instruments' program lists, by instrument and channel.
  struct SoundList {
    std::uint64_t version = 0;
    std::optional<midi::InstrumentProfile> profile;
  };
  std::map<std::pair<std::string, int>, SoundList> soundLists_;
  void forgetSounds(const std::string& id) {
    std::erase_if(soundLists_, [&](const auto& s) { return s.first.first == id; });
  }

  // The audio settings card.
  std::vector<audio::DeviceInfo> devices_;  // read when its list opens
  float shownPeak_ = 0.0f;                  // the busiest block of the last second
  std::chrono::steady_clock::time_point peakAt_{};

  std::map<std::string, PluginWindow*> editors_;
  std::vector<PluginWindow*> closed_;  // closed by the user, to free
};

}  // namespace tormix::desktop
