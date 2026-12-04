#pragma once
// The MIDI view: a settings panel for the selected track, DAW-style MIDI track strips that
// route keyboards to sound modules. Routing runs in midi::Engine on the MIDI thread;
// this view edits a copy of the rig and hands every change to the engine.

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "tormix/midi/controllers.hpp"
#include "tormix/midi/input_help.hpp"
#include "tormix/midi/deck.hpp"
#include "tormix/midi/cubase.hpp"
#include "tormix/midi/engine.hpp"
#include "add_device.hpp"
#include "controller_screen.hpp"
#include "recorder_audio.hpp"
#include "soft_synths.hpp"
#include "sysex_tool.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/rig.hpp"
#include "tormix/midi/screen.hpp"
#include "tormix/surface/xtouch.hpp"
#include "ui_common.hpp"

namespace tormix::desktop {

class MidiView {
 public:
  // midi = false: no MIDI ports are opened (screenshots while the real app plays).
  explicit MidiView(std::filesystem::path rigFile, bool midi = true);
  ~MidiView();
  MidiView(const MidiView&) = delete;
  MidiView& operator=(const MidiView&) = delete;

  void update();  // ports appearing/disappearing, autosave; every frame
  // Windows that stay open on every page (the SysEx utility).
  void drawWindows();
  void showSysex() { showSysex_ = true; }
  // The Settings window's sections this view draws (no window of their own).
  enum class SettingsPage { Midi, Audio };
  std::function<void(SettingsPage)> openSettings;  // set by the app: opens Settings at a page
  // The mixer's scenes, set by the app (links: a performance can name one to recall with it):
  // their names (empty: the mixer has none) and recalling one.
  struct MixerScenes {
    std::function<std::vector<std::string>()> names;
    std::function<void(const std::string&)> recall;
  } mixerScenes;
  void drawMidiSettings();        // All MIDI In, port names (and Cubase), performance switch
  void drawAudioSettings();       // software instruments: device, buffer, how it's doing
  void drawControllerOptions();   // its X-Touch options (INST encoder)
  [[nodiscard]] float textScale() const { return settingsScale_; }
  void setTextScale(float scale);  // the track panel's text
  void showInstruments() { showInstruments_ = true; }
  void showAddDevice() { showInstruments_ = showAddDevice_ = true; }
  // A firmware update is being sent (Tools > SysEx): leave the controller alone meanwhile.
  [[nodiscard]] bool updatingFirmware() const { return sysex_.updatingFirmware(); }
  void drawToolbar(Toolbar& tb);
  void drawBody(float height);
  void panic();
  // While a DAW uses the devices: no routing (see midi::Engine::setPaused), and the software
  // instruments let go of the audio interface.
  void setPaused(bool paused) {
    engine_.setPaused(paused);
    paused_ = paused;
  }
  // What controller screens show instead of the MIDI tracks (the mixer view's); nullopt:
  // the performance, the selected track and its sound.
  void setScreen(std::optional<NowPlaying> s) { screenOverride_ = std::move(s); }
  // The audio interface as the mixer knows it: which USB pairs instruments can play into.
  void setAudioTarget(AudioTarget target) { audioTarget_ = std::move(target); }

