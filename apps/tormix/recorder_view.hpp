#pragma once
// The recorder view (docs/RECORDER.md): a tape machine for MIDI and audio tracks. Tracks
// are swim lanes with time running right; below them, the selected track larger (a piano
// roll, or the waveform). The tape itself is the MIDI side's Deck (libmidi deck.hpp); the
// view draws a copy of it and sends every change there. Reels are saved a second after a
// change, in the projects folder (Settings > General; ~/Music/Tormix). Audio tracks record through the app's
// RecorderAudio (recorder_audio.hpp), which the view asks for waveforms and levels.

#include <chrono>
#include <cstdint>
#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

#include <imgui.h>

#include "tormix/midi/deck.hpp"
#include "tormix/audio/encode.hpp"
#include "tormix/audio/find_notes.hpp"
#include "tormix/audio/instrument.hpp"
#include "tormix/midi/reel.hpp"
#include "tape_export.hpp"
#include "ui_common.hpp"

namespace tormix::desktop {

class RecorderView {
 public:
  // A MIDI track of the rig, as the recorder shows it.
  struct MidiTrackRef {
    std::string id, name, output;  // output: where it plays ("INTEGRA-7 part 1", "The Grand 3")
    std::uint32_t color = 0;       // 0xRRGGBB, 0 = none
    std::string kind;              // its symbol ("keys", "guitar"...; "" = none)
    bool instrument = false;       // a software instrument (else a MIDI port, or no output)
    std::string sound;             // the sound it plays ("" = none chosen)
    bool operator==(const MidiTrackRef&) const = default;
  };
  void setMidiTracks(const std::vector<MidiTrackRef>& tracks);
  // The tape machine, and where reels are kept. Without a deck the view shows nothing.
  void setDeck(midi::Deck* deck, std::filesystem::path reelsFolder);
  // Where reels are kept (Settings > General): moves every reel (and the recorder's settings)
  // from the folder now to `to` and goes on there. "" when done, else why not (nothing moved).
  std::string moveReels(const std::filesystem::path& to);
  [[nodiscard]] const std::filesystem::path& reelsFolderRoot() const { return reelsDir_; }

  void drawToolbar(Toolbar& tb);
  void drawBody(float height);
  // The transport (commands, keys, controllers).
  void playStop();
  void stop();  // stop; when stopped, back to the start
  void record();
  void toggleArmed();
  void home();
  void wind(double seconds);
  void windStep(int dir);              // << >>: 5 s, or a bar in bars
  // << >> as buttons: a move at once, then, while held, again and again: 2 a second, faster
  // until 10 a second (like a held key). With Shift to the song's start / end, with Option
  // to the marker before / after. `keys`: held on the keyboard (let go when no key is down).
  enum class WindTo : std::uint8_t { Step, End, Marker };
  void windPress(int dir, WindTo to, bool keys = false);
  void windRelease() { windDir_ = 0; }
  void selectNamed(std::string name) { selectName_ = std::move(name); }  // once its tracks are there (screenshots)
  void windTo(int dir, WindTo to);     // one move
  void jog(int clicks, bool fine);     // the jog wheel: half a second (fine 0.05), or a beat (fine a 16th)
  void toggleBars();                   // the reel in seconds (free) or in bars and beats
  // Zoom in (factor > 1) or out around the playhead, keeping it where it is on screen.
  void zoomBy(double factor);
  // A line for the status bar.
  void note(std::string text) { status_ = std::move(text); }
  void locate(double seconds);
  // The export window; `kind` ("master", "mix", "stems", "midi", "cubase"; "" = as last).
  void openExport(const std::string& kind = {}) {
    showExport_ = true;
    if (kind == "master") exportKind_ = ExportKind::Master;
    else if (kind == "mix") exportKind_ = ExportKind::Mix;
    else if (kind == "stems") exportKind_ = ExportKind::Stems;
    else if (kind == "midi") exportKind_ = ExportKind::Midi;
    else if (kind == "cubase") exportKind_ = ExportKind::Project;
  }
  // Project settings, at a page ("reel", "tempo", "click").
  void openProject(const std::string& page = "tempo") {
    projectPage_ = page == "reel" ? ProjectPage::Reel : page == "click" ? ProjectPage::Click : ProjectPage::Tempo;
    showProject_ = true;
  }
  // Tempo and time signature (docs/RECORDER.md, "Tempo and the click"): a guide; the click on and off; tap tempo.
  [[nodiscard]] const midi::TapeTempo& tempo() const { return tempo_; }
  void setTempo(midi::TapeTempo t);  // by value: callers pass *pendingTempo_, which it resets
  void toggleClick();
  void tapTempo(int bar = 0);  // the tempo at the playhead (bar 0), or from `bar`
  void undo();  // the last take or edit
  void redo();
  // Follows the tape (and saves the reel after a change); call once a frame.
  void update(double dt);
  bool saveNow();  // false: it could not be written (the status says why)
  // Save by hand (Cmd+S, the X-Touch WRITE): the reel, and what it plays with now (tracks, sounds, mix).
  void saveByHand();
  // Ends a take being recorded (it joins the reel), then saves: before the reel goes away.
  // False: the reel could not be written.
  bool stopAndSave();
  [[nodiscard]] const std::string& status() const { return status_; }
  // The open reel's MIDI tracks that hold a recording: id and name (the rig's, else the reel's).
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> recordedMidiTracks() const;
  // What the lower dock shows, for the status bar ("Vocal · waveform · 0:12 recorded").
  [[nodiscard]] std::string info() const;

