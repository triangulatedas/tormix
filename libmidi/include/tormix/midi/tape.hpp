#pragma once
// The recorder's tape (docs/RECORDER.md): MIDI tracks as timed messages, recorded and
// played like a tape machine. Pure logic: the caller passes the time (seconds on a steady
// clock) and sends what comes out; no threads, no I/O. Tested.
//
// - A track records what its rig track sent (after splits, transpose, velocity), program and
//   bank changes included (a sound chosen in Tormix while recording too). Playback goes to
//   wherever the track points now; starting it mid-song first sends each track's program, controllers,
//   pedals and bend as they stand there (chasing).
// - Every recording is a take. Takes that overlap form a clip with numbered take lanes;
//   segments choose what plays from which lane. A track's events are what plays, worked out
//   from its takes (flatten).
// - ARMED keeps the last seconds of every track. Record while ARMED starts the take at the
//   first note after the last silence in those seconds, back in time before the playhead
//   (the whole reel moves later when that reaches before 0:00), and also records every
//   track that played something there. That part of the take is its pre-recording.
// - Takes can be moved, trimmed, cut and deleted; every take and edit can be undone and redone.

#include <cstdint>
#include <algorithm>
#include <cmath>
#include <array>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "tormix/midi/message.hpp"

namespace tormix::midi {

struct TapeEvent {
  double time = 0;  // seconds from the start of the tape
  Message msg;
  bool operator==(const TapeEvent& o) const { return time == o.time && msg == o.msg; }
};

// Time spans (seconds, begin..end) without what `begin`..`end` covers.
[[nodiscard]] std::vector<std::pair<double, double>> subtractSpan(const std::vector<std::pair<double, double>>& spans,
                                                                  double begin, double end);

// A note as it sounded: each Note On paired with the next Note Off of the same channel and
// key (first on, first off).
struct PlayedNote {
  double start = 0, end = 0;  // seconds
  int channel = 1, key = 60, velocity = 100, release = 64;
  bool held = false;  // no Note Off yet: it ends at `heldUntil`
};
// The notes in `events`; a note still held at the end lasts until `heldUntil` (none when
// `heldUntil` is below 0: such notes are left out).
std::vector<PlayedNote> pairNotes(const std::vector<TapeEvent>& events, double heldUntil = -1);

// One kind of control data on a track (what a control lane shows): a controller, pitch bend,
// channel pressure, or program changes (with their bank select).
struct ControlKind {
  enum class Type : std::uint8_t { Controller, PitchBend, Pressure, Program } type = Type::Controller;
  int number = 1;  // the controller (Controller only)
  [[nodiscard]] bool matches(const Message& m) const;
  [[nodiscard]] bool isSwitch() const { return type == Type::Controller && number >= 64 && number <= 69; }  // pedals: on/off
  auto operator<=>(const ControlKind&) const = default;
};
// What a track's events hold, in order: program changes, controllers by number, bend, pressure.
std::vector<ControlKind> controlKinds(const std::vector<TapeEvent>& events);
// "Mod wheel", "CC 74", "Pitch bend", "Program".
std::string controlName(const ControlKind& k);

struct TapeTake {
  int id = 0;
  double begin = 0, end = 0;  // what of it is shown and plays (trimming only moves these)
  double pre = 0;             // the end of the pre-recording (ARMED); == begin when none
  std::vector<TapeEvent> events;  // tape times, sorted; may reach outside begin..end
  // An audio take: its sound file (in the reel's folder) and the tape time of its first sample.
  std::string file{};
  double fileStart = 0;
  // Its clip (one recording on its track: the takes recorded over each other, a loop's passes)
  // and its take lane there (lane 1 is take 1 in every clip). Where takes overlap the newest
  // plays; an overdub take only silences older ones where it has notes (a replace take: all
  // of its span, as tape).
  int clip = 0;
  int lane = 1;
  bool overdub = false;
  bool operator==(const TapeTake&) const = default;
};

// A segment (docs/RECORDER.md, "Takes and editing"): a time range in one take lane of a MIDI track, the notes
// chosen there. It holds what the takes on that lane have from `from` to `to`: the notes that
// start there (with their ends, also later) and the control data there.
struct TapeSegment {
  std::string track;
  int lane = 1;
  double from = 0, to = 0;
  bool operator==(const TapeSegment&) const = default;
};

// What copying segments keeps, to paste somewhere else: a piece per take a segment covered,
// its times from the earliest segment's start. `track` numbers the copied tracks in order (0:
// the first), so pasting puts them on as many tracks, going down from where it is pasted.
struct TapeCopied {
  struct Piece {
    int track = 0;
    int lane = 1;
    double from = 0, to = 0;
    std::vector<TapeEvent> events;
    bool operator==(const Piece&) const = default;
  };
  std::vector<Piece> pieces;
  [[nodiscard]] bool empty() const { return pieces.empty(); }
  [[nodiscard]] int tracks() const {
    int n = 0;
    for (const auto& p : pieces) n = std::max(n, p.track + 1);
    return n;
  }
};

// What plays of an audio track: a piece of a take's file, from tape time `from` to `to`.
struct AudioPiece {
  std::string file{};
  double fileStart = 0;  // the tape time of the file's first sample
  double from = 0, to = 0;
  bool operator==(const AudioPiece&) const = default;
};

// The recorder's audio side, for audio tracks: the tape tells it when to start and stop, and
// gets back what it wrote. Called with the tape locked: both must be quick.
class TapeAudio {
 public:
  virtual ~TapeAudio() = default;
  // Start recording these tracks; the tape is at `at` now. `caughtFrom` (clock time): ARMED
  // caught them since then, so their recording starts there, before `at`.
  virtual void start(const std::vector<std::string>& tracks, double at, std::optional<double> caughtFrom) = 0;
  // ARMED: where these tracks sounded since clock time `since` (spans of clock time).
  virtual std::vector<std::pair<double, double>> armedSound(const std::vector<std::string>& tracks, double since) {
    (void)tracks, (void)since;
    return {};
  }
  struct Written {
    std::string track, file;
    double fileStart = 0;
  };
  // Stop; what was written for each track.
  virtual std::vector<Written> stop() = 0;
  // Where the tape is, whenever that changes (play, stop, locate, a loop going round): it was
  // at `position` at clock time `now` and moves on from there when `playing`.
  virtual void clock(bool playing, double position, double now) { (void)playing, (void)position, (void)now; }
};

struct TapeTrack {
  std::string id;               // the rig track's id; "in:<device>:<n>" for an audio track
  bool audio = false;           // an audio track (a mixer channel): no MIDI events
  std::string name, source;     // an audio track's name and input ("In 3")
  bool record = false;          // records when Record is pressed (the red dot)
  bool mute = false;            // silent on playback
  bool hidden = false;          // not shown in the recorder (MIDI tracks; a view choice)
  bool controlLane = false;     // its control lane shown under its notes (a view choice)
  ControlKind controlShow;      // what that lane shows
  double volumeDb = 0;          // audio: its playback level (recording is always the raw input)
  double pan = 0;               // audio: -1 left .. 1 right
  std::vector<TapeTake> takes;     // the oldest first: later ones are on top
  std::vector<TapeEvent> events;   // what plays, from the takes (flatten); sorted by time
  bool operator==(const TapeTrack&) const = default;
};

// An audio track's pieces, as flatten() works out MIDI: the newest take where they overlap.
std::vector<AudioPiece> audioPieces(const TapeTrack& t);

// The left and right markers, and whether play and record loop between them.
struct TapeMarkers {
  double left = 0, right = 0;  // right <= left: no range set
  bool loop = false;
  [[nodiscard]] bool range() const { return right - left > 0.05; }
  bool operator==(const TapeMarkers&) const = default;
};

// A tempo and time signature, from the start of a bar on (a tempo marker; bar 1's is the
// reel's starting tempo).
struct TempoMark {
  int bar = 1;
  double bpm = 120;
  int beats = 4, unit = 4;  // the time signature: 3/4, 6/8 ...
  [[nodiscard]] double beatSeconds() const { return 60.0 / std::clamp(bpm, 20.0, 300.0) * 4.0 / unit; }
  bool operator==(const TempoMark&) const = default;
};

// The reel's tempo map (docs/RECORDER.md, "Tempo and the click"): places the grid (bars on the ruler, the click,
// MIDI clock, exports). Bar 1 is at 0:00; markers sit at the start of a bar and stay at their
// bar when an earlier tempo changes. MIDI takes follow a tempo change (Tape::changeTempo:
// they keep their place in quarter notes, as in a DAW); audio takes stay in seconds.
struct TapeTempo {
  double bpm = 120;
  int beats = 4, unit = 4;           // from bar 1
  std::vector<TempoMark> changes;    // later bars (2 and up), in order, one a bar
  // How the reel is worked with: in seconds (free playing; false) or in bars and beats (the
  // counter, jog wheel, winding, the bar row and snapping follow the grid). The click and
  // MIDI clock run either way.
  bool bars = false;
  bool click = false;                // the metronome is on
  // What plays the click: Tormix's own sounds (clickTrack empty), or MIDI notes to a rig
  // track's module (a drum part). Beat 1 has a sound of its own.
  std::string clickTrack;
  int clickSound1 = 0, clickSound2 = 1;  // built-in sounds (audio::clickSoundNames)
  int clickNote1 = 76, clickNote2 = 77;  // MIDI notes (GM: Hi / Low Wood Block)
  double clickDb = -6;                   // the built-in click's level
  int clickVelocity = 100;               // the MIDI click's (beat 1; the others a quarter softer)

