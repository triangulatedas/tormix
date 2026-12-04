#include "tormix/midi/screen.hpp"

#include <algorithm>
#include <cstring>

#include <zlib.h>

namespace tormix::midi::screen {

Bitmap::Bitmap(int w, int h, std::uint32_t fill) : width(w), height(h), rgb(static_cast<std::size_t>(w * h * 3)) {
  fillRect(0, 0, w, h, fill);
}

void Bitmap::set(int x, int y, std::uint32_t c) {
  if (x < 0 || y < 0 || x >= width || y >= height) return;
  auto* p = &rgb[static_cast<std::size_t>((y * width + x) * 3)];
  p[0] = static_cast<std::uint8_t>(c >> 16);
  p[1] = static_cast<std::uint8_t>(c >> 8);
  p[2] = static_cast<std::uint8_t>(c);
}

std::uint32_t Bitmap::at(int x, int y) const {
  if (x < 0 || y < 0 || x >= width || y >= height) return 0;
  const auto* p = &rgb[static_cast<std::size_t>((y * width + x) * 3)];
  return (std::uint32_t{p[0]} << 16) | (std::uint32_t{p[1]} << 8) | p[2];
}

void Bitmap::fillRect(int x, int y, int w, int h, std::uint32_t c) {
  for (int j = std::max(0, y); j < std::min(height, y + h); ++j)
    for (int i = std::max(0, x); i < std::min(width, x + w); ++i) set(i, j, c);
}

Bitmap Bitmap::crop(int x, int y, int w, int h) const {
  Bitmap out(w, h);
  for (int j = 0; j < h; ++j)
    for (int i = 0; i < w; ++i) out.set(i, j, at(x + i, y + j));
  return out;
}

namespace {
void put32(std::vector<std::uint8_t>& v, std::uint32_t n) {
  for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<std::uint8_t>(n >> s));
}

void chunk(std::vector<std::uint8_t>& png, const char* type, const std::vector<std::uint8_t>& data) {
  put32(png, static_cast<std::uint32_t>(data.size()));
  const auto start = png.size();
  png.insert(png.end(), type, type + 4);
  png.insert(png.end(), data.begin(), data.end());
  const auto crc = crc32(0, png.data() + start, static_cast<uInt>(png.size() - start));
  put32(png, static_cast<std::uint32_t>(crc));
}
}  // namespace

std::vector<std::uint8_t> encodePng(const Bitmap& b) {
  std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  std::vector<std::uint8_t> ihdr;
  put32(ihdr, static_cast<std::uint32_t>(b.width));
  put32(ihdr, static_cast<std::uint32_t>(b.height));
  ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});  // 8 bits, RGB, deflate, no filter set, no interlace
  chunk(png, "IHDR", ihdr);
  // Each row: filter type 0 (none), then its pixels.
  std::vector<std::uint8_t> raw;
  const auto row = static_cast<std::size_t>(b.width * 3);
  raw.reserve((row + 1) * static_cast<std::size_t>(b.height));
  for (int y = 0; y < b.height; ++y) {
    raw.push_back(0);
    const auto* p = b.rgb.data() + row * static_cast<std::size_t>(y);
    raw.insert(raw.end(), p, p + row);
  }
  uLongf size = compressBound(static_cast<uLong>(raw.size()));
  std::vector<std::uint8_t> z(size);
  compress2(z.data(), &size, raw.data(), static_cast<uLong>(raw.size()), Z_BEST_COMPRESSION);
  z.resize(size);
  chunk(png, "IDAT", z);
  chunk(png, "IEND", {});
  return png;
}

std::vector<std::uint8_t> pack7(const std::vector<std::uint8_t>& in) {
  std::vector<std::uint8_t> out;
  out.reserve(in.size() + in.size() / 7 + 1);
  for (std::size_t i = 0; i < in.size(); i += 7) {
    const std::size_t n = std::min<std::size_t>(7, in.size() - i);
    std::uint8_t high = 0;
    for (std::size_t j = 0; j < n; ++j)
      if (in[i + j] & 0x80) high |= static_cast<std::uint8_t>(1u << j);
    out.push_back(high);
    for (std::size_t j = 0; j < n; ++j) out.push_back(in[i + j] & 0x7F);
  }
  return out;
}

namespace mpc {

std::optional<Message> tileMessage(const Bitmap& frame, const Tile& t) {
  const auto png = encodePng(frame.crop(t.x, t.y, t.w, t.h));
  std::vector<std::uint8_t> body{0x20,
                                 static_cast<std::uint8_t>(t.x), static_cast<std::uint8_t>(t.x >> 8),
                                 static_cast<std::uint8_t>(t.y), static_cast<std::uint8_t>(t.y >> 8),
                                 static_cast<std::uint8_t>(png.size()), static_cast<std::uint8_t>(png.size() >> 8)};
  body.insert(body.end(), png.begin(), png.end());
  const auto packed = pack7(body);
  if (packed.size() > 0x3FFF) return std::nullopt;
  Message m;
  m.bytes = {0xF0, 0x47, 0x7F, 0x4A, 0x04, static_cast<std::uint8_t>(packed.size() >> 7),
             static_cast<std::uint8_t>(packed.size() & 0x7F)};
  m.bytes.insert(m.bytes.end(), packed.begin(), packed.end());
  m.bytes.push_back(0xF7);
  return m;
}

std::vector<Message> frameMessages(const Bitmap& frame, const Bitmap* shown) {
  std::vector<Message> out;
  for (const auto& t : kTiles) {
    if (shown && shown->width == frame.width && shown->height == frame.height &&
        shown->crop(t.x, t.y, t.w, t.h) == frame.crop(t.x, t.y, t.w, t.h))
      continue;
    if (auto m = tileMessage(frame, t)) out.push_back(std::move(*m));
  }
  return out;
}

}  // namespace mpc
}  // namespace tormix::midi::screen