  [[nodiscard]] bool playing() const { return playing_; }
  [[nodiscard]] bool recording() const { return recording_; }
  [[nodiscard]] bool armed() const { return armed_; }
  [[nodiscard]] double position() const { return std::max(0.0, playhead_); }
  // Seconds to the punch-in, in a pre-roll (0 when not in one).
  [[nodiscard]] double preRollLeft() const { return countdown_; }
  // The left and right markers (at the playhead, or at a time) and the loop between them.
  void setLeft(std::optional<double> at = std::nullopt);
  void setRight(std::optional<double> at = std::nullopt);
  void toggleLoop();
  void gotoLeft();
  void gotoRight();
  [[nodiscard]] bool looping() const { return markers_.loop; }
  void punch();     // punch in, or out when recording
  void punchIn();
  void punchOut();
  // Two things per track (docs/RECORDER.md, "Tracks"):
  // - on tape: it is a track in the recorder; its recordings live there. MIDI tracks always
  //   are (the MIDI view decides which exist); audio tracks are added and removed on purpose.
  // - Record (the red dot): it records when you press Record. Taking it off removes nothing.
  [[nodiscard]] bool onTape(const std::string& id) const;
  [[nodiscard]] bool hasRecording(const std::string& id) const;
  [[nodiscard]] bool recordMarked(const std::string& id) const;
  void toggleRecordMark(const std::string& id);
  void addAudio(const std::string& id, const std::string& name, const std::string& source);
  void removeTrack(const std::string& id);  // an audio track, with what it holds
  void renameAudio(const std::string& id, const std::string& name);
  // The tracks for the control surfaces, as the lanes show them (top to bottom).
  struct SurfaceTrack {
    std::string id, name, source;
    bool audio = false;
    std::uint32_t color = 0;  // 0xRRGGBB
    bool mute = false, record = false, selected = false;
    double volumeDb = 0, pan = 0;  // audio
  };
  [[nodiscard]] bool started() const { return started_; }  // the latest reel is loaded, if there is one
  [[nodiscard]] std::vector<SurfaceTrack> surfaceTracks() const;
  void setVolume(const std::string& id, double db);  // audio: playback volume (-60 = off .. +6)
  void setPan(const std::string& id, double pan);    // audio: -1 .. 1
  void toggleMute(const std::string& id);
  void select(const std::string& id) { selected_ = id; }
  // The audio channels that can be added (the app's mixer channels), for "+ Audio track".
  struct AudioChoice {
    std::string id, name, source;
  };
  std::function<std::vector<AudioChoice>()> audioChoices;
  // The reel's folder (its takes' files are there); empty before a reel is open.
  [[nodiscard]] std::filesystem::path reelFolder() const {
    return reelName_.empty() || reelsDir_.empty() ? std::filesystem::path{} : reelsDir_ / reelName_;
  }
  // The audio side: a take file's waveform (kPeakRate points a second from its first sample;
  // null until loaded); in CaptureSide, a track's input level (0..1), why it can't record
  // ("" = it can), and the master's real-time pass (hardware recorded back through the interface).
  struct AudioSide : tape_export::CaptureSide {
    std::function<const std::vector<float>*(const std::string& file)> peaks;
    std::function<std::uint64_t()> loadedCount;  // goes up as take files finish loading (their waveforms)
    // A take file's samples (interleaved), for drawing the wave itself when zoomed in.
    struct Samples {
      const float* data = nullptr;
      std::size_t frames = 0;
      int channels = 1;
      double rate = 48000;
    };
    std::function<Samples(const std::string& file)> samples;
    // The take file itself, for finding its notes in the background (null until loaded).
    std::function<std::shared_ptr<const audio::Sound>(const std::string& file)> sound;
    // Playback levels (0..1) after the fader: a track's, and the whole tape's.
    std::function<float(const std::string& track)> playLevel;
    std::function<float()> masterLevel;
    // What went wrong writing takes (a file that couldn't be written, silence where the disk
    // was too slow), since the last call.
    std::function<std::vector<std::string>()> takeErrors;
  } audio;
  // MIDI tracks in the mixer: their volume and pan are the MIDI view's (0..127; nullopt when
  // the instrument has none), and their activity (a counter that goes up per message).
  struct MidiSide {
    struct Mix {
      std::optional<int> volume, pan;
    };
    std::function<std::optional<Mix>(const std::string& track)> mix;
    std::function<void(const std::string& track, int volume)> setVolume;
    std::function<void(const std::string& track, int pan)> setPan;
    std::function<int(const std::string& track)> channel;  // the MIDI channel it plays on
    std::function<void(const std::string& track, const std::string& kind)> setKind;  // its symbol (midi::Track::kind)
    std::function<void(const std::string& track)> openSound;  // its instrument's sound browser (or window)
    std::function<std::uint32_t(const std::string& track)> activity;
    // A program's name on a track's instrument ("Prog 13" when it has no list).
    std::function<std::string(const std::string& track, int bankMsb, int bankLsb, int program)> programName;
    // For the master export: where a track plays (tape_export::TrackSound); a private copy of a
    // software instrument, loaded offline (main thread); the audio stream's rate (0 = closed).
    using Sound = tape_export::TrackSound;
    std::function<Sound(const std::string& track)> sound;
    // The MIDI view's selected track (what the keyboard plays in play mode "Selected"), and
    // selecting one there: the two views select the same MIDI track.
    std::function<std::string()> selected;
    std::function<void(const std::string& track)> select;
    std::function<std::expected<std::unique_ptr<audio::Instrument>, std::string>(const std::string& instrument, unsigned rate)>
        loadOffline;
    std::function<unsigned()> rate;
    std::function<double()> instrumentsDb;  // the instruments' level (Settings > Audio), as they play live
    // Where a hardware device comes back into the interface (a mixer channel's id and its
    // hardware label; "" = not set), and setting it (saved in the rig).
    using Return = tape_export::DeviceReturn;
    std::function<Return(const std::string& device)> deviceReturn;
    std::function<void(const std::string& device, const Return& r)> setDeviceReturn;
  } midiSide;
  void setMasterDb(double db);
  [[nodiscard]] double masterDb() const { return masterDb_; }
  // Links (docs/SCENES.md, "Reels"), set by the app: recording started on the reel in `dir` (note
  // what it is recorded with); the user opened the reel in `dir` (load what it was recorded with).
  struct Links {
    std::function<void(const std::filesystem::path& dir)> recordingStarted;
    std::function<void(const std::filesystem::path& dir)> opened;
    std::function<void(const std::filesystem::path& dir)> saved;  // stopAndSave: before another reel opens, at quit
  } links;
 private:
  bool wasRecording_ = false;
  struct Note {
    double start = 0, length = 0;
    int pitch = 60, velocity = 100;
  };
  struct Track {
    enum class Kind : std::uint8_t { Midi, Audio } kind = Kind::Midi;
    std::string id, name, source;
    std::uint32_t color = 0;  // 0xRRGGBB, 0 = by kind
    std::string symbol;       // MIDI: what it plays ("keys"...; "" = none chosen)
    bool instrument = false;  // MIDI: plays a software instrument
    bool noOutput = false;    // MIDI: plays nowhere yet
    std::string sound;        // MIDI: the sound it plays ("" = none chosen)
    bool record = false, mute = false, hidden = false;
    double volumeDb = 0, pan = 0;  // audio: playback level and pan
    std::vector<Note> notes;   // MIDI: what plays
    struct Box {               // a take: where it shows, its pre-recording, its own notes
      int id = 0;
      double begin = 0, end = 0, pre = 0;
      double from = 0, to = 0;  // all it recorded, also what trimming hides
      std::vector<Note> notes;
      std::string file{};       // audio: its sound file, and the tape time of its first sample
      double fileStart = 0;
      int clip = 0, lane = 1;   // its clip, and its take lane there (lane 1 is take 1 in every clip)
    };
    std::vector<Box> takes;    // the oldest first
    struct Clip {              // a clip: all its takes together
      int id = 0;
      double begin = 0, end = 0;
    };
    std::vector<Clip> clips;
    int lanes = 1;             // take lanes: the most takes a clip has
    std::vector<float> peaks;  // audio: the level 0..1 per 1/kPeakRate s
    std::vector<midi::AudioPiece> pieces;  // audio: what plays, for drawing the wave zoomed in
    int lowPitch = 48, highPitch = 72;  // MIDI: the notes' range, for drawing
    // MIDI: the control lane (shown, what it shows), what the track holds, and its control
    // data (everything but notes) as it plays.
    bool controlLane = false;
    midi::ControlKind controlShow;
    std::vector<midi::ControlKind> kinds;
    std::vector<midi::TapeEvent> controls;
  };
  static constexpr double kPeakRate = 100.0;