  // A stretch of the map with one tempo: where it starts (tape time, bar, beats and quarter
  // notes counted from 0:00).
  struct Section {
    TempoMark mark;
    double start = 0;
    long firstBeat = 0;
    double firstQuarter = 0;
  };
  [[nodiscard]] std::vector<Section> sections() const;
  [[nodiscard]] TempoMark at(double t) const;  // in force at tape time t
  [[nodiscard]] TempoMark atBar(int bar) const;
  // Beats from 0:00 (each section's own beat), and back.
  [[nodiscard]] double beatAt(double t) const;
  [[nodiscard]] double timeOfBeat(double beat) const;
  // Quarter notes from 0:00 (MIDI clock, exports), and back.
  [[nodiscard]] double quarterAt(double t) const;
  [[nodiscard]] double timeOfQuarter(double q) const;
  // Bar and beat, from 1 ("3.2" is bar 3, beat 2): at tape time t; of beat number b.
  [[nodiscard]] std::pair<int, int> barBeat(double t) const;
  [[nodiscard]] std::pair<int, int> barBeatOf(long beat) const;
  [[nodiscard]] double timeOfBar(int bar) const;  // where a bar starts (bar < 1: before 0:00)
  [[nodiscard]] double beatSeconds(double t) const { return at(t).beatSeconds(); }
  [[nodiscard]] double barSeconds(double t) const { const auto m = at(t); return m.beatSeconds() * m.beats; }
  // Markers: set the tempo/time signature from a bar on (bar 1: the start), remove one.
  void set(const TempoMark& m);
  void remove(int bar);
  // The same grid: tempos and time signatures (not the click or the bars/free choice).
  [[nodiscard]] bool sameGrid(const TapeTempo& o) const { return bpm == o.bpm && beats == o.beats && unit == o.unit && changes == o.changes; }
  bool operator==(const TapeTempo&) const = default;
};

// What the tape plays: a message for a track.
struct TapeOut {
  std::string track;
  Message msg;
  bool operator==(const TapeOut&) const = default;
};

class Tape {
 public:
  static constexpr double kSilence = 2.0;  // seconds without a sounding note: a silence

