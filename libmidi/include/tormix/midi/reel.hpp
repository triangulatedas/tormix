#pragma once
// Reels: the recorder's tape on disk (docs/RECORDER_PLAN.md). A reel is a folder:
//   reel.json            its tracks (id, kind, Record/mute/hidden, an audio track's name and
//                        input) and which file holds each MIDI track
//   <track name>.mid     one Standard MIDI File per MIDI track, for Cubase as well: 120 BPM
//                        at 500 ticks per beat, so a tick is a millisecond and nothing
//                        implies bars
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
// `tempo`: the file's tempo and time signature (ticks follow it); bar 1 at the tempo's offset
// is the file's start only when offset is 0 (otherwise the music keeps its seconds).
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