  midi::Deck* deck_ = nullptr;
  std::filesystem::path reelsDir_;
  std::string reelName_;
  bool started_ = false;
  std::uint64_t tapeVersion_ = ~0ull, savedVersion_ = 0;
  std::chrono::steady_clock::time_point saveAt_{}, firstUnsaved_{};
  std::vector<midi::TapeTrack> tape_;  // a copy of the deck's tape, as of tapeVersion_
  std::vector<std::pair<std::string, std::vector<midi::TapeEvent>>> take_;  // being recorded
  std::size_t takeEvents_ = 0;  // its events, when copied
  double takeStart_ = 0;
  // Audio tracks being recorded, and their waveforms so far (from the meters, kPeakRate
  // points a second from liveStart_), shown until the takes' files have loaded.
  std::vector<std::string> recAudio_;
  std::map<std::string, std::vector<float>> live_;
  double liveStart_ = 0;
  void followLive();
  // Under the lanes: the selected track larger (Sound) or the tape's mixer (Mixer).
  enum class Lower : std::uint8_t { Sound, Mixer } lower_ = Lower::Sound;
  void drawMixer(ImVec2 a, ImVec2 b);
  std::map<std::string, std::pair<std::uint32_t, double>> activity_;  // MIDI: counter, when it last moved
  [[nodiscard]] std::vector<float> audioPeaks(const midi::TapeTrack& tt) const;
  // Zoomed in far enough, the wave itself from a file's samples (tape time x..y, moved by
  // `shift`), between y0 and y1; false when it can't (not loaded, or zoomed out).
  bool drawWave(ImDrawList* dl, const std::string& file, double fileStart, double x, double y, double shift, float y0, float y1,
                ImU32 c, float x0, float clipA, float clipB) const;
  std::map<std::string, float> meters_;  // audio tracks' input levels, this frame
  std::vector<MidiTrackRef> refs_;       // the rig's MIDI tracks
  std::vector<Track> tracks_;          // the lanes shown
  bool lanesDirty_ = true;
  // While drawing, the lanes stay as they are (what is drawn points into them): an edit made then
  // shows from the next update().
  bool drawing_ = false;
  bool relane_ = true;             // only the lanes to draw again (names, colours, waveforms), nothing to save
  std::uint64_t lanesLoaded_ = ~0ull;  // audio.loadedCount() the lanes were drawn with
  int hiddenCount_ = 0;
  std::string selected_;
  std::string syncedSelected_, syncedMidiSelected_;  // as last matched with the MIDI view (syncSelection)
  bool synced_ = false;                               // matched once: at first the MIDI view's choice wins
  void syncSelection();
  std::string status_;
  // The transport as of the last sync().
  double playhead_ = 0, length_ = 0, songEnd_ = 0;
  // << >> held: which way and how (0 = not held), since when, the next repeat, by keys.
  int windDir_ = 0;
  WindTo windHow_ = WindTo::Step;
  double windSince_ = 0, windNext_ = 0;
  bool windKeys_ = false;
  std::string selectName_;
  void windRepeat();  // each frame
  double masterDb_ = 0;  // the tape's audio master
  midi::TapeMarkers markers_;
  enum class MarkerDrag : std::uint8_t { None, Left, Right };
  MarkerDrag markerDrag_ = MarkerDrag::None;
  double rulerMenuAt_ = 0;
  void drawMarkers(ImDrawList* dl, ImVec2 a, ImVec2 b);
  bool playing_ = false, recording_ = false, armed_ = false, canUndo_ = false;
  bool overdub_ = false;  // recording over takes: overdub (only where played), else replace
  double armedSeconds_ = 15;
  double preRoll_ = 0, countdown_ = 0;
  void loadSettings();
  void saveSettings();
  double shownPlayhead_ = 0;  // as drawn last frame
  double zoom_ = 14;       // px per second
  double scroll_ = 0;      // the time at the lanes' left edge
  float editorHeight_ = 340;
  std::string removeAsk_;  // a track whose removal (and recording) waits for a yes
  // Editing takes.
  enum class Tool : std::uint8_t { Select, Razor } tool_ = Tool::Select;
  std::string selTrack_;
  int selTake_ = 0;
  int selClip_ = 0;  // a clip selected on the top lane (all its takes); selTake_ 0 then
  std::pair<std::string, int> lastSeenTake_;
  bool canRedo_ = false;
  std::set<std::string> expanded_;  // tracks showing each take on a row
  struct Drag {
    enum class Kind : std::uint8_t { Move, TrimBegin, TrimEnd, MoveClip } kind = Kind::Move;
    std::string track;
    int take = 0;
    double grabbedAt = 0, begin = 0, end = 0;  // the take as it was when grabbed
    double now = 0;                            // where the mouse is (tape time)
    std::string over;  // another track of the same kind the mouse is over: it goes there
    int clip = 0;      // MoveClip: the clip (all its takes)
    int lane = 0;      // Move: the take lane the mouse is over (0: none, its own)
  };
  std::optional<Drag> drag_;
  // Segments (docs/RECORDER.md, "Takes and editing"): white boxes in take lanes, the notes chosen there.
  // Drag in a take lane: a new one (Cmd: one more); click: only it selected (Cmd+click: in or
  // out, Shift+click: the range from the last one clicked); drag its edge: its range.
  struct Segment {
    std::string track;
    int lane = 1;
    double from = 0, to = 0;
    bool selected = true;
    int take = 0;  // made by clicking a take: its id (what it shows); 0: dragged out
  };
  std::vector<Segment> segments_;
  int segAnchor_ = -1;  // the last segment clicked (Shift+click selects from it)
  struct SegDrag {
    enum class Kind : std::uint8_t { New, Begin, End } kind = Kind::New;
    std::string track;
    int index = -1;             // Begin/End: the segment; New: the one clicked (-1: none)
    int lane0 = 1, lane1 = 1;   // New: the lanes from where it was pressed to the mouse
    double anchor = 0, now = 0; // tape times: where it was pressed, the mouse
    float pressX = 0, pressY = 0;
    bool add = false, range = false, moved = false;  // Cmd, Shift held; dragged (not a click)
    int take = 0;               // New: the take under the press (a click on it selects it)
  };
  std::optional<SegDrag> segDrag_;
  midi::TapeCopied clipboard_;
  [[nodiscard]] bool takeLanesShown(const Track& t) const;
  [[nodiscard]] static bool hasTakeLanes(const Track& t);
  [[nodiscard]] std::vector<midi::TapeSegment> selectedSegments() const;  // or the selected clip's lanes
  [[nodiscard]] bool anySegmentSelected() const;
  // The one clip (track, clip id) the selected segments are in; {"", 0}: none or several.
  [[nodiscard]] std::pair<std::string, int> segmentsClip() const;
  void addSegment(Segment s);  // joins the ones it overlaps on its lane
  void copySelection(bool cut);
  void pasteAtPlayhead();
  // Pastes the copy on `track` (and the MIDI tracks under it, one for each copied track) at `at`.
  void pasteAt(const std::string& track, double at);
  std::string menuTrack_;  // where the lanes were right-clicked: the track, the time (snapped)
  double menuAt_ = 0;
  void pasteMenuItem();    // "Paste here" in a right-click menu
  void combineSegments();
  void setAsComp(const std::string& track, int take);
  // What everything snaps to: 0:00, the playhead and the markers.
  [[nodiscard]] std::vector<double> snapTargets() const;
  double snapSegment(double t) const;
  // Where each track's lanes are this frame (screen y), for dragging takes onto another track.
  struct LaneSpan {
    std::string id;
    bool audio = false;
    float y0 = 0, y1 = 0;
    int lanes = 0;  // take lanes shown under its top lane (0: closed)
  };
  std::vector<LaneSpan> laneSpans_;
  std::optional<double> snapLine_;  // where a dragged edge snapped (drawn as a guide)
  double snapDrag(const Drag& d, double mouse);
  bool scrubbing_ = false;  // dragging the playhead along a lane
  // Control lanes: a range selected on one (to delete), and dragging one out.
  struct ControlRange {
    std::string track;
    double from = 0, to = 0;
    midi::ControlKind kind;  // what it holds (Delete removes that)
  };
  // A control point being dragged (a controller's value, bend, pressure): written when let go.
  struct ControlPoint {
    std::string track;
    double time = 0;
    midi::Message before, after;
  };
  std::optional<ControlPoint> controlPoint_;
  std::optional<ControlRange> controlSel_;
  double controlAnchor_ = 0;
  bool controlDragging_ = false;
  [[nodiscard]] float controlHeight(const Track& t) const;
  // A control lane showing `k` (the track's lane: its controlShow; the lower dock's strip: its own).
  void drawControlLane(ImDrawList* dl, Track& t, ImVec2 a, ImVec2 b, float x0, const midi::ControlKind& k, const char* id);
  // The lower dock's strip under the piano roll: velocity or a control, folded or open.
  bool stripOpen_ = true;
  std::optional<midi::ControlKind> stripControl_;  // nullopt: velocity
  [[nodiscard]] float stripHeight() const;
  void drawStripHeader(Track& t, ImVec2 a, ImVec2 b);
  void drawControlPicker(Track& t, ImVec2 a, ImVec2 b);
  void deleteControlRange();

