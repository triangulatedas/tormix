#pragma once
// The recorder's tape (docs/RECORDER_PLAN.md): MIDI tracks as timed messages, recorded and
// played like a tape machine. Pure logic: the caller passes the time (seconds on a steady
// clock) and sends what comes out; no threads, no I/O. Tested.
//
// - A track records what its rig track sent (after splits, transpose, velocity), without
//   program and bank changes. Playback goes to wherever the track points now.
// - Every recording is a take, a box on its track; the newest is on top and plays where
//   takes overlap; older ones stay underneath. A track's events are what plays, worked out
//   from its takes (flatten).
// - ARMED keeps the last seconds of every track. Record while ARMED starts the take at the
//   first note after the last silence in those seconds, back in time before the playhead
//   (the whole reel moves later when that reaches before 0:00), and also records every
//   track that played something there. That part of the take is its pre-recording.
// - Takes can be moved, trimmed, cut and deleted; every take and edit can be undone and redone.

#include <cstdint>
#include <algorithm>
#include <deque>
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

struct TapeTake {
  int id = 0;
  double begin = 0, end = 0;  // what of it is shown and plays (trimming only moves these)
  double pre = 0;             // the end of the pre-recording (ARMED); == begin when none
  std::vector<TapeEvent> events;  // tape times, sorted; may reach outside begin..end
  // An audio take: its sound file (in the reel's folder) and the tape time of its first sample.
  std::string file{};
  double fileStart = 0;
  bool operator==(const TapeTake&) const = default;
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
  // Start recording these tracks; the tape is at `at` now.
  virtual void start(const std::vector<std::string>& tracks, double at) = 0;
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
  [[nodiscard]] double position(double now) const;
  [[nodiscard]] double length() const;  // the end of the last event
  void play(double now);
  void pause(double now, std::vector<TapeOut>& out);  // stops where it is
  void locate(double position, double now, std::vector<TapeOut>& out);
  // Record; while recording: stop recording and play on (punch out).
  void record(double now, std::vector<TapeOut>& out);
  void setArmed(bool on, double now);
  // Undo and redo: every take and every edit.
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
  bool trimTake(const std::string& track, int take, double begin, double end);
  bool deleteTake(const std::string& track, int take);
  bool deletePre(const std::string& track, int take);  // its pre-recording
  bool cutTake(const std::string& track, int take, double at);
  bool cutAll(double at);  // every take under `at`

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
  double masterDb_ = 0;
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
  void startAudio(double at);
  // The clock as last told to audio_.
  bool toldPlaying_ = false;
  double toldPos_ = -1, toldWall_ = 0;
  void tellClock(double now);
  double takeStart_ = 0;
  std::vector<std::pair<std::string, std::vector<TapeEvent>>> take_;
  // ARMED: the last seconds per track, by wall time.
  std::vector<std::pair<std::string, std::deque<Buffered>>> buffer_;
  // Playback: notes and pedals the tape has started, to release on stop.
  std::vector<Sounding> sounding_;
  std::vector<std::pair<std::string, int>> pedals_;  // track, channel
  std::vector<std::vector<TapeTrack>> undo_, redo_;
  std::optional<std::vector<TapeTrack>> beforeTake_;  // the tape when Record was pressed
  double takePre_ = 0;
  int nextTake_ = 1;
  std::pair<std::string, int> lastTake_;

  void saveUndo(std::vector<TapeTrack> before);
  TapeTake* findTake(const std::string& track, int take, TapeTrack** t = nullptr);
  static bool recordable(const Message& m);
  std::vector<TapeEvent>* takeFor(const std::string& track);
  void releaseAll(std::vector<TapeOut>& out);
  void finishTake(double now, std::optional<double> endAt = std::nullopt);
  void playUpTo(double pos, std::vector<TapeOut>& out);
};

// Drops note-offs (and pedal-ups) that have nothing to end, in time order.
void tidyEvents(std::vector<TapeEvent>& events);
// What a track plays, from its takes: each take where no later one covers it; notes are let
// go where a take stops showing. A track without takes keeps its events (loaded as they are).
void flatten(TapeTrack& t);

}  // namespace tormix::midi