  // The MIDI tracks, for the recorder: id, name, colour (0xRRGGBB, 0 = none), output.
  struct TrackSummary {
    std::string id, name, output;
    std::uint32_t color = 0;
  };
  [[nodiscard]] std::vector<TrackSummary> trackSummaries() const;
  // A track's volume and pan (0..127; nullopt when its instrument has no such control), the
  // same ones the MIDI view's faders set: for the recorder's mixer.
  struct TrackMix {
    std::optional<int> volume, pan;
  };
  [[nodiscard]] std::optional<TrackMix> trackMix(const std::string& id) const;
  void setTrackVolume(const std::string& id, int volume);
  void setTrackPan(const std::string& id, int pan);
  [[nodiscard]] std::uint32_t trackActivity(const std::string& id) const { return engine_.trackActivity(id); }
  // The recorder's tape machine, and the settings folder (where the rig and reels are).
  midi::Deck& deck() { return *deck_; }
  // The recorder's audio tracks (recorded and played in the instruments' stream).
  RecorderAudio& recorderAudio() { return recAudio_; }
  void setReelFolder(std::filesystem::path folder) { reelFolder_ = std::move(folder); }
  // The recorder's USB tracks of other apps: the loopback each records from (set by the app).
  void setLoopbacks(std::map<std::string, RecorderAudio::Stream::Loopback> l) { loopbacks_ = std::move(l); }
  [[nodiscard]] double instrumentsLevelDb() const { return rig_.audio.levelDb; }  // Settings > Audio
  // The USB pair Tormix's instruments play into (0-based first channel: 2 = USB 3/4).
  [[nodiscard]] int instrumentsPair() const { return rig_.instruments.empty() ? 2 : rig_.instruments.front().outputPair; }
  [[nodiscard]] std::filesystem::path settingsDir() const { return rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path(); }
  // Performances, for the X-Touch and keyboard shortcuts.
  [[nodiscard]] std::vector<std::string> performanceNames() const;
  [[nodiscard]] int currentPerformance() const { return rig_.currentPerformance; }
  [[nodiscard]] bool performanceModified() const { return rig_.performanceModified(); }
  void stepPerformance(int by);              // asks first when there are unsaved changes
  // For a reel's links (docs/SCENES_PLAN.md): the rig as it is, loading a performance by name
  // (false: there is none; asks first about unsaved changes), and putting a reel's copy of
  // the tracks back (the performance shows as changed), with its instruments' sounds.
  [[nodiscard]] const midi::Rig& rig() const { return rig_; }
  bool recallByName(const std::string& name);
  [[nodiscard]] bool recallPending() const { return pendingRecall_ >= 0; }  // waiting for "unsaved changes"
  void applyTracks(std::vector<midi::Track> tracks);
  std::expected<void, std::string> saveInstrumentSound(const std::string& id, const std::filesystem::path& file) {
    return soft_.saveSound(id, file);
  }
  std::expected<void, std::string> loadInstrumentSound(const std::string& id, const std::filesystem::path& file);
  [[nodiscard]] bool instrumentLoaded(const std::string& id) const { return soft_.loaded(id); }
  void recallFromSurface(int index);
  // The selected track's sound, for a controller's jog wheel: its name and the sound (">"
  // first while browsing); browse by `delta` steps, then load what was browsed to.
  [[nodiscard]] std::pair<std::string, std::string> selectedSound() const;
  void browseSelectedSound(int delta);
  void loadSelectedSound();         // at once, like a pedal (the SAVE LED warns)
  void savePerformance();                    // Update, when there are changes
  // Commands (keys, controller buttons) on the selected track.
  void stepTrack(int by);
  void togglePlayMode();
  void toggleMuteSelected();
  void toggleSoloSelected();
  void transposeSelected(int semitones);
  // The controller help: while on, the inputs' messages only say what they would do.
  void setInspecting(bool on) { engine_.setInspecting(on); }
  std::vector<midi::InputHelp> takeInspected();
  [[nodiscard]] std::string trackName(const std::string& id) const;
  // The learned trigger a message from `port` presses (a free surface button's command).
  [[nodiscard]] const midi::MidiTrigger* triggerOn(std::string_view port, const midi::Message& m) const;
  // MIDI learn for commands (Settings > Commands).
  void startLearn() { engine_.setLearning(true); }
  void stopLearn() { engine_.setLearning(false); }
  std::optional<midi::MidiTrigger> takeLearned() { return engine_.takeLearned(); }
  [[nodiscard]] const midi::MidiTrigger* trigger(std::string_view command) const;
  void setTrigger(const std::string& command, std::optional<midi::MidiTrigger> t);  // nullopt: none
  [[nodiscard]] std::string triggerLabel(const midi::MidiTrigger& t) const;
  // Short, for a table cell: the control's name from its controller's profile ("MPC: Track
  // Select"), else the message ("C#0 · ch 1").
  [[nodiscard]] std::string triggerShort(const midi::MidiTrigger& t) const;
  // Settings > Controller: controllers with a profile, and naming the controls of any input.
  void drawControllerProfiles();
  // What Tormix has for a port's controller: "X-Touch driver", "MPC profile"; "" for none.
  [[nodiscard]] std::string controllerTag(const midi::PortRef& port) const;
  // Settings > Controller: the controllers Tormix knows, connected or not.
  void drawSupportedControllers(const std::vector<std::string>& connectedSurfaces);  // surface model ids
  // Lights on profiled controllers: a control with a learned command glows dim, lit when its
  // command is on (the app answers for its own commands; MIDI ones here).
  std::function<bool(std::string_view command)> commandIsOn;
  // The recorder's Record mark on a track (by track id): shown and toggled in the track header.
  std::function<bool(const std::string& trackId)> recordMarked;
  std::function<void(const std::string& trackId)> toggleRecordMark;
  [[nodiscard]] bool midiCommandOn(std::string_view command) const;
  std::vector<std::string> takeCommandRequests() { return engine_.takeCommandRequests(); }
  void openSelectedInstrument();  // its instrument's own window (software instruments)
  void clearSolos();
  void toggleTrackPanel() { showInspector_ = !showInspector_; saveUiPrefs(); }
  void toggleRack() { showRack_ = !showRack_; saveUiPrefs(); }
  void toggleKeyboard() { showKeyboard_ = !showKeyboard_; saveUiPrefs(); }
  [[nodiscard]] const std::string& status() const { return status_; }
  // For the status bar: the software instruments' audio ("Audio 2.7 ms · CPU 12%"); "" without any.
  [[nodiscard]] std::string audioStatus() const { return rig_.instruments.empty() ? std::string{} : soft_.shortStatus(); }