  // ---- tracks ----
  [[nodiscard]] const std::vector<TapeTrack>& tracks() const { return tracks_; }
  // Where audio tracks record (null: they don't).
  void setAudio(TapeAudio* audio) { audio_ = audio; }
  // The audio tracks being recorded now (for showing their takes as they grow).
  [[nodiscard]] const std::vector<std::string>& recordingAudio() const { return recAudio_; }
  [[nodiscard]] const TapeTrack* track(const std::string& id) const;
  TapeTrack* track(const std::string& id);
  TapeTrack& ensure(const std::string& id);  // adds a MIDI track if missing
  void remove(const std::string& id);
  void setTracks(std::vector<TapeTrack> tracks);  // a loaded reel
  // Changes to what's recorded, for redrawing and saving.
  [[nodiscard]] std::uint64_t version() const { return version_; }
  void touch() { ++version_; }

  // ---- transport ----
  [[nodiscard]] bool playing() const { return playing_; }
  [[nodiscard]] bool recording() const { return recording_; }
  [[nodiscard]] bool armed() const { return armed_; }
  [[nodiscard]] double armedSeconds() const { return armedSeconds_; }
  void setArmedSeconds(double s) { armedSeconds_ = s; }
  // Pre-roll: Record with the tape stopped starts the tape this many seconds before the
  // playhead and punches in at the playhead. Notes played before are the take's pre-recording.
  [[nodiscard]] double preRoll() const { return preRoll_; }
  void setPreRoll(double s) { preRoll_ = std::max(0.0, s); }
  // Seconds left to the punch-in (0 when not in a pre-roll).
  [[nodiscard]] double preRollLeft(double now) const { return recording_ && now < countEnd_ ? countEnd_ - now : 0.0; }
  // Punch in (Record unless recording) and punch out (stop recording, play on).
  void punchIn(double now, std::vector<TapeOut>& out) {
    if (!recording_) record(now, out);
  }
  void punchOut(double now, std::vector<TapeOut>& out) {
    if (recording_) record(now, out);
  }
  // Markers and loop: when looping, the tape jumps from the right marker back to the left one
  // (when it reaches the right marker from before it). Recording goes on: each pass is a take.
  [[nodiscard]] const TapeMarkers& markers() const { return markers_; }
  void setMarkers(const TapeMarkers& m);  // a loaded reel
  void setLeft(double at);   // the markers swap if left would be after right
  void setRight(double at);
  void setLoop(bool on);
  // The tape's audio master (dB, -60 = off), after the audio tracks' faders.
  [[nodiscard]] double masterDb() const { return masterDb_; }
  void setMasterDb(double db) {
    masterDb_ = db;
    ++version_;
  }
  [[nodiscard]] bool looping() const { return markers_.loop && markers_.range(); }
  [[nodiscard]] const TapeTempo& tempo() const { return tempo_; }
  // Values in range, markers in order, one a bar, none on bar 1, none repeating the one before.
  static TapeTempo tidy(TapeTempo t);
  // Listening to the click with the tape stopped (the tempo window's speaker). Not saved.
  [[nodiscard]] bool clickPreview() const { return clickPreview_; }
  void setClickPreview(bool on) { clickPreview_ = on; }
  // A loaded reel's tempo (nothing moves).
  void setTempo(const TapeTempo& t) {
    tempo_ = tidy(t);
    ++version_;
  }
  // The user changes the tempo: when the grid changes, MIDI takes (in undo and redo too) and
  // the markers keep their place in quarter notes; audio takes stay in seconds. So do the
  // playhead and a take being recorded: its notes stay where they were played.
  void changeTempo(const TapeTempo& t);
  [[nodiscard]] double position(double now) const;
  [[nodiscard]] double startPosition() const { return startPos_; }  // where it last started moving
  [[nodiscard]] double length() const;  // the end of the last event
  [[nodiscard]] static double songEnd(const std::vector<TapeTrack>& tracks);  // the last note's end (audio: a take's)
  void play(double now);
  // Whether play stops by itself just past the end (on; the master export's real-time pass
  // turns it off: it records the hardware's tail).
  void setStopAtEnd(bool on) { stopAtEnd_ = on; }
  void pause(double now, std::vector<TapeOut>& out);  // stops where it is
  void locate(double position, double now, std::vector<TapeOut>& out);
  // Record; while recording: stop recording and play on (punch out).
  void record(double now, std::vector<TapeOut>& out);
  // Marks a track to record (the red dot) or not. While recording, a MIDI track joins the take
  // from here (its take starts where it was marked), or leaves it here (its take ends there and
  // what it had plays on). An audio track's mark counts from the next take.
  void setRecord(const std::string& track, bool on, double now);
  void setArmed(bool on, double now);
  // Undo and redo: every take and every edit. What the tracks hold goes back, and a removed track;
  // the mix, marks and view choices stay as they are now, and so do tracks added since.
  bool undo(double now, std::vector<TapeOut>& out);
  bool redo(double now, std::vector<TapeOut>& out);
  [[nodiscard]] bool canUndo() const { return !undo_.empty(); }
  [[nodiscard]] bool canRedo() const { return !redo_.empty(); }
  // The take being recorded, for showing it as it grows: where it starts, and per track.
  [[nodiscard]] double takeStart() const { return takeStart_; }
  [[nodiscard]] const std::vector<std::pair<std::string, std::vector<TapeEvent>>>& take() const { return take_; }
  // The take recorded last (its track and id), e.g. to select it; {"", 0} for none.
  [[nodiscard]] std::pair<std::string, int> lastTake() const { return lastTake_; }

