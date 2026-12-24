#pragma once
// Software instruments in the app (docs/PLUGINS.md, "The rack"): keeps the loaded VST3
// instruments in line with the rig, plays them into the audio interface, lets go of the
// interface while a DAW has the devices, saves each one's sound next to the rig, and draws
// the "Add a software instrument" window, the list in the Instruments window and the
// plug-ins' own editor windows.

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "tormix/audio/devices.hpp"
#include "tormix/audio/plugins.hpp"
#include "tormix/audio/preset_info.hpp"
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
  // Unloads every instrument without saving its sound; update() loads what the rig has again,
  // from the files then there.
  void unloadAll();
  // Saves every loaded instrument's sound into Plugins/<id>.vstpreset and points the rig at
  // it. Returns true when the rig changed.
  bool saveStates(midi::Rig& rig);
  // A sound slot's snapshot of an instrument: its whole sound saved to `file`, or loaded
  // back from it. Main thread.
  std::expected<void, std::string> saveSound(const std::string& id, const std::filesystem::path& file) {
    return rack_.saveState(id, file);
  }
  std::expected<void, std::string> loadSound(const std::string& id, const std::filesystem::path& file);
  // An editor was closed since the last call (its sound may have changed: save).
  bool takeStatesChanged() { return std::exchange(statesChanged_, false); }
  // The name of the sound an instrument's saved state holds for a MIDI channel (1-16), when
  // the plug-in keeps it there in a form Tormix reads (D16 Group's: one sound; HALion Sonic's:
  // the program in that channel's slot); "" otherwise. Follows each save of its state (an
  // editor closed, the rig saved) and each sound loaded.
  [[nodiscard]] std::string stateName(const std::string& id, int channel) const;

  // The sound browser: an instrument's preset files with their tags (search, filter columns),
  // each loaded as it is chosen (arrow keys audition). hasPresets: it has any (read once).
  [[nodiscard]] bool hasPresets(const midi::SoftInstrument& si);
  void openBrowser(const midi::SoftInstrument& si);
  bool drawBrowser(midi::Rig& rig);  // true: a preset was loaded (the rig changed)
  void panic() { rack_.panic(); }
  // The recorder's audio: played inside the stream; `needed` keeps the stream open (with the
  // interface's inputs) even without instruments. Set before update().
  void setRecorder(audio::AudioTape* tape, bool needed);
  // The open stream, for the recorder: its device ("" = closed) and inputs.
  [[nodiscard]] std::string streamDevice() const { return rack_.output().isOpen() ? rack_.output().device() : std::string{}; }
  [[nodiscard]] int streamInputs() const { return rack_.output().inputChannels(); }
  [[nodiscard]] int streamChannels() const { return rack_.output().isOpen() ? rack_.output().channels() : 0; }
  // Each output channel's peak since the last call (audio::Output::takeChannelPeaks).
  [[nodiscard]] std::vector<float> takeOutputPeaks() { return rack_.output().takeChannelPeaks(); }
  void detach(midi::Engine& engine);  // before the engine goes

  // A copy of an instrument for an export (docs/EXPORT.md, "Master"): loaded offline at
  // `rate`, with the sound the playing one has now. Main thread; free it on the main thread.
  std::expected<std::unique_ptr<audio::Instrument>, std::string> loadOffline(const midi::SoftInstrument& si, unsigned rate);
  [[nodiscard]] unsigned streamRate() const { return rack_.output().isOpen() ? rack_.output().rate() : 0; }

  [[nodiscard]] bool loaded(const std::string& id) const { return rack_.has(id); }
  [[nodiscard]] std::filesystem::path loadedPreset(const std::string& id) const { return rack_.loadedPreset(id); }
  [[nodiscard]] std::string problem(const std::string& id) const;  // why it isn't playing; "" = fine
  [[nodiscard]] std::string audioText() const;
  // The open device's latency from the driver (0 when closed), and whether the instruments
  // are switched off for it.
  [[nodiscard]] const audio::Latency& latency() const { return latency_; }
  [[nodiscard]] bool overLimit() const { return overLimit_; }
  [[nodiscard]] std::string shortStatus() const;  // "Audio 2.7 ms · CPU 12%", or why there's none
  [[nodiscard]] const std::string& status() const { return status_; }

  // The "Add a software instrument" window. Returns the instrument to add (the caller puts
  // it in the rig; update() loads it).
  std::optional<midi::SoftInstrument> drawAddWindow(bool* open, const midi::Rig& rig, const AudioTarget& target);
  void openEditor(const midi::SoftInstrument& si);
  // A newly added instrument: its window opens as soon as it has loaded (and the rack gets
  // its picture, when it ships none).
  void openWhenLoaded(const std::string& id) { openOnLoad_.insert(id); }
  // Where an instrument plays (its pair), as a combo: for the track's Output card. True when
  // changed.
  bool pairCombo(const char* id, int& first, const AudioTarget& target, float width);
  [[nodiscard]] static std::string pairName(int first, const AudioTarget& target);

  // The rack, right of the MIDI page (like Cubase's): the instruments stacked as cards with a
  // picture of each (its own snapshot, or a card in a colour of its own); audio status and
  // settings on top, Add at the bottom.
  struct RackResult {
    std::optional<std::string> remove;  // the instrument to remove
    bool add = false;                   // "Add an instrument" pressed
    bool changed = false;               // the rig changed (pair, preset, audio settings)
  };
  RackResult drawRack(midi::Rig& rig, const AudioTarget& target, float width, float height);
  std::function<void()> openAudioSettings;  // the rack's gear
  bool drawAudioSettingsPublic(midi::Rig& rig, const AudioTarget& target) { return drawAudioSettings(rig, target); }
  // The sounds the instrument names itself for the part on `channel` (1-16), as a sound list
  // like a hardware module's (program; bank select MSB past 128); nullptr when it names none.
  [[nodiscard]] const midi::InstrumentProfile* soundList(const std::string& id, int channel);
  // A program change switches its sounds (named or not).
  [[nodiscard]] bool takesProgramChange(const std::string& id, int channel) const;
  // Its presets as menu items (in an open popup or combo); loads the one picked. True when
  // one was loaded.

 private:
  struct Failure {
    std::string key;  // what failed to load (file + id + pair): retried when it changes
    std::string error;
  };
  [[nodiscard]] static std::string specKey(const midi::SoftInstrument& si);
  void startScan(bool rescan);
  void closeEditor(const std::string& id);
  bool pairItems(int& first, const AudioTarget& target);  // menu items: the pairs
  // Device, buffer, latency, how busy the audio thread is. True when a setting changed.
  bool drawAudioSettings(midi::Rig& rig, const AudioTarget& target);

  audio::Rack rack_;
  audio::Latency latency_;      // the open device's, from the driver
  bool overLimit_ = false;      // instruments switched off: too slow
  double limitMs_ = 0;
  [[nodiscard]] std::string latencyText() const;
  audio::AudioTape* recorder_ = nullptr;
  bool recorderNeeded_ = false;
  std::filesystem::path rigFolder_;
  bool enabled_ = true;
  bool attached_ = false;
  bool wasPaused_ = false;
  unsigned loadedRate_ = 0, loadedFrames_ = 0;  // what the loaded instruments are set up for
  audio::Output::Settings opened_;                // what the output was opened with
  std::map<std::string, std::filesystem::path> reloadState_;  // sounds saved to load back
  std::string device_;
  std::chrono::steady_clock::time_point retryAudioAt_{};
  std::chrono::steady_clock::time_point rateCheckAt_{};  // when to compare the device's rate with the stream's
  std::string audioError_;
  // The device chosen in Settings > Audio isn't there (unplugged, swapped for another): the
  // interface whose mixer Tormix shows instead, until it is back. Looked at every two seconds.
  bool chosenMissing_ = false;
  std::chrono::steady_clock::time_point chosenCheckAt_{};
  std::map<std::string, Failure> failed_;
  std::string status_;
  bool statesChanged_ = false;
  mutable std::map<std::string, audio::StateSounds> stateSounds_;  // by instrument: what its saved state names

  // The browser: for which instrument, its search and filters; each instrument's preset files
  // and each file's tags (read once; again when the browser opens).
  std::string browserFor_;
  bool browserOpen_ = false, browserScroll_ = false;
  std::array<char, 64> browserSearch_{};
  std::array<std::string, 4> browserFilter_;  // category, instrument, character, style ("" = all)
  std::map<std::string, std::vector<std::filesystem::path>> presetFiles_;
  std::map<std::filesystem::path, audio::PresetInfo> presetInfo_;
  const std::vector<std::filesystem::path>& presetFiles(const midi::SoftInstrument& si, bool rescan = false);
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

  // The rack's pictures (GL textures), by plug-in; tried once.
  struct Picture {
    unsigned texture = 0;
    float width = 0, height = 0;
    bool tried = false;
  };
  std::map<std::string, Picture> pictures_;
  const Picture& picture(const midi::SoftInstrument& si);
  // Plug-ins that ship no picture: Tormix takes one of its window when first opened.
  [[nodiscard]] static std::filesystem::path capturedPicture(const std::string& pluginId);
  struct PendingPicture {
    std::chrono::steady_clock::time_point due;
    std::string pluginId;
  };
  std::map<std::string, PendingPicture> pendingPictures_;  // by instrument id
  void takePictures();
  struct ReadyPictures {  // shared with capture threads, which may answer late
    std::mutex mutex;
    std::vector<std::string> ids;
    void add(std::string id) {
      std::lock_guard lock(mutex);
      ids.push_back(std::move(id));
    }
    std::vector<std::string> take() {
      std::lock_guard lock(mutex);
      return std::exchange(ids, {});
    }
  };
  std::shared_ptr<ReadyPictures> picturesReady_ = std::make_shared<ReadyPictures>();
  std::map<std::string, float> levels_;  // the rack's meters, falling

  std::set<std::string> openOnLoad_;
  std::map<std::string, PluginWindow*> editors_;
  std::vector<PluginWindow*> closed_;  // closed by the user, to free
};

}  // namespace tormix::desktop