  // The X-Touch: the tracks as surface strips, what the user did on it, and which tracks it
  // shows (marked on the strips; count 0 = none).
  [[nodiscard]] std::vector<surface::SurfaceStrip> surfaceStrips(surface::EncoderMode mode) const;
  void applySurface(const surface::SurfaceAction& a);
  // Which tracks the surfaces show: (first, count) per surface on the MIDI tracks page.
  void setSurfaceRanges(std::vector<std::pair<int, int>> ranges) { surfaceRanges_ = std::move(ranges); }

  // Sound slots (the KeyLab's select buttons in slot mode, in the MIDI view and the
  // recorder): the selected track's 8 sounds (a performance stores them with its tracks);
  // a software instrument's as a snapshot of its sound. Store (the same again clears),
  // recall; each returns a status line.
  [[nodiscard]] bool soundSlotStored(int slot) const;
  [[nodiscard]] bool soundSlotPlaying(int slot) const;  // the selected track plays the slot's sound now
  std::string storeSoundSlot(int slot);
  std::string recallSoundSlot(int slot);
  // A program's name on a track's instrument (its sound list), else "Prog 13".
  [[nodiscard]] std::string programName(const std::string& track, int bankMsb, int bankLsb, int program) const;
  // Where a recorder track plays, for the master export (docs/EXPORT_PLAN.md, step 3): a
  // software instrument (its id) or a MIDI output (a hardware device), on which channel, and
  // what sets its sound up first (bank, program, volume, pan).
  struct TrackSound {
    std::string instrument;  // a software instrument's id
    std::string device;      // else the MIDI output's name; both "" = it plays nowhere
    std::string deviceName;  // the user's name for that output, else its own
    int channel = 0;         // 1-16: every message on it; 0 = as recorded
    std::vector<midi::Message> setup;
  };
  [[nodiscard]] TrackSound trackSound(const std::string& track) const;
  // A private copy of a software instrument, loaded offline with its sound as it is now. Main
  // thread (also to free it).
  std::expected<std::unique_ptr<audio::Instrument>, std::string> loadOffline(const std::string& instrument, unsigned rate);
  [[nodiscard]] unsigned audioRate() const { return soft_.streamRate(); }
  // Where a hardware device (by its MIDI output's name) comes back into the interface.
  // Levels devices take over MIDI where documented (today the INTEGRA-7's Master Level), for
  // the calibration: the port, the value once read, and where its sound comes back.
  struct MidiLevel {
    std::string port, name;
    std::optional<int> value;  // nullopt until the device has answered
    int max = 127;
    std::string returnChannel;  // "in:<device id>:<n>", "" = not set (Recorder > track > return)
  };
  [[nodiscard]] std::vector<MidiLevel> midiLevels() const;
  void setMidiLevel(const std::string& port, int value);
  void readMidiLevels();  // ask again (it may have been turned on the device)
  [[nodiscard]] midi::DeviceReturn deviceReturn(const std::string& port) const {
    const auto* r = rig_.deviceReturn(port);
    return r ? *r : midi::DeviceReturn{port, {}, {}};
  }
  void setDeviceReturn(midi::DeviceReturn r);