  // ---- editing takes (each one undoable) ----
  bool moveTake(const std::string& track, int take, double by);
  // A whole clip (all its takes, their control data with them), `by` in time and onto track
  // `to` (the same track, or another of the same kind: a new clip there, lanes kept).
  bool moveClip(const std::string& from, int clip, const std::string& to, double by);
  // One take, `by` in time, onto take lane `lane` (0: its own) of track `to` (the same one, or
  // another of the same kind: into the clip it lands on, else a clip of its own). On its own
  // track, a lane where another take of the clip overlaps it: the two swap lanes.
  bool moveTakeTo(const std::string& from, int take, const std::string& to, int lane, double by);
  bool deleteClip(const std::string& track, int clip);
  // How a recording treats what's under it: replace (false: silent from Record to Stop, as
  // tape) or overdub (only where the new take has notes). Taken by each take when recorded.
  void setOverdub(bool on) { overdub_ = on; }
  [[nodiscard]] bool overdub() const { return overdub_; }
  bool trimTake(const std::string& track, int take, double begin, double end);
  bool deleteTake(const std::string& track, int take);
  bool deleteTakes(const std::vector<std::pair<std::string, int>>& takes);  // several, one undo step
  bool deletePre(const std::string& track, int take);  // its pre-recording
  bool cutTake(const std::string& track, int take, double at);
  bool cutAll(double at);  // every take under `at`
  // Segments: copy (not an edit), delete what's in them, paste a copy at `at` (piece track i
  // onto targets[i]; each piece a new take, on its lane where free, nothing merged), Combine
  // (a clip's segments become its one take, the comp, on lane 1; all its takes go, and what
  // was outside the segments with them), and Set as comp (that take is the clip; the others go).
  [[nodiscard]] TapeCopied copySegments(const std::vector<TapeSegment>& segments,
                                        const std::vector<std::string>& trackOrder) const;
  bool deleteSegments(const std::vector<TapeSegment>& segments);
  bool paste(const TapeCopied& copied, const std::vector<std::string>& targets, double at);
  bool combine(const std::string& track, int clip, const std::vector<TapeSegment>& segments);
  bool setComp(const std::string& track, int take);
  // A control lane's range delete: that kind's events between from and to, in every take.
  bool deleteControls(const std::string& track, const ControlKind& kind, double from, double to);
  // Notes' velocities (1-127), each note by its start and key (as pairNotes gives them): one
  // undo step for all of them.
  struct NoteVelocity {
    double start = 0;
    int key = 60, velocity = 100;
  };
  bool setVelocities(const std::string& track, const std::vector<NoteVelocity>& notes);
  // Control data changed in place: the event at `time` that is `before` becomes `after` (a
  // controller's value, bend, pressure). One undo step.
  struct EventChange {
    double time = 0;
    Message before, after;
  };
  bool changeEvents(const std::string& track, const std::vector<EventChange>& changes);