  void sync();
  struct Drawing {  // drawing_ for the length of a draw function
    explicit Drawing(RecorderView& v) : view(v) { view.drawing_ = true; }
    ~Drawing() { view.drawing_ = false; }
    Drawing(const Drawing&) = delete;
    Drawing& operator=(const Drawing&) = delete;
    RecorderView& view;
  };
  void rebuildLanes();
  Track* selectedTrack();
  [[nodiscard]] std::string nameOf(const std::string& id) const;
  void editTrack(const std::string& id, const std::function<void(midi::TapeTrack&)>& f);
  void loadLatestReel();
  void forgetReel();  // another reel: nothing selected or held of the one before
  int reelsOpened_ = 0;
  void openReel(const std::filesystem::path& dir);
  void newReel();
  // Export (tape_export.hpp), where the user chooses (a save panel; else a name in the last
  // export's folder): what plays on every MIDI track as one MIDI file; the audio tracks as a
  // stereo mix (faders, pan, master) or as stems (a folder, one file per track, as recorded),
  // rendered in the background, faster than real time.
  void exportMidi(const std::filesystem::path& file);
  void exportProject(const std::filesystem::path& file);  // DAWproject, for Cubase 14
  void exportAudio(bool stems, const audio::Encoding& encoding, const std::filesystem::path& target);
  // The master (docs/EXPORT.md, "Master"): the audio tracks and the MIDI tracks through their
  // software instruments, rendered offline; with tracks on hardware, after a real-time pass
  // that records them where they come back.
  void exportMaster(const audio::Encoding& encoding, const std::filesystem::path& target);
  // What goes into the master, a row each in the export window: audio tracks with takes, and
  // MIDI tracks that play something (a software instrument, or hardware recorded back).
  struct MasterRow {
    std::string id, name, caption;  // caption: the input, the instrument, the device
    enum class Kind : std::uint8_t { Audio, Soft, Hardware } kind = Kind::Audio;
    bool muted = false;             // muted on the tape: never in it
    std::string port;               // hardware: its MIDI output (where it comes back is by this)
    std::string replayed;           // an audio track: the device replayed into its channel (then never in it)
  };
  [[nodiscard]] std::vector<MasterRow> masterRows() const;
  audio::Encoding encoding_;  // the last format chosen (recorder.json)
  // The loudness target of a mix or master (recorder.json): as mixed, a preset, or own.
  enum class Loudness : std::uint8_t { AsMixed, Streaming, AppleMusic, Own } loudness_ = Loudness::AsMixed;
  double ownLufs_ = -12.0;
  double lastLufs_ = -16.0;  // the target shown (kept while As mixed)
  static constexpr double kLufsMin = -24.0, kLufsMax = -6.0;
  void setLoudnessTarget(std::optional<double> lufs);  // nullopt: as mixed
  struct RulerResult {
    bool changed = false, released = false;
  };
  static float loudnessRulerHeight();
  RulerResult loudnessRuler(const char* id, double& lufs, bool on, float width);
  [[nodiscard]] std::optional<double> exportLufs() const;
  // The export window (the toolbar's export icon, Cmd+E): what, the format, where.
  midi::TapeTempo tempo_;              // as of the last sync()
  std::optional<midi::TapeTempo> pendingTempo_;  // dragged, applied when let go
  std::vector<double> taps_;           // tap tempo: the last taps (steady-clock seconds)
  void drawTempo();  // into the current toolbar group
  // Project settings (the toolbar's gear and tempo value): the reel, tempo and markers, click.
  enum class ProjectPage : std::uint8_t { Reel, Tempo, Click } projectPage_ = ProjectPage::Tempo;
  bool showProject_ = false;
  void drawProjectWindow();
  void drawProjectReel();
  void drawProjectTempo();
  void drawProjectClick();
  std::string projectName_, projectNameFor_;  // the name being typed
  bool bpmField(const char* id, double& bpm, ImVec2 size, bool big);
  bool signatureDrops(const char* id, int& beats, int& unit);
  ImGuiID editBpm_ = 0;       // the tempo being typed
  bool editBpmFocus_ = false;
  double dragBpm_ = 120;      // dragging a tempo: unrounded
  // Tempo markers on the ruler's bar row: chips to drag along the bars, click to edit.
  void drawTempoMarks(ImDrawList* dl, ImVec2 a, ImVec2 b);
  int markDrag_ = 0;     // the bar of the marker being dragged
  int markEdit_ = 0;     // the bar of the marker being edited (its popup)
  bool markMoved_ = false;
  bool markKeys_ = false;  // last frame: a tempo marker was under the mouse or its popup open (Backspace removes it, not the selection)
  bool listen_ = false;                          // listening to the click with the tape stopped
  std::chrono::steady_clock::time_point listenStart_;
  void setListen(bool on);
  [[nodiscard]] float tempoValueWidth() const;
  int preRollBars_ = 0;   // the pre-roll as a count-in in bars (0: in seconds; recorder.json)
  [[nodiscard]] float rulerHeight() const { return tempo_.bars ? 40.0f : 24.0f; }  // time 24 px, bars 16 above
  void forEachBar(double from, double to, const std::function<void(double t, int bar, bool labelled)>& f,
                  const std::function<void(double t)>& beat = {}) const;
  using ExportKind = tape_export::Kind;
  ExportKind exportKind_ = ExportKind::Mix;
  bool showExport_ = false;
  std::filesystem::path exportChosen_;  // where the user chose to save ("" = a name in the last folder)
  std::string exportResult_;            // what the last export did
  [[nodiscard]] std::filesystem::path exportFolder() const;  // the last export's folder, else ~/Music
  [[nodiscard]] std::filesystem::path exportTarget() const;
  void drawExportWindow();
  void exportKinds();
  [[nodiscard]] std::string exportSummary(const std::vector<MasterRow>& rows);
  [[nodiscard]] bool inMaster(const MasterRow& r) const;
  void exportMasterRows(const std::vector<MasterRow>& rows);
  void exportMasterRow(const MasterRow& row, const std::vector<AudioChoice>& choices);
  bool masterToggle(const MasterRow& row);
  void masterCaption(const MasterRow& row, bool on, const std::vector<AudioChoice>& choices);
  void masterReturn(const MasterRow& row, bool on, const std::vector<AudioChoice>& choices);
  void exportFormat();
  void exportLoudness();
  void exportWhere(const std::filesystem::path& target);
  void exportStatus(bool busy) const;
  void startExport(const std::filesystem::path& target);
  [[nodiscard]] float labelWidth() const;
  [[nodiscard]] float fieldWidth() const;
  // Where to write: the save panel, starting where the last export went; "" = cancelled.
  std::filesystem::path chooseExport(const std::string& title, const std::string& name, const std::string& extension);
  std::filesystem::path exportDir_;  // the last export's folder (recorder.json)
  // The master's private instruments: used by the export's thread, freed here (main thread)
  // once it is done. Before livePass_ and exporting_, so a running export is waited for before they go.
  std::vector<std::unique_ptr<audio::Instrument>> exportInstruments_;
  // The real-time pass: the tape plays from 0:00 while the hardware is recorded.
  tape_export::LivePass livePass_;
  std::set<std::string> masterOut_;  // tracks left out of the master (by id), this session
  [[nodiscard]] tape_export::LivePass::Rig liveRig();
  void liveOutcome(tape_export::LivePass::Outcome o);  // shows what a step did; renders the master once recorded
  void updateLivePass();
  void cancelLivePass(const std::string& why);
  // Runs an export on another thread: what it wrote is shown in Finder, its status line is the
  // export's result.
  void startExport(std::function<tape_export::Result()> job);
  std::future<std::string> exporting_;  // the status line when done
  // Notes from audio (docs/RECORDER.md): an audio take's notes, found in the background, as a
  // new take on a MIDI track. One at a time; another reel opened meanwhile drops it.
  struct NoteSearch {
    std::string from, to;        // the audio track's name, the MIDI track
    int reel = 0;                // reelsOpened_ when it was asked
    std::string track;           // the take: its track and id
    int take = 0;
    double start = 0, length = 0;  // the part searched, from the file's start
    bool bend = false;           // slides and vibrato too, as pitch bend
    // Asks the search to stop before waiting for it (~future), so quitting doesn't hang on it.
    std::stop_source stop;
    std::future<std::vector<audio::FoundNote>> notes;
    NoteSearch() = default;
    NoteSearch(const NoteSearch&) = delete;
    NoteSearch& operator=(const NoteSearch&) = delete;
    ~NoteSearch() { stop.request_stop(); }
  };
  std::unique_ptr<NoteSearch> noteSearch_;
  void findNotesMenu(const Track& t, const Track::Box& take);  // in the take's right-click menu
  void findNotes(const Track& t, const Track::Box& take, audio::Voices voices, bool bend, const std::string& to);
  void updateNoteSearch();
  // Renames the open reel (its folder too); "" when done, else why not.
  std::string renameReel(const std::string& name);
  // Moves a reel's folder to the Trash; the open reel is saved first, and the newest other
  // reel opens in its place (a new one when none is left). "" when done, else why not.
  std::string trashReel(const std::filesystem::path& dir);
  void drawReelMenu();
  std::string renameError_;
  void drawEditTools();
  void editTape(const std::function<bool(midi::Tape&)>& f);
  void cutAtPlayhead();
  void deleteSelected();
  [[nodiscard]] float laneHeight(const Track& t) const;
  void drawTakes(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b);
  // What the mouse is over in a track's lane.
  struct LaneMouse {
    double tm = 0;       // the tape time there
    bool onTop = false;  // on the top lane, above the take lanes
    const Track::Box* box = nullptr;
    std::optional<Drag::Kind> edge;  // the take's: it trims
    bool onTag = false;              // the take's left end: it moves it
    const Track::Clip* clip = nullptr;
    int lane = 0;  // the take lane (0: the top lane, or none shown)
    int segUnder = -1;  // the segment there, and its edge
    std::optional<SegDrag::Kind> segEdge;
  };
  [[nodiscard]] static int takeLaneAt(const Track& t, ImVec2 a);
  // `over`: the mouse is on the lane or holds it. `a`: the lane's corner, `x0`: where 0:00 is.
  [[nodiscard]] LaneMouse laneMouse(const Track& t, ImVec2 a, float x0, bool over) const;
  void laneHover(const LaneMouse& m, ImVec2 a, ImVec2 b) const;
  void lanePress(const Track& t, const LaneMouse& m);
  void dragSegment(const Track& t, double tm, ImVec2 a);
  void dragTake(const Track& t, double tm);
  void clickSegment(const Track& t, const SegDrag& d);
  void clickTake(const Track& t, const SegDrag& d, const Track::Box& take);
  void releaseSegment(const Track& t);
  void releaseTake();
  void openLaneMenu(const Track& t, const LaneMouse& m);
  void segmentMenu(const Track& t);
  void clipMenu(const Track& t);
  void takeMenu(const Track& t);
  void handleLane(Track& t, ImVec2 a, ImVec2 b, float x0);
  [[nodiscard]] const Track::Box* takeAt(const Track& t, double time, float y, ImVec2 a) const;
  [[nodiscard]] const Track::Clip* clipAt(const Track& t, double time) const;  // the newest clip there