 private:
  void drawInspector(float height);  // the left panel: the selected track's settings
  std::array<char, 40> supportedSearch_{};  // Settings > Controller: the search box
  void drawTrackSettings(midi::Track& t, float width);

  // The port's name, right-click to rename; greyed when not connected.
  void portLabel(midi::Direction d, const midi::PortRef& ref, bool isConnected, const std::string& extraTip);
  void drawCubaseFrom();  // popup: take the port names from Cubase (with undo)
  void drawCubaseTo();    // popup: write Tormix's port names into Cubase
  std::optional<std::vector<midi::PortName>> namesBeforeImport_;  // to undo the last import
  void drawTrack(midi::Track& t, std::size_t index, std::size_t count, float height);
  void drawAddStrip(float height);
  void drawKeyboard(float height);  // shared 88-key keyboard with each track's key range
  float keyboardHeight() const;
  void drawSoundSection(midi::Track& t, float width);
  void drawPatchPopup(midi::Track& t, const midi::InstrumentProfile* profile);
  void drawFilterList(midi::Track& t);  // the Messages section: which kinds of message pass
  void drawHeaderMenu(midi::Track& t, std::size_t index, std::size_t count);
  void addTrack();
  // Click: select only this track. Cmd-click (additive): add or remove it, for a layer.
  // In play mode "Selected" the selection is what plays.
  void selectTrack(const std::string& id, bool additive);
  // INTEGRA-7: find out which expansions are loaded (a few seconds, in the background).
  void runIntegraCheck();
  void startIntegraCheck();
  void readIntegraParts();  // asks for the loaded Studio Set's name and its 16 parts
  void drawStudioSet(midi::Track& t, const midi::InstrumentProfile& profile, float width);
  [[nodiscard]] bool patchUnavailable(const midi::InstrumentProfile* profile, const midi::Patch& p) const;
  // Lit for a moment after `counter` changes; `key` names the light.
  bool lit(const std::string& key, std::uint32_t counter);
  void changed() { changed_ = true; }
  void commit();  // after drawing: hand the edited rig to the engine, schedule a save
  void save();

  // The recorder's audio: before the engine and the deck, so it outlives the tape that calls it
  // and the stream that plays it.
  RecorderAudio recAudio_;
  std::filesystem::path reelFolder_;
  std::map<std::string, RecorderAudio::Stream::Loopback> loopbacks_;
  midi::Engine engine_;
  std::unique_ptr<midi::Deck> deck_ = std::make_unique<midi::Deck>(engine_);  // the recorder's tape; after the engine
  midi::Rig rig_;  // the UI's copy; the engine has its own
  // Software instruments (VST3); after the engine, so they go first (detached in ~MidiView).
  SoftSynths soft_;
  AudioTarget audioTarget_;
  bool paused_ = false;
  bool showAddSoft_ = false;           // "Add a software instrument"
  std::string addSoftFor_;             // the track whose Output asked for it ("" = none)
  std::string lastSoftStatus_;
  void removeSoftInstrument(const std::string& id);
  std::filesystem::path rigFile_;
  std::optional<midi::Rig> loaded_;  // read at start, applied once the ports are open
  bool started_ = false;
  bool changed_ = false;
  bool dirty_ = false;
  bool rigLoadFailed_ = false;  // rig.json couldn't be read: kept aside, its slot sounds kept
  std::chrono::steady_clock::time_point changedAt_{};
  std::string status_;

