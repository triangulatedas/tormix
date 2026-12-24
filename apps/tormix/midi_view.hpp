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
#include "tormix/midi/engine.hpp"
#include "add_device.hpp"
#include "controller_feedback.hpp"
#include "integra_link.hpp"
#include "controller_screen.hpp"
#include "cubase_names.hpp"
#include "recorder_audio.hpp"
#include "soft_synths.hpp"
#include "sysex_tool.hpp"
#include "tormix/midi/rig.hpp"
#include "tormix/midi/rig_transfer.hpp"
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
  void showSymbols() { showSymbols_ = true; }  // opens the selected track's symbol grid once
  void browseSelected() { browseSelected_ = true; }  // opens the selected track's sound browser once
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
  void setScreen(std::optional<NowPlaying> s) { feedback_.setScreen(std::move(s)); }
  // The audio interface as the mixer knows it: which USB pairs instruments can play into.
  void setAudioTarget(AudioTarget target) { audioTarget_ = std::move(target); }

  // The MIDI tracks, for the recorder: id, name, colour (0xRRGGBB, 0 = none), output.
  struct TrackSummary {
    std::string id, name, output;
    std::uint32_t color = 0;
    std::string kind;         // its symbol (midi::Track::kind)
    bool instrument = false;  // plays a software instrument (else a MIDI port, or nothing)
    std::string sound;        // the sound it plays, as the Sound card names it ("" = none chosen)
  };
  [[nodiscard]] std::vector<TrackSummary> trackSummaries();
  // The sound a track plays, as its Sound card names it: a patch or a module scene (hardware),
  // a sound from the plug-in's list or its preset (software). "" when none is chosen.
  [[nodiscard]] std::string soundSummary(const midi::Track& t);
  // A track's volume and pan (0..127; nullopt when its instrument has no such control), the
  // same ones the MIDI view's faders set: for the recorder's mixer.
  struct TrackMix {
    std::optional<int> volume, pan;
  };
  [[nodiscard]] std::optional<TrackMix> trackMix(const std::string& id) const;
  [[nodiscard]] int trackChannel(const std::string& id) const;  // the MIDI channel it plays on (midi::setupChannel)
  void setTrackVolume(const std::string& id, int volume);
  void setTrackPan(const std::string& id, int pan);
  void setTrackKind(const std::string& id, const std::string& kind);  // its symbol (the recorder sets it too)
  // Choose a track's sound in its instrument's browser: Tormix's (preset files), else the
  // plug-in's own window (HALion's has its own); its name follows from its saved state.
  void openSoundBrowser(const std::string& id);
  [[nodiscard]] std::uint32_t trackActivity(const std::string& id) const { return engine_.trackActivity(id); }
  // The recorder's tape machine, and the settings folder (where the rig and reels are).
  midi::Deck& deck() { return *deck_; }
  // The recorder's audio tracks (recorded and played in the instruments' stream).
  RecorderAudio& recorderAudio() { return recAudio_; }
  void setReelFolder(std::filesystem::path folder) { reelFolder_ = std::move(folder); }
  // The recorder's USB tracks of other apps: the loopback each records from (set by the app).
  void setLoopbacks(std::map<std::string, RecorderAudio::Stream::Loopback> l) { loopbacks_ = std::move(l); }
  // The mixer device whose interface the audio stream is open on ("" = none known).
  void setStreamMixer(std::string id) { streamMixer_ = std::move(id); }
  [[nodiscard]] const std::string& streamMixer() const { return streamMixer_; }
  [[nodiscard]] std::vector<float> takeOutputPeaks() { return soft_.takeOutputPeaks(); }
  [[nodiscard]] std::string streamDevice() const { return soft_.streamDevice(); }
  [[nodiscard]] double instrumentsLevelDb() const { return rig_.audio.levelDb; }  // Settings > Audio
  // The USB pair Tormix's instruments play into (0-based first channel: 2 = USB 3/4). Without
  // instruments: 3/4 (the click plays there), or 1/2 on an interface with only those.
  [[nodiscard]] int instrumentsPair() const {
    if (!rig_.instruments.empty()) return rig_.instruments.front().outputPair;
    const int channels = soft_.streamChannels();
    return channels > 0 && channels < 4 ? 0 : 2;
  }
  [[nodiscard]] std::filesystem::path settingsDir() const { return rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path(); }
  // Performances, for the X-Touch and keyboard shortcuts.
  [[nodiscard]] std::vector<std::string> performanceNames() const;
  [[nodiscard]] int currentPerformance() const { return rig_.currentPerformance; }
  [[nodiscard]] bool performanceModified() const { return rig_.performanceModified(); }
  void stepPerformance(int by);              // asks first when there are unsaved changes
  // For a reel's links (docs/SCENES.md, "Reels"): the rig as it is, loading a performance by name
  // (false: there is none; asks first about unsaved changes; the current one is not loaded
  // again: the reel's own check shows what differs), and putting a reel's copy of
  // the tracks back (the performance shows as changed), with its instruments' sounds.
  [[nodiscard]] const midi::Rig& rig() const { return rig_; }
  [[nodiscard]] bool started() const { return started_; }  // the ports are open, the rig applied
  // The MIDI ports connected now.
  [[nodiscard]] const std::vector<midi::PortInfo>& midiInputs() const { return engine_.inputs(); }
  [[nodiscard]] const std::vector<midi::PortInfo>& midiOutputs() const { return engine_.outputs(); }
  // The rig with its files and the connected ports, for a rig export (rig_transfer.hpp).
  [[nodiscard]] midi::RigTransfer exportRig() const;
  // Replaces the rig with an imported one (its ports already matched to the ones here) and
  // writes its files into the settings folder. This computer's audio settings stay. The rig
  // as it was is kept, with its sounds, as "rig before import.json".
  std::expected<void, std::string> importRig(midi::Rig rig, const std::map<std::string, std::string>& files);
  bool recallByName(const std::string& name);
  // The selected track, and selecting only that one (the recorder selects the same track).
  [[nodiscard]] const std::string& selectedTrackId() const { return selected_; }
  [[nodiscard]] std::uint32_t rigSaves() const { return rigSaves_; }  // counts each save of the rig
  void selectOnly(const std::string& id) {
    if (std::ranges::contains(rig_.tracks, id, &midi::Track::id)) selectTrack(id, false);
  }
  [[nodiscard]] bool recallPending() const { return pendingRecall_ >= 0; }  // waiting for "unsaved changes"
  void applyTracks(std::vector<midi::Track> tracks);
  // Tracks a reel was recorded with that the rig doesn't have now: added (after the others).
  void addTracks(std::vector<midi::Track> tracks);
  std::expected<void, std::string> saveInstrumentSound(const std::string& id, const std::filesystem::path& file) {
    return soft_.saveSound(id, file);
  }
  std::expected<void, std::string> loadInstrumentSound(const std::string& id, const std::filesystem::path& file);
  [[nodiscard]] bool instrumentLoaded(const std::string& id) const { return soft_.loaded(id); }
  void recallFromSurface(int index);
  // The selected track's sound, for a controller's jog wheel: its name and the sound (">"
  // first while browsing); browse by `delta` steps, then load what was browsed to.
  [[nodiscard]] std::pair<std::string, std::string> selectedSound() const;
  void browseSelectedSound(int delta, bool loadNow = false);  // loadNow: as it turns, whatever the setting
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
  void stopNaming();  // the naming assistant (Settings > MIDI) is closed: it listens no more
  std::optional<midi::MidiTrigger> takeLearned() { return engine_.takeLearned(); }
  [[nodiscard]] const midi::MidiTrigger* trigger(std::string_view command) const;
  // The command that the same message (input, kind, channel, number, held button) runs now, other than `except`; "" = none.
  [[nodiscard]] std::string triggerUser(const midi::MidiTrigger& t, std::string_view except) const;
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
  // The status line: what happened last, after the rig warning (which stays all session).
  [[nodiscard]] std::string status() const {
    return rigWarning_.empty() ? status_ : status_.empty() ? rigWarning_ : rigWarning_ + "     " + status_;
  }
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
  // Where a recorder track plays, for the master export (docs/EXPORT.md, "Master"): a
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
  // ---- Drawing: the MIDI page (midi_page.cpp) ----
  // Performances (saved setups) in the toolbar.
  void drawPerformances(Toolbar& tb);
  void drawPerformanceMenu(int cur, bool modified);
  void drawPerformanceName();
  void drawTrack(midi::Track& t, std::size_t index, std::size_t count, float height);
  // Its parts, top to bottom, then what goes over it.
  void drawStripHeader(midi::Track& t, std::size_t index, std::size_t count, float width);
  void drawStripButtons(midi::Track& t, float width);
  void drawStripMix(midi::Track& t, float width);
  void drawStripOverlays(const midi::Track& t, std::size_t index);
  void drawHeaderMenu(midi::Track& t, std::size_t index, std::size_t count);
  void drawAddStrip(float height);
  void drawKeyboard(float height);  // shared 88-key keyboard with each track's key range
  void drawKeyBars(float x0, float width, float height);  // x0, width: the keys'
  void drawKeys(float x0, float width);
  float keyboardHeight() const;

  // ---- Drawing: the track panel (midi_track_panel.cpp) ----
  void drawInspector(float height);  // the left panel: the selected track's settings
  void drawTrackSettings(midi::Track& t, float width);
  // Its parts, top to bottom.
  void drawTrackNameBar(midi::Track& t, float width);
  void drawInputCard(midi::Track& t, float width);
  void drawOutputCard(midi::Track& t, float width);
  void drawSoundSection(midi::Track& t, float width);
  void drawInstrumentSound(midi::Track& t, float width);  // the Sound card of a software instrument
  void drawStudioSet(midi::Track& t, const midi::InstrumentProfile& profile, float width);
  void drawLoadedParts(midi::Track& t, const midi::InstrumentProfile& profile, float width);
  void drawPatchPopup(midi::Track& t, const midi::InstrumentProfile* profile);
  void drawExpansions();
  void drawKeysCard(midi::Track& t, float width);
  void drawVelocityCard(midi::Track& t, float width);
  void drawFilterList(midi::Track& t);  // the Messages section: which kinds of message pass

  // ---- Drawing: Settings sections and windows (midi_settings.cpp) ----
  void drawUnsavedChanges();
  void drawPerformanceSwitch();  // in Settings > MIDI
  void drawClockOut();           // in Settings > MIDI
  void drawInstrumentsWindow();
  void drawDeviceRow(const midi::PortRef& ref);
  void drawNamingDialog();
  std::array<char, 40> supportedSearch_{};  // Settings > Controller: the search box

  // ---- The state (midi_view.cpp) ----
  void addTrack();
  // Click: select only this track. Cmd-click (additive): add or remove it, for a layer.
  // In play mode "Selected" the selection is what plays.
  void selectTrack(const std::string& id, bool additive);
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
  std::string streamMixer_;
  midi::Engine engine_;
  std::unique_ptr<midi::Deck> deck_ = std::make_unique<midi::Deck>(engine_);  // the recorder's tape; after the engine
  midi::Rig rig_;  // the UI's copy; the engine has its own
  IntegraLink integra_{engine_};  // the INTEGRA-7's expansions, Studio Sets, parts and level
  CubaseNames cubase_{rig_, engine_};  // Settings > MIDI: port labels to and from Cubase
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
  std::string rigWarning_;  // rig.json couldn't be read: said until Tormix quits

  // Structural edits are applied after the strips are drawn (they invalidate references).
  enum class Op { None, Duplicate, Delete, MoveLeft, MoveRight };
  Op pendingOp_ = Op::None;
  std::size_t pendingIndex_ = 0;
  void applyPendingOp();

  struct Light {
    std::uint32_t count = 0;
    double changedAt = -10.0;
  };
  std::map<std::string, Light> lights_;
  void forgetGoneTracks();  // per-track state of tracks no longer in rig_
  std::array<char, 64> search_{};
  std::array<char, 32> nameEdit_{};  // the track panel's name field
  std::array<char, 32> menuName_{};  // the one in a strip's right-click menu
  std::map<std::string, std::array<char, 40>> portNameBufs_;  // Settings > MIDI: the name fields
  // Controller profiles: built in, then the user's (Controllers/ next to the rig).
  std::vector<midi::ControllerProfile> controllers_;
  int controllersVersion_ = 0;                // bumped when controllers_ changes
  int controlsVersion_ = -1;                  // ... as the engine's controls were built from
  std::vector<midi::PortRef> controlInputs_;  // the inputs they were built for
  [[nodiscard]] std::filesystem::path controllersDir() const;
  void loadControllerProfiles();
  void updateControlInputs();  // every frame: what the engine keeps from playing, per controller
  void takeSoundKnob();        // every frame: a controller's sound knob and its push
  ControllerFeedback feedback_{engine_, controllers_};  // lights and screens on profiled controllers
  [[nodiscard]] NowPlaying nowPlaying() const;  // for controller screens: the performance, the selected track and its sound
  // The naming assistant.
  bool naming_ = false;
  midi::PortRef namingPort_;
  std::optional<midi::MidiTrigger> namingControl_;
  bool namingFocus_ = false;  // put the cursor in Name once, when a control comes in
  std::array<char, 40> namingName_{}, namingGroup_{};
  int namingKind_ = 0;
  void saveControlName();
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
  // A sound turned to, waiting for a push: its step in the list of that profile, on that output.
  struct PendingSound {
    int pos = 0;
    std::string profile;
    midi::Sink out;
  };
  std::map<std::string, PendingSound> instPending_;  // by track id
  // The step `t` has waiting; none once its list is another.
  [[nodiscard]] std::optional<int> pendingSound(const midi::Track& t, const std::vector<int>& steps) const;
  // Turning a track's sound (INST encoder, jog wheel). An INTEGRA-7 patch track first asks the
  // INTEGRA what that part plays now (it may have been changed on the device): the turn waits
  // for the answer, then steps from there.
  void turnSound(midi::Track& t, int delta, bool loadNow = false);
  void stepSound(midi::Track& t, int delta, bool loadNow = false);  // from what Tormix knows now
  int integraPart(const midi::Track& t) const;  // the part (1..16) on the track's channel; 0 = none known / not one
  struct HeldTurn {
    std::string track;
    int delta = 0;
    int part = 0;       // 0: all parts asked (which one is on the channel wasn't known)
    double askedAt = 0;
    bool loadNow = false;
  };
  std::optional<HeldTurn> heldTurn_;
  std::map<std::string, double> lastTurnAt_;  // track id -> when its sound was last turned
  void finishHeldTurn();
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
  bool showSymbols_ = false;
  bool browseSelected_ = false;
  bool showSysex_ = false;     // Tools > SysEx
  bool showInstruments_ = false;                  // Tools > Instruments
  bool showAddDevice_ = false;                    // its "Add a sound list" window
  AddDeviceWindow addDevice_;
  std::optional<midi::PortRef> instrumentsFocus_; // the device to highlight there
  SysexTool sysex_;
  // Imported instruments (sound import): files in Instruments/ next to the rig.
  [[nodiscard]] std::filesystem::path instrumentsDir() const;
  std::vector<midi::InstrumentProfile> loadInstruments();
  // A scene's name: imported, read from the device (INTEGRA-7 Studio Sets), else numbered.
  [[nodiscard]] std::string sceneName(const midi::InstrumentProfile& p, int index) const;
  std::string importInstrument(midi::InstrumentProfile profile, const std::string& devicePort);
  std::string selected_;       // id of the track shown in the left panel
  std::uint32_t rigSaves_ = 0;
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

  // Performances: requestRecall asks first when there are unsaved changes.
  void requestRecall(std::size_t index);
  void recallPerformance(std::size_t index);
  std::map<std::string, std::string> slotSound_;  // track id -> the slot snapshot it plays (until its sound changes)
  int pendingRecall_ = -1;       // waiting for "unsaved changes" answer
  enum class NameEdit { None, SaveNew, Rename } nameEditMode_ = NameEdit::None;
  std::array<char, 48> perfName_{};  // the name being typed (save as new, rename)
  bool loadedOnly_ = true;  // patch browser: hide patches of expansions that aren't loaded
};

}  // namespace tormix::desktop