  // Drawing parts; x0/x1 the lanes' time area on screen.
  [[nodiscard]] float timeToX(double t, float x0) const { return x0 + static_cast<float>((t - scroll_) * zoom_); }
  [[nodiscard]] double xToTime(float x, float x0) const { return scroll_ + (x - x0) / zoom_; }
  void drawRuler(ImDrawList* dl, ImVec2 a, ImVec2 b);
  void drawLaneContent(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b, bool large);
  // Where the view's parts are on screen.
  struct Body {
    ImVec2 topA, topB, lowA, lowB;  // the docks' frames
    float lowLine = 0;              // the lower frame's top edge, through its title
    ImVec2 origin;                  // the upper dock's content, `width` by `topH`
    float width = 0, topH = 0;
    float x0 = 0, x1 = 0;  // the lanes' time area
  };
  [[nodiscard]] Body layOutBody(float height);
  void bodyKeys();
  void followPlayhead(float x0, float x1);
  void drawPlayhead(ImDrawList* d, const Body& g, float yA, float yB) const;
  void drawArmedBand(ImDrawList* d, const Body& g, float yA, float yB) const;
  void rulerMenu(float x0);
  void drawRulerRow(ImDrawList* dl, const Body& g);
  void drawLaneRow(ImDrawList* ldl, const Body& g, std::size_t i, float y);
  void drawOverLanes(ImDrawList* ldl, const Body& g, float yA, float yB) const;
  void drawLanes(const Body& g);
  void drawSplitter(ImDrawList* dl, const Body& g);
  void drawLowerDock(ImDrawList* dl, const Body& g);
  void drawDockTitle(ImDrawList* dl, const Body& g);
  void drawDockTabs(ImDrawList* dl, const Body& g);
  // Where a track header's parts are.
  struct HeaderPlaces {
    ImVec2 a, b;
    float y = 0;               // the buttons, on the name row
    float row2 = 0, row3 = 0;  // the middles of rows 2 and 3
    float rowRight = 0;        // rows 2 and 3 end here
    float laneLeft = 0, takesLeft = 0, recLeft = 0, takesW = 0;
    std::string why;  // audio: why it can't record
  };
  [[nodiscard]] HeaderPlaces layOutHeader(const Track& t, ImVec2 a, ImVec2 b) const;
  void headerSource(const Track& t, const HeaderPlaces& g);
  bool headerSymbol(const Track& t, ImVec2 ic, float is);
  void headerSound(const Track& t, const HeaderPlaces& g, float tx, bool iconHot);
  void headerLevel(const Track& t, const HeaderPlaces& g);
  void headerWarning(const HeaderPlaces& g) const;
  // The buttons: true when clicked.
  bool takesButton(const Track& t, const HeaderPlaces& g) const;
  bool controlLaneButton(Track& t, const HeaderPlaces& g);
  bool recordButton(const Track& t, const HeaderPlaces& g) const;
  bool muteButton(const Track& t, const HeaderPlaces& g) const;
  void headerMenu(const Track& t);
  // A control lane on screen, and what it shows.
  struct ControlArea {
    ImVec2 a, b;
    float x0;           // where 0:00 is
    float top, bottom;  // the highest and the lowest value
    ImU32 col;
    float alpha;
    const midi::ControlKind& k;
    bool bend;
  };
  void drawProgramFlags(ImDrawList* dl, const Track& t, const ControlArea& l) const;
  void drawControlCurve(ImDrawList* dl, const Track& t, const ControlArea& l) const;
  void controlTip(const Track& t, const ControlArea& l) const;
  [[nodiscard]] const midi::TapeEvent* controlPointAt(const Track& t, const ControlArea& l, float mx) const;
  void dragControlPoint(const ControlArea& l, float mouseY);
  void releaseControl(const Track& t, const ControlArea& l, double tm);
  void showControlPoint(ImDrawList* dl, const Track& t, const ControlArea& l, const midi::TapeEvent* hot) const;
  void editControlLane(ImDrawList* dl, const Track& t, const ControlArea& l, const char* id);
  void drawTrackHeader(Track& t, ImVec2 a, ImVec2 b);
  void drawAddAudio(ImVec2 a, ImVec2 b);
  void drawRemoveAsk();
  [[nodiscard]] static double recordedSeconds(const Track& t);
  void drawPianoKeys(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b);
  void handleTimeArea(const char* id, ImVec2 a, ImVec2 b, float x0, Track* lane);
  // The lower dock's velocity strip (a..b): a point per note; hover shows it, drag sets it
  // (written to the tape when let go: one undo step).
  void drawVelocityEditor(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b);
  struct VelocityDrag {
    std::string track;
    double start = 0;
    int key = 60, value = 100;
  };
  std::optional<VelocityDrag> velDrag_;
  [[nodiscard]] int shownVelocity(const Track& t, const Note& n) const {
    return velDrag_ && velDrag_->track == t.id && velDrag_->key == n.pitch && std::abs(velDrag_->start - n.start) < 1e-6 ? velDrag_->value
                                                                                                                      : n.velocity;
  }
  void zoomAround(float factor, float mouseX, float x0);
  void wheelOverTime(float x0);
  void drawTimeBar(ImVec2 a, ImVec2 b);
  [[nodiscard]] double tapeExtent() const;  // seconds: the reel's end (or the playhead), plus a little
  [[nodiscard]] double minZoom() const;     // the farthest out: the whole reel in view
  float lanesWidth_ = 0;  // the lanes' width in pixels, last frame (for zooming from controllers)
};

}  // namespace tormix::desktop