  // Structural edits are applied after the strips are drawn (they invalidate references).
  enum class Op { None, Duplicate, Delete, MoveLeft, MoveRight };
  Op pendingOp_ = Op::None;
  std::size_t pendingIndex_ = 0;

  struct Light {
    std::uint32_t count = 0;
    double changedAt = -10.0;
  };
  std::map<std::string, Light> lights_;
  std::vector<midi::CubaseSetup> cubaseSetups_;  // found when a From/To Cubase menu opens
  void forgetGoneTracks();  // per-track state of tracks no longer in rig_
  std::array<char, 64> search_{};
  std::array<char, 32> nameEdit_{};
  std::array<char, 40> portNameEdit_{};
  std::map<std::string, std::array<char, 40>> portNameBufs_;  // Settings > MIDI: the name fields
  // Controller profiles: built in, then the user's (Controllers/ next to the rig).
  std::vector<midi::ControllerProfile> controllers_;
  int controllersVersion_ = 0;                // bumped when controllers_ changes
  int controlsVersion_ = -1;                  // ... as the engine's controls were built from
  std::vector<midi::PortRef> controlInputs_;  // the inputs they were built for
  [[nodiscard]] std::filesystem::path controllersDir() const;
  void loadControllerProfiles();
  // The naming assistant.
  bool naming_ = false;
  midi::PortRef namingPort_;
  std::optional<midi::MidiTrigger> namingControl_;
  std::array<char, 40> namingName_{}, namingGroup_{};
  int namingKind_ = 0;
  void saveControlName();
  struct LitControl {
    midi::PortRef out;
    midi::MidiTrigger trigger;
    midi::Light level = midi::Light::Off;
  };
  std::map<std::string, LitControl> lit_;  // lights Tormix set, by port/message
  void updateLights();
  void lightsOff();
  // Controller screens (the MPC's): what plays, by output port name. Drawn when it changes,
  // at most every kScreenInterval; forgotten while a DAW has the devices.
  struct ControllerScreen {
    midi::PortRef out;
    midi::screen::Bitmap shown;
    std::chrono::steady_clock::time_point nextAt{};
  };
  static constexpr auto kScreenInterval = std::chrono::milliseconds(100);
  std::map<std::string, ControllerScreen> screens_;
  std::optional<NowPlaying> screenOverride_;
  void updateScreens();
  void screensOff();
  void useSuggested(const midi::ControllerProfile& p, const midi::PortRef& in);
  std::vector<std::pair<int, int>> surfaceRanges_;
  // INST encoder: the sounds a track steps through (patches whose expansion is loaded, or
  // Studio Sets), where it is, and a sound turned to but not loaded yet (when loading
  // waits for a push).
  [[nodiscard]] std::vector<int> soundSteps(const midi::Track& t) const;  // patch indexes or scene numbers
  [[nodiscard]] int soundPosition(const midi::Track& t, const std::vector<int>& steps) const;
  [[nodiscard]] std::string soundName(const midi::Track& t, int step) const;
  void setSound(midi::Track& t, int step);
  // The INST encoder: the sound it shows (the one turned to but not loaded yet, when pending),
  // the position it turns to from there, and loading the pending one.
  struct ShownSound {
    int pos = -1;  // in the steps; -1 = none
    bool pending = false;
  };
  [[nodiscard]] ShownSound shownSound(const midi::Track& t, const std::vector<int>& steps) const;
  [[nodiscard]] int turnedSound(const midi::Track& t, const std::vector<int>& steps, int delta) const;
  void loadPendingSound(midi::Track& t);
  std::map<std::string, int> instPending_;  // track id -> step index waiting for a push
  bool instLoadOnPush_ = false;             // X-Touch INST: false = change the sound right away
  bool showKeyboard_ = true;
  int screenNote_ = -1;  // the on-screen key being played (-1: none)
  int keyboardFrame_ = 0;  // the ImGui frame the keyboard was last drawn in
  bool showRack_ = true;  // the software instruments' rack, right of the strips
  bool showInspector_ = true;  // the track settings panel, left
  float settingsScale_ = 0.9f;  // text size of the settings panel
  [[nodiscard]] std::filesystem::path uiPrefsFile() const;
  void loadUiPrefs();
  void saveUiPrefs();
  bool showSysex_ = false;     // Tools > SysEx
  bool showInstruments_ = false;                  // Tools > Instruments
  bool showAddDevice_ = false;                    // its "Add a device" window
  AddDeviceWindow addDevice_;
  std::optional<midi::PortRef> instrumentsFocus_; // the device to highlight there
  void drawInstrumentsWindow();
  SysexTool sysex_;
  // Imported instruments (sound import): files in Instruments/ next to the rig.
  [[nodiscard]] std::filesystem::path instrumentsDir() const;
  std::vector<midi::InstrumentProfile> loadInstruments();
  // A scene's name: imported, read from the device (INTEGRA-7 Studio Sets), else numbered.
  [[nodiscard]] std::string sceneName(const midi::InstrumentProfile& p, int index) const;
  std::string importInstrument(midi::InstrumentProfile profile, const std::string& devicePort);
  // This frame's incoming SysEx, taken once from the engine and shared by its users (the
  // INTEGRA-7 checks, the SysEx utility).
  std::vector<midi::Engine::Received> frameSysex_;
  std::string selected_;       // id of the track shown in the left panel
  [[nodiscard]] const midi::Track* selectedTrack() const;  // nullptr: none selected
  [[nodiscard]] midi::Track* selectedTrack() { return const_cast<midi::Track*>(std::as_const(*this).selectedTrack()); }
  std::set<std::string> sceneMode_;  // tracks switched to "Studio Set" before one is chosen
  std::set<std::string> splitMode_;  // tracks switched to "Split" while still on the whole keyboard
  struct KeyLearn {
    std::string track;  // set while waiting for the lowest/highest key to be played
    int first = -1;     // the first key played
  } learn_;
  int dragFrom_ = -1;   // keyboard: the key a range drag started on
  void learnKeys();     // every frame: notes played while learning a key range

