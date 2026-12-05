#pragma once
// The recorder's export (docs/EXPORT_PLAN.md) without its window: what is on the tape turned
// into files. The MIDI tracks as one MIDI file; the audio tracks as a stereo mix or as stems;
// the master (the audio tracks, and the MIDI tracks through their software instruments, with
// hardware recorded back through the interface in a real-time pass); the whole reel as a
// DAWproject. Jobs are built from the tape on the main thread (under the tape's lock where they
// read it) and rendered on another thread. The recorder view (recorder_view.hpp) runs them and
// shows what they did. No UI here: tests/test_tape_export.cpp covers it.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "tormix/audio/encode.hpp"
#include "tormix/audio/instrument.hpp"
#include "tormix/audio/offline.hpp"
#include "tormix/midi/dawproject.hpp"
#include "tormix/midi/reel.hpp"
#include "tormix/midi/tape.hpp"

namespace tormix::desktop::tape_export {

enum class Kind : std::uint8_t { Midi, Mix, Stems, Project, Master };

// A kind's file extension, without the dot: "mid", the encoding's ("wav", "flac", ...),
// "dawproject"; "" for stems (a folder).
[[nodiscard]] std::string extension(Kind kind, const audio::Encoding& encoding);
// Where an export goes when the user hasn't chosen: in `dir`, "<reel> mix.wav" (" master",
// " stems"; MIDI and the project by the reel's name alone), numbered past what is there
// ("<reel> mix 2.wav").
[[nodiscard]] std::filesystem::path numberedTarget(const std::filesystem::path& dir, const std::string& reel, Kind kind,
                                                   const audio::Encoding& encoding);
// "120 BPM 4/4", "120 BPM 4/4, 3 tempo markers".
[[nodiscard]] std::string tempoText(const midi::TapeTempo& t);

// What an export did: the line for the status bar, and what it wrote (for showing in Finder;
// empty when it failed).
struct Result {
  std::string status;
  std::filesystem::path written;
};

// A track's name as the recorder shows it.
using NameOf = std::function<std::string(const std::string& id)>;

// ---- MIDI ----
// The MIDI tracks that play (not muted, holding events), each with its name, in tape order.
[[nodiscard]] std::vector<midi::SmfTrack> midiTracks(std::span<const midi::TapeTrack> tape, const NameOf& nameOf);
// One MIDI file (format 1, the tempo map in its first track).
[[nodiscard]] Result writeMidi(const std::vector<midi::SmfTrack>& tracks, const midi::TapeTempo& tempo,
                               const std::filesystem::path& file);

// ---- mix and stems ----
// An audio track as it plays: its fader, pan and mute, and the pieces of its take files.
struct AudioTrackJob {
  std::string name;
  double volumeDb = 0, pan = 0;
  bool mute = false;
  std::vector<midi::AudioPiece> pieces;
};
struct MixJob {
  std::vector<AudioTrackJob> tracks;  // audio tracks with something to play (a mix: not the muted ones)
  double masterDb = 0;
  double end = 0;      // where the last piece ends (of every audio track, muted ones too)
  bool stems = false;  // one file per track, as recorded (no fader or pan), in a folder
  bool midi = false;   // MIDI tracks play something: they are not in it (the master has them)
  std::filesystem::path folder;  // the reel's folder (the take files)
  std::filesystem::path target;  // the file; stems: the folder
  audio::Encoding encoding;
  std::optional<double> lufs;  // a mix's loudness target; none: as mixed
};
// The audio tracks of `tape` with something to play. Folder, target, encoding and lufs are the
// caller's to fill in.
[[nodiscard]] MixJob mixJob(std::span<const midi::TapeTrack> tape, double masterDb, bool stems);
// Renders and writes it, faster than real time. Stems all run from 0:00 to the same end, so they
// line up in any program; mono stays mono; two tracks of one name get "Name", "Name 2".
[[nodiscard]] Result renderMix(const MixJob& job);

// ---- the master ----
// Where a MIDI track plays: a software instrument's id, else a MIDI output's name (both "" =
// nowhere), on which channel (0 = as recorded), and what sets its sound up first.
struct TrackSound {
  std::string instrument, device;  // device: the MIDI output's name (the key for where it comes back)
  std::string deviceName;          // as shown (the user's name for the port, else its own)
  int channel = 0;
  std::vector<midi::Message> setup;
};
// Where a hardware device comes back into the interface: a mixer channel's id and its hardware
// label ("" = not set).
struct DeviceReturn {
  std::string channel, input;
};
struct MasterJob {
  struct Clip {
    std::string file;  // in the reel's folder
    double fileStart = 0, from = 0, to = 0;
    double volumeDb = 0, pan = 0, masterDb = 0;
    bool remove = false;  // a capture: deleted once read
    std::string name{};   // a capture: the device, for the status line
  };
  std::vector<Clip> clips;
  // The software instruments (loaded offline; owned by the caller until the render is done)
  // and what each plays, by time.
  std::vector<std::pair<audio::Instrument*, std::vector<audio::TimedMessage>>> players;
  double end = 0;  // where the tape's sound ends (the instruments play on past it)
  unsigned rate = 48000;
  std::string note;  // added to the status line
  std::filesystem::path folder, target;
  audio::Encoding encoding;
  std::optional<double> lufs;  // the loudness target; none: as mixed
  double instrumentsDb = 0;    // the instruments' level, as they play live
};
// What plays in the master, read from the tape: the audio tracks' clips and the job's end; each
// software instrument's messages (several tracks may share one; set-up first, the channel as
// the track's sound says, sorted by time); the hardware devices the other tracks play.
struct MasterPlan {
  MasterJob job;  // clips and end; the rest is the caller's to fill in
  std::map<std::string, std::vector<audio::TimedMessage>> parts;  // by instrument id
  struct Hardware {
    std::string port, name;  // the MIDI output's name (the key), as shown
  };
  std::vector<Hardware> hardware;  // each device once, in tape order
  double hardwareEnd = 0;          // the last event a device plays
};
// The mixer channels hardware comes back on while the master replays it, each with the device's
// name: an audio track recorded from one of them is left out of the master, as the device plays
// its notes again (else it would sound twice). Only MIDI tracks that play (not muted, not in
// `out`, with events) count.
[[nodiscard]] std::map<std::string, std::string> replayedChannels(std::span<const midi::TapeTrack> tape, const std::set<std::string>& out,
                                                                  const std::function<TrackSound(const std::string& track)>& sound,
                                                                  const std::function<DeviceReturn(const std::string& port)>& where);
// Muted tracks and those in `out` are left out; MIDI tracks that play nowhere too; and audio
// tracks recorded from a channel replayed hardware comes back on (replayedChannels; no `where`:
// none).
[[nodiscard]] MasterPlan planMaster(std::span<const midi::TapeTrack> tape, double masterDb, const std::set<std::string>& out,
                                    const std::function<TrackSound(const std::string& track)>& sound,
                                    const std::function<DeviceReturn(const std::string& port)>& where = {});

// What the real-time pass records with (the app's RecorderAudio): inputs besides the tracks
// (ids "export:<n>"; level() and problem() take them too, as they take tracks), whether they
// are all ready, start and stop (called with the tape locked), whether the files are still
// being written; and a mixer channel's fader (dB), pan (-1..1; a stereo pair's balance) and mute.
struct CaptureSide {
  struct Capture {
    std::string id, name, input;
  };
  struct Written {
    std::string id, file;
    double fileStart = 0;
  };
  struct ChannelMix {
    double db = 0, pan = 0;
    bool mute = false;
  };
  std::function<void(std::vector<Capture>)> setCapture;
  std::function<bool()> captureReady;
  std::function<void(double at)> startCapture;
  std::function<std::vector<Written>()> stopCapture;
  std::function<bool()> captureWriting;
  // A track's (or capture's) input level (0..1), and why it can't record ("" = it can).
  std::function<float(const std::string& id)> level;
  std::function<std::string(const std::string& id)> problem;
  std::function<std::optional<ChannelMix>(const std::string& channel)> channelMix;
};
// A device recorded in the real-time pass: its capture's id, the mixer channel it comes back
// on, its name.
struct LiveDevice {
  std::string id, channel, name;
};
struct LiveInputs {
  std::vector<LiveDevice> devices;
  std::vector<CaptureSide::Capture> capture;
};
// Where each device comes back: one capture per channel (two devices into one channel, a
// submixer, are recorded once). The error names a device that has no channel.
[[nodiscard]] std::expected<LiveInputs, std::string> liveInputs(const std::vector<MasterPlan::Hardware>& hardware,
                                                                const std::function<DeviceReturn(const std::string& port)>& where);
// Renders the master and writes it: the clips through their faders and pan, each player's
// instrument offline (at the instruments' level), the loudness. Deletes the captures however
// it ends.
[[nodiscard]] Result renderMaster(MasterJob job);

// The real-time pass: the tape plays from 0:00 while the hardware is recorded where it comes
// back, on past the end until the inputs fall quiet; then the master is rendered with what was
// recorded. Main thread, once a frame.
class LivePass {
 public:
  enum class Phase : std::uint8_t { None, Waiting, Running, Closing };
  struct Transport {
    double position = 0;
    bool playing = false, recording = false;
  };
  // What it works with: the tape (runs `f` with it locked, as Deck::edit), the view following
  // the tape (and where it is now), and the audio side.
  using TapeEdit = std::function<void(midi::Tape& tape, double now, std::vector<midi::TapeOut>& out)>;
  struct Rig {
    std::function<void(const TapeEdit& f)> edit;
    std::function<Transport()> sync;
    const CaptureSide& side;
  };
  // What a step did, for the view.
  struct Outcome {
    std::string status;  // the status line ("" = as it is)
    bool ended = false;  // over without a master (cancelled, failed): `status` is the export's result
    std::optional<std::pair<double, double>> progress;  // recording: where the tape is, where it ends
    std::optional<MasterJob> render;                    // recorded: the master to render (renderMaster)
  };

