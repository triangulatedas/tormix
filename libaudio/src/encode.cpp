#include "tormix/audio/encode.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <random>
#include <vector>

#include <FLAC/stream_encoder.h>
#include <lame.h>
#include <vorbis/vorbisenc.h>

#include "wav.hpp"

namespace tormix::audio {

namespace {

constexpr std::size_t kChunk = 4096;  // frames per step

struct FileCloser {
  void operator()(std::FILE* f) const { std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, FileCloser>;

// `mode`: "w+b" where the file is read back (LAME's Info tag).
File openFile(const std::filesystem::path& p, const char* mode = "wb") { return File(std::fopen(p.string().c_str(), mode)); }

// Closes `f`, saying whether everything reached the file (buffered writes fail late).
bool close(File& f) { return std::fclose(f.release()) == 0; }

// Full scale to an integer of `bits`, clipped; 16-bit with TPDF dither of one step.
class Quantizer {
 public:
  explicit Quantizer(int bits) : bits_(bits), scale_(std::ldexp(1.0, bits - 1) - 1.0) {}  // 32 bits: no int overflow
  std::int32_t operator()(float x) {
    double v = static_cast<double>(x) * scale_;
    if (bits_ <= 16) v += dist_(rng_) - dist_(rng_);
    return static_cast<std::int32_t>(std::clamp(std::lround(v), -static_cast<long>(scale_) - 1, static_cast<long>(scale_)));
  }

 private:
  int bits_;
  double scale_;
  std::mt19937 rng_{12345};
  std::uniform_real_distribution<double> dist_{0.0, 1.0};
};

void le(std::vector<std::uint8_t>& v, std::uint32_t n, int bytes) {
  for (int i = 0; i < bytes; ++i) v.push_back(static_cast<std::uint8_t>(n >> (8 * i)));
}

std::unexpected<std::string> cannotWrite(const std::filesystem::path& file) {
  return std::unexpected(std::format("cannot write {}", file.string()));
}

std::expected<void, std::string> writeWav(const std::filesystem::path& file, const Sound& s, int bits, bool isFloat) {
  const int bytes = bits / 8;
  const auto dataSize = static_cast<std::uint64_t>(s.samples.size()) * static_cast<std::uint64_t>(bytes);
  const auto h = detail::wavHeader(isFloat ? detail::WavFormat::Float : detail::WavFormat::Pcm, s.channels, s.rate, bits, dataSize);
  auto f = openFile(file);
  if (!f) return cannotWrite(file);
  std::fwrite(h.data(), 1, h.size(), f.get());
  Quantizer q(bits);
  std::vector<std::uint8_t> buf;
  for (std::size_t at = 0; at < s.samples.size(); at += kChunk * 2) {
    buf.clear();
    const auto end = std::min(s.samples.size(), at + kChunk * 2);
    for (std::size_t i = at; i < end; ++i) {
      if (isFloat) {
        std::uint32_t u = 0;
        std::memcpy(&u, &s.samples[i], 4);
        le(buf, u, 4);
      } else {
        le(buf, static_cast<std::uint32_t>(q(s.samples[i])), bytes);
      }
    }
    if (std::fwrite(buf.data(), 1, buf.size(), f.get()) != buf.size()) return cannotWrite(file);
  }
  if ((dataSize & 1) != 0 && std::fputc(0, f.get()) == EOF) return cannotWrite(file);  // RIFF pad
  if (!close(f)) return cannotWrite(file);
  return {};
}

std::expected<void, std::string> writeFlac(const std::filesystem::path& file, const Sound& s, int bits) {
  FLAC__StreamEncoder* enc = FLAC__stream_encoder_new();
  if (!enc) return std::unexpected("FLAC: out of memory");
  std::unique_ptr<FLAC__StreamEncoder, void (*)(FLAC__StreamEncoder*)> guard(enc, FLAC__stream_encoder_delete);
  FLAC__stream_encoder_set_channels(enc, static_cast<unsigned>(s.channels));
  FLAC__stream_encoder_set_bits_per_sample(enc, static_cast<unsigned>(bits));
  FLAC__stream_encoder_set_sample_rate(enc, s.rate);
  FLAC__stream_encoder_set_compression_level(enc, 5);
  FLAC__stream_encoder_set_total_samples_estimate(enc, s.frames());
  if (FLAC__stream_encoder_init_file(enc, file.string().c_str(), nullptr, nullptr) != FLAC__STREAM_ENCODER_INIT_STATUS_OK)
    return cannotWrite(file);
  Quantizer q(bits);
  std::vector<FLAC__int32> buf;
  const auto ch = static_cast<std::size_t>(s.channels);
  for (std::size_t frame = 0; frame < s.frames(); frame += kChunk) {
    const auto n = std::min(kChunk, s.frames() - frame);
    buf.resize(n * ch);
    for (std::size_t i = 0; i < n * ch; ++i) buf[i] = q(s.samples[frame * ch + i]);
    if (!FLAC__stream_encoder_process_interleaved(enc, buf.data(), static_cast<unsigned>(n)))
      return std::unexpected(std::format("FLAC: {}", FLAC__StreamEncoderStateString[FLAC__stream_encoder_get_state(enc)]));
  }
  if (!FLAC__stream_encoder_finish(enc)) return std::unexpected("FLAC: could not finish the file");
  return {};
}

std::expected<void, std::string> writeMp3(const std::filesystem::path& file, const Sound& s, int kbps) {
  lame_global_flags* gf = lame_init();
  if (!gf) return std::unexpected("MP3: out of memory");
  std::unique_ptr<lame_global_flags, int (*)(lame_global_flags*)> guard(gf, lame_close);
  lame_set_num_channels(gf, s.channels);
  lame_set_in_samplerate(gf, static_cast<int>(s.rate));
  lame_set_brate(gf, std::clamp(kbps, 32, 320));
  lame_set_mode(gf, s.channels == 1 ? MONO : JOINT_STEREO);
  lame_set_quality(gf, 2);  // high quality, still fast
  lame_set_write_id3tag_automatic(gf, 0);
  if (lame_init_params(gf) < 0) return std::unexpected(std::format("MP3: {} Hz is not possible", s.rate));
  auto f = openFile(file, "w+b");
  if (!f) return cannotWrite(file);
  std::vector<float> l(kChunk), r(kChunk);
  std::vector<unsigned char> out(kChunk * 5 / 4 + 7200);
  const auto ch = static_cast<std::size_t>(s.channels);
  for (std::size_t frame = 0; frame < s.frames(); frame += kChunk) {
    const auto n = std::min(kChunk, s.frames() - frame);
    for (std::size_t i = 0; i < n; ++i) {
      l[i] = s.samples[(frame + i) * ch];
      r[i] = ch > 1 ? s.samples[(frame + i) * ch + 1] : l[i];
    }
    const int bytes = lame_encode_buffer_ieee_float(gf, l.data(), r.data(), static_cast<int>(n), out.data(), static_cast<int>(out.size()));
    if (bytes < 0) return std::unexpected("MP3: the encoder failed");
    std::fwrite(out.data(), 1, static_cast<std::size_t>(bytes), f.get());
  }
  const int bytes = lame_encode_flush(gf, out.data(), static_cast<int>(out.size()));
  if (bytes > 0) std::fwrite(out.data(), 1, static_cast<std::size_t>(bytes), f.get());
  // The Info tag LAME left room for at the start: the length and the encoder delay (gapless).
  lame_mp3_tags_fid(gf, f.get());
  const bool failed = std::ferror(f.get()) != 0;
  if (!close(f) || failed) return cannotWrite(file);
  return {};
}

std::expected<void, std::string> writeOgg(const std::filesystem::path& file, const Sound& s, float quality) {
  vorbis_info vi;
  vorbis_info_init(&vi);
  if (vorbis_encode_init_vbr(&vi, s.channels, static_cast<long>(s.rate), std::clamp(quality, 0.0f, 10.0f) / 10.0f) != 0) {
    vorbis_info_clear(&vi);
    return std::unexpected(std::format("OGG: {} Hz is not possible", s.rate));
  }
  vorbis_comment vc;
  vorbis_comment_init(&vc);
  vorbis_comment_add_tag(&vc, "ENCODER", "Tormix");
  vorbis_dsp_state vd;
  vorbis_block vb;
  vorbis_analysis_init(&vd, &vi);
  vorbis_block_init(&vd, &vb);
  ogg_stream_state os;
  ogg_stream_init(&os, 0x546f726d);  // "Torm"
  std::string error;
  auto f = openFile(file);
  if (!f) error = std::format("cannot write {}", file.string());
  ogg_page og;
  ogg_packet op;
  auto writePage = [&] {
    std::fwrite(og.header, 1, static_cast<std::size_t>(og.header_len), f.get());
    std::fwrite(og.body, 1, static_cast<std::size_t>(og.body_len), f.get());
  };
  if (error.empty()) {
    ogg_packet header, comm, code;
    vorbis_analysis_headerout(&vd, &vc, &header, &comm, &code);
    ogg_stream_packetin(&os, &header);
    ogg_stream_packetin(&os, &comm);
    ogg_stream_packetin(&os, &code);
    while (ogg_stream_flush(&os, &og) != 0) writePage();
    const auto ch = static_cast<std::size_t>(s.channels);
    // The frames in chunks, then an empty write: the end.
    for (std::size_t frame = 0;; frame += kChunk) {
      const auto n = frame < s.frames() ? std::min(kChunk, s.frames() - frame) : 0;
      if (n > 0) {
        float** in = vorbis_analysis_buffer(&vd, static_cast<int>(n));
        for (std::size_t i = 0; i < n; ++i)
          for (std::size_t c = 0; c < ch; ++c) in[c][i] = s.samples[(frame + i) * ch + c];
      }
      vorbis_analysis_wrote(&vd, static_cast<int>(n));
      while (vorbis_analysis_blockout(&vd, &vb) == 1) {
        vorbis_analysis(&vb, nullptr);
        vorbis_bitrate_addblock(&vb);
        while (vorbis_bitrate_flushpacket(&vd, &op) != 0) {
          ogg_stream_packetin(&os, &op);
          while (ogg_stream_pageout(&os, &og) != 0) writePage();
        }
      }
      if (n == 0) break;
    }
    while (ogg_stream_flush(&os, &og) != 0) writePage();
    const bool failed = std::ferror(f.get()) != 0;
    if (!close(f) || failed) error = std::format("cannot write {}", file.string());
  }
  ogg_stream_clear(&os);
  vorbis_block_clear(&vb);
  vorbis_dsp_clear(&vd);
  vorbis_comment_clear(&vc);
  vorbis_info_clear(&vi);
  if (!error.empty()) return std::unexpected(std::move(error));
  return {};
}

}  // namespace

std::string extension(Format f) {
  switch (f) {
    case Format::Flac16:
    case Format::Flac24: return "flac";
    case Format::Mp3: return "mp3";
    case Format::Ogg: return "ogg";
    default: return "wav";
  }
}

std::string formatName(const Encoding& e) {
  switch (e.format) {
    case Format::Wav16: return "WAV 16-bit";
    case Format::Wav24: return "WAV 24-bit";
    case Format::WavFloat: return "WAV 32-bit float";
    case Format::Flac16: return "FLAC 16-bit";
    case Format::Flac24: return "FLAC 24-bit";
    case Format::Mp3: return std::format("MP3 {} kbit/s", e.mp3Kbps);
    case Format::Ogg: return std::format("OGG Vorbis, quality {:g}", e.oggQuality);
  }
  return "WAV";
}

Encoding encodingFor(const std::filesystem::path& file, Encoding e) {
  const auto ext = platform::lower(file.extension().string());
  if (ext == ".wav" && extension(e.format) != "wav") e.format = e.format == Format::Flac16 ? Format::Wav16 : Format::Wav24;
  else if (ext == ".flac" && e.format != Format::Flac16 && e.format != Format::Flac24) e.format = e.format == Format::Wav16 ? Format::Flac16 : Format::Flac24;
  else if (ext == ".mp3") e.format = Format::Mp3;
  else if (ext == ".ogg") e.format = Format::Ogg;
  return e;
}

std::expected<void, std::string> encode(const std::filesystem::path& file, const Sound& s, const Encoding& e) {
  if (s.channels < 1 || s.channels > 2) return std::unexpected("only mono and stereo can be written");
  // Written beside it, then put in its place: a failed export leaves the old file as it was.
  const auto part = std::filesystem::path(file).concat(".part");
  auto write = [&]() -> std::expected<void, std::string> {
    switch (e.format) {
      case Format::Wav16: return writeWav(part, s, 16, false);
      case Format::Wav24: return writeWav(part, s, 24, false);
      case Format::WavFloat: return writeWav(part, s, 32, true);
      case Format::Flac16: return writeFlac(part, s, 16);
      case Format::Flac24: return writeFlac(part, s, 24);
      case Format::Mp3: return writeMp3(part, s, e.mp3Kbps);
      case Format::Ogg: return writeOgg(part, s, e.oggQuality);
    }
    return std::unexpected("unknown format");
  };
  auto done = write();
  if (done) done = platform::replaceFile(part, file);
  if (done) return {};
  std::error_code ec;
  std::filesystem::remove(part, ec);
  // The messages name the file being written: the user's name for it.
  auto error = std::move(done.error());
  for (auto at = error.find(part.string()); at != std::string::npos; at = error.find(part.string()))
    error.replace(at, part.string().size(), file.string());
  return std::unexpected(std::move(error));
}

}  // namespace tormix::audio
