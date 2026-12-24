#pragma once
// Writing sounds in the export formats (docs/EXPORT.md, "Formats"): WAV (16 and 24 bit, 32-bit float),
// FLAC (16 and 24 bit), MP3 (LAME, constant bit rate) and OGG Vorbis (quality). 16-bit gets a
// light dither (TPDF); every integer format clips at full scale. Tested.

#include <expected>
#include <filesystem>
#include <string>

#include "tormix/audio/audio_tape.hpp"

namespace tormix::audio {

enum class Format { Wav16, Wav24, WavFloat, Flac16, Flac24, Mp3, Ogg };
inline constexpr Format kFormats[] = {Format::Wav24, Format::WavFloat, Format::Wav16, Format::Flac24,
                                      Format::Flac16, Format::Mp3, Format::Ogg};

struct Encoding {
  Format format = Format::Wav24;
  int mp3Kbps = 320;        // MP3: 128 .. 320
  float oggQuality = 8.0f;  // OGG: 0 .. 10
};

[[nodiscard]] std::string extension(Format f);  // "wav", "flac", "mp3", "ogg"
[[nodiscard]] std::string formatName(const Encoding& e);  // "WAV 24-bit", "MP3 320 kbit/s"
// Writes `sound` (1 or 2 channels) to `file`, or says why it couldn't.
[[nodiscard]] std::expected<void, std::string> encode(const std::filesystem::path& file, const Sound& sound, const Encoding& e);
// The format a file name asks for ("song.flac" -> FLAC), keeping `e`'s depth and quality where
// the family matches; `e` itself when the extension is none of ours.
[[nodiscard]] Encoding encodingFor(const std::filesystem::path& file, Encoding e);

}  // namespace tormix::audio