  // Performances (saved setups). requestRecall asks first when there are unsaved changes.
  void drawPerformances(Toolbar& tb);
  void requestRecall(std::size_t index);
  void recallPerformance(std::size_t index);
  void drawPerformanceSwitch();  // in the MIDI ports window
  void drawClockOut();           // in the MIDI ports window
  void drawUnsavedChanges();
  std::map<std::string, std::string> slotSound_;  // track id -> the slot snapshot it plays (until its sound changes)
  int pendingRecall_ = -1;       // waiting for "unsaved changes" answer
  enum class NameEdit { None, SaveNew, Rename } nameEditMode_ = NameEdit::None;
  std::array<char, 48> perfName_{};  // the key-range keyboard under the strips
  bool loadedOnly_ = true;  // patch browser: hide patches of expansions that aren't loaded

  struct IntegraCheck {
    enum class State { NotConnected, Waiting, Checking, Done } state = State::NotConnected;
    midi::PortRef in, out;
    std::size_t next = 0;           // expansion being asked about
    double askedAt = 0;
    std::set<std::string> loaded;   // expansion ids
    std::set<std::string> found;    // while checking
    // Studio Sets: names (read once), and the loaded one's parts (read again after a change).
    std::vector<std::string> studioSets;               // 64 once read; empty until then
    std::string currentSet;                            // name of the loaded Studio Set
    std::array<std::optional<midi::integra::Part>, 16> parts{};
    double partsDueAt = -1;                            // when to read the parts; -1 = not due
    std::vector<midi::Message> outbox;                 // requests, sent a few ms apart (it drops bursts)
    double levelSetAt = -10.0;                         // when the Master Level was last set (ImGui time)
    std::optional<int> masterLevel;                    // System Master Level, once read
    bool masterAsked = false;
    double sentAt = 0;
  } integra_;
};

}  // namespace tormix::desktop
