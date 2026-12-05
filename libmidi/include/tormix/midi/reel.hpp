#pragma once
// Reels: the recorder's tape on disk (docs/RECORDER.md, "Reels on disk"). A reel is a folder:
//   reel.json            its tracks (id, kind, Record/mute/hidden, an audio track's name and
//                        input) and which file holds each MIDI track
//   <track name>.mid     what a MIDI track plays, a Standard MIDI File for Cubase as well:
//                        120 BPM at 500 ticks per beat, so a tick is a millisecond and
//                        nothing implies bars
//   <track> take <n>.mid each MIDI take on its own (same timing)
//   <name>-<n>.wav       each audio take (written by the audio side)
//   recorded.json        what the reel was recorded with (rig_file.hpp)
// Tested.

#include <expected>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "tormix/midi/tape.hpp"

namespace tormix::midi {

inline constexpr int kSmfTicksPerBeat = 500;
inline constexpr int kSmfTempo = 500000;  // microseconds per beat: 120 BPM

// A format 0 file with the events (and an end-of-track at the last one).
std::vector<std::uint8_t> writeSmf(const std::vector<TapeEvent>& events, const std::string& trackName = {});
// A format 1 file: a first track with the tempo, then one per entry with its name and events
// (export: "the master", every MIDI track in one file).
struct SmfTrack {
  std::string name;
  std::vector<TapeEvent> events;
};
// `tempo`: the reel's tempo map; the file carries its tempo and time-signature changes and
// ticks are quarter notes on it, so bar 1 is the file's start (0:00).
std::vector<std::uint8_t> writeSmf(const std::vector<SmfTrack>& tracks, const TapeTempo& tempo = {});
// Any format 0 or 1 file: every track's channel messages, in seconds (tempo changes followed).
std::expected<std::vector<TapeEvent>, std::string> readSmf(std::span<const std::uint8_t> bytes);

struct Reel {
  std::string name;  // the folder's name
  std::vector<TapeTrack> tracks;
  TapeMarkers markers;
  double masterDb = 0;  // the tape's audio master
  TapeTempo tempo;
  std::vector<std::string> problems;  // what couldn't be read (a take's missing file): the rest loads
};
// `nameOf` gives a MIDI track's name for its file ("Piano.mid"); audio tracks have theirs.
std::expected<void, std::string> saveReel(const std::filesystem::path& dir, const std::vector<TapeTrack>& tracks,
                                          const std::function<std::string(const std::string& id)>& nameOf,
                                          const TapeMarkers& markers = {}, double masterDb = 0, const TapeTempo& tempo = {});
std::expected<Reel, std::string> loadReel(const std::filesystem::path& dir);
// The reels in a folder (subfolders with a reel.json), newest first.
std::vector<std::filesystem::path> listReels(const std::filesystem::path& folder);

}  // namespace tormix::midi