  [[nodiscard]] Phase phase() const { return phase_; }
  [[nodiscard]] bool active() const { return phase_ != Phase::None; }
  // Waits for the inputs (the caller sets the capture up), from `now` (steady seconds).
  // `end`: the tape's end, then on until the hardware falls quiet.
  void begin(MasterJob job, std::vector<LiveDevice> devices, double end, double now);
  Outcome update(const Rig& rig, double now);
  // Stops it: waiting, at once (ended); running, the tape stops and what was recorded is
  // deleted once written (ended, at a later update()).
  Outcome cancel(const Rig& rig, const std::string& why);

 private:
  // The loop and click as they were (both off while it runs), back on the tape.
  void restore(midi::Tape& tape) const;
  Phase phase_ = Phase::None;
  MasterJob job_;
  std::vector<LiveDevice> devices_;
  double end_ = 0;
  double quietFor_ = 0;  // seconds the inputs have been quiet past the end
  double lastPos_ = 0;
  double stoppedAt_ = 0;
  bool loop_ = false, click_ = false;
  bool cancelled_ = false;
  std::string why_;    // when cancelled
  double since_ = 0;   // waiting since (steady seconds)
  std::vector<CaptureSide::Written> written_;
};

// ---- the project ----
// The whole reel as a DAWproject: the tape's tracks, master and tempo, with names and colours
// as the recorder shows them; the take files' formats are read (from their headers) while it
// is written.
[[nodiscard]] midi::DawExport projectExport(std::vector<midi::TapeTrack> tracks, double masterDb, const midi::TapeTempo& tempo,
                                            std::string title, std::string version, const NameOf& nameOf,
                                            const std::function<std::uint32_t(const std::string& id)>& colorOf,
                                            std::filesystem::path folder);
[[nodiscard]] Result writeProject(const midi::DawExport& e, const std::filesystem::path& file);

}  // namespace tormix::desktop::tape_export