  // ---- data ----
  // A message a rig track sent (any time: ARMED keeps it; while recording, it is recorded).
  void input(const std::string& track, const Message& m, double now);
  // What to play up to `now`; call often (every millisecond or so).
  void advance(double now, std::vector<TapeOut>& out);

 private:
  struct Buffered {
    double wall;
    Message msg;
  };
  struct Sounding {
    std::string track;
    int channel, note;
  };
  std::vector<TapeTrack> tracks_;
  std::uint64_t version_ = 0;
  TapeMarkers markers_;
  TapeTempo tempo_;
  bool clickPreview_ = false;
  double masterDb_ = 0;
  bool stopAtEnd_ = true;
  bool playing_ = false, recording_ = false, armed_ = false;
  double armedSeconds_ = 15;
  double preRoll_ = 0, countEnd_ = 0;
  double startPos_ = 0, startWall_ = 0;  // where the tape was when it last started moving
  double played_ = 0;                    // tape time played up to
  bool fromHere_ = true;                 // the next advance also plays what is exactly at played_
  // The take being recorded.
  std::vector<std::string> recTracks_;
  std::vector<std::string> recAudio_;  // audio tracks being recorded
  TapeAudio* audio_ = nullptr;
  void startAudio(double at, std::optional<double> caughtFrom = std::nullopt);
  // Everything on the tape later by at least `by` (room before 0:00), in whole bars of the
  // first tempo so the music stays on the grid and the click; returns how far it moved.
  double shiftReel(double by);
  // The clock as last told to audio_.
  bool toldPlaying_ = false;
  double toldPos_ = -1, toldWall_ = 0;
  void tellClock(double now);
  double takeStart_ = 0;
  std::vector<std::pair<std::string, std::vector<TapeEvent>>> take_;
  // ARMED: the last seconds per track, by wall time.
  std::vector<std::pair<std::string, std::deque<Buffered>>> buffer_;
  // Playback: notes, pedals and bends the tape has started, to release on stop.
  std::vector<Sounding> sounding_;
  std::vector<std::pair<std::string, int>> pedals_;  // track, channel
  std::vector<std::pair<std::string, int>> bent_;    // track, channel: pitch bend off its centre
  void sentBend(const std::string& track, int channel, int value);
  // Programs the tape has sent since it started, per (track, channel): bank MSB, LSB, program.
  // Chasing skips one already in place (a loop going round doesn't reload the sound).
  std::map<std::pair<std::string, int>, std::array<int, 3>> programs_;
  std::map<std::pair<std::string, int>, std::pair<int, int>> banks_;  // bank select seen, before its program
  void chase(const TapeTrack& t, std::vector<TapeOut>& out);
  struct Step {
    std::vector<TapeTrack> tracks;  // before it (in redo_: after it)
    std::string removed;            // the track it removed ("" = none)
    double quarters = 0;            // it moved the reel later by this many quarter notes
  };
  std::vector<Step> undo_, redo_;
  // Undoes (dir -1) or redoes (1) a step; returns the one that takes it back.
  Step apply(Step step, int dir);
  double takeQuarters_ = 0;  // how far the take being recorded has moved the reel
  // The tempo changes and the loop range later by `quarters` (or earlier: negative).
  void shiftMap(double quarters);
  // Tracks marked or unmarked during the take: where their part of it starts and ends.
  struct Span {
    double begin = -1e300, end = 1e300;
  };
  std::map<std::string, Span> spans_;
  double takePre_ = 0;
  int nextTake_ = 1;
  int nextClip_ = 1;
  bool overdub_ = false;
  // Puts take `k` into a clip of `t`: the one it overlaps, on lane `lane` when free there (0:
  // the next free one), else a new clip on lane 1 (or `lane`).
  void placeInClip(TapeTrack& t, TapeTake& k, int lane);
  std::pair<std::string, int> lastTake_;

  // An edit is done: it can be undone, and the tracks are new. Returns true, for the edit to return.
  bool edited(std::vector<TapeTrack> before);
  void saveUndo(std::vector<TapeTrack> before, std::string removed = {}, double quarters = 0);
  TapeTake* findTake(const std::string& track, int take, TapeTrack** t = nullptr);
  static bool recordable(const Message& m);
  std::vector<TapeEvent>* takeFor(const std::string& track);
  void releaseAll(std::vector<TapeOut>& out);
  // Lets go of the notes and pedals whose end the tape won't play: their track is silent now
  // (muted, recorded over, gone) or an edit took them away under the playhead.
  void releaseLost(std::vector<TapeOut>& out);
  std::uint64_t lostChecked_ = 0;  // version_ when it last looked through the events
  void finishTake(double now, std::optional<double> endAt = std::nullopt);
  void playUpTo(double pos, std::vector<TapeOut>& out);
};

// Drops note-offs (and pedal-ups) that have nothing to end, in time order.
void tidyEvents(std::vector<TapeEvent>& events);
// What a track plays, from its takes: each take where no later one covers it; notes are let
// go where a take stops showing. A track without takes keeps its events (loaded as they are).
void flatten(TapeTrack& t);

}  // namespace tormix::midi
