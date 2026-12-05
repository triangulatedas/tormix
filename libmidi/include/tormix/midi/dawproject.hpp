#pragma once
// Export to DAWproject (docs/EXPORT.md, "DAWproject"): the open project format that Cubase 14,
// Studio One, Bitwig and others import (github.com/bitwig/dawproject). A zip with
// project.xml, metadata.xml and the audio files (audio/...).
//
// - Time is in beats at the reel's tempo (docs/RECORDER.md, "Tempo and the click"), so the DAW's bars are the
//   reel's; everything stays at the second it was played.
// - A MIDI track: one clip with what plays (notes; controllers, pedal, pitch bend and channel
//   pressure as points, 0..1 normalized, held between points).
// - An audio track: a clip per piece of a take that plays (audioPieces), its file placed 1:1
//   in time (a warp of seconds onto beats, no stretching), with the 5 ms fades.
// - Every track: name, colour, volume (linear), pan (normalized), mute; all into a master
//   with the tape's master volume.
// Tested.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "tormix/midi/tape.hpp"

namespace tormix::midi {

struct DawAudioFile {
  int channels = 1;
  unsigned sampleRate = 48000;
  double seconds = 0;
};

struct DawExport {
  std::string title;        // the reel's name
  std::string application;  // "Tormix", and its version
  std::string version;
  std::vector<TapeTrack> tracks;
  double masterDb = 0;
  TapeTempo tempo;  // the project's tempo and time signature; beats follow it
  std::function<std::string(const std::string& id)> nameOf;   // a MIDI track's name
  std::function<std::uint32_t(const std::string& id)> colorOf;  // 0xRRGGBB, 0 = none
  std::filesystem::path folder;                                  // the reel's folder (audio files)
  // A take file's format (from its header); nullopt when it can't be read.
  std::function<std::optional<DawAudioFile>(const std::string& file)> audioFile;
};

// project.xml, and the audio files it names (in the reel's folder).
struct DawProjectXml {
  std::string xml;
  std::vector<std::string> audioFiles;
};
std::expected<DawProjectXml, std::string> dawProjectXml(const DawExport& e);
// The whole .dawproject file.
std::expected<void, std::string> writeDawProject(const std::filesystem::path& file, const DawExport& e);

}  // namespace tormix::midi
