#pragma once
// WAV headers, for the recorder's takes and the exports: a plain RIFF/WAVE file while the data
// fits in 4 GiB, RF64 (EBU Tech 3306) beyond. The header is always kWavHeaderBytes long (the
// RIFF one keeps a JUNK chunk where RF64 puts its ds64), so a file being written can become
// RF64 when it closes.

#include <cstdint>
#include <vector>

namespace tormix::audio::detail {

inline constexpr std::size_t kWavHeaderBytes = 80;
enum class WavFormat : std::uint16_t { Pcm = 1, Float = 3 };

// `dataBytes`: the data chunk's size (without its pad byte; the writer adds one when odd).
inline std::vector<std::uint8_t> wavHeader(WavFormat format, int channels, unsigned rate, int bits, std::uint64_t dataBytes) {
  std::vector<std::uint8_t> h;
  h.reserve(kWavHeaderBytes);
  auto tag = [&](const char* t) { h.insert(h.end(), t, t + 4); };
  auto le = [&](std::uint64_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) h.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  };
  const std::uint64_t riffSize = kWavHeaderBytes - 8 + dataBytes + (dataBytes & 1);
  const bool rf64 = riffSize > 0xFFFFFFFFull;
  const auto blockAlign = static_cast<std::uint32_t>(channels * (bits / 8));
  tag(rf64 ? "RF64" : "RIFF");
  le(rf64 ? 0xFFFFFFFFull : riffSize, 4);
  tag("WAVE");
  tag(rf64 ? "ds64" : "JUNK");
  le(28, 4);
  le(rf64 ? riffSize : 0, 8);
  le(rf64 ? dataBytes : 0, 8);
  le(rf64 && blockAlign > 0 ? dataBytes / blockAlign : 0, 8);
  le(0, 4);  // no table
  tag("fmt ");
  le(16, 4);
  le(static_cast<std::uint16_t>(format), 2);
  le(static_cast<std::uint32_t>(channels), 2);
  le(rate, 4);
  le(static_cast<std::uint64_t>(rate) * blockAlign, 4);
  le(blockAlign, 2);
  le(static_cast<std::uint32_t>(bits), 2);
  tag("data");
  le(rf64 ? 0xFFFFFFFFull : dataBytes, 4);
  return h;
}

}  // namespace tormix::audio::detail
