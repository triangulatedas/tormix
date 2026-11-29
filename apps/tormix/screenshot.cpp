#include "screenshot.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <vector>

#include <SDL3/SDL_opengl.h>
#include <zlib.h>

namespace tormix::desktop {

namespace {

void putU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<std::uint8_t>(v >> s));
}

void chunk(std::vector<std::uint8_t>& out, const char* type, const std::vector<std::uint8_t>& data) {
  putU32(out, static_cast<std::uint32_t>(data.size()));
  const auto start = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  const auto crc = crc32(0, out.data() + start, static_cast<uInt>(out.size() - start));
  putU32(out, static_cast<std::uint32_t>(crc));
}

}  // namespace

std::expected<std::vector<std::uint8_t>, std::string> encodePng(int width, int height, std::span<const std::uint8_t> rgba) {
  if (width <= 0 || height <= 0) return std::unexpected("empty image");
  const auto w = static_cast<std::size_t>(width);
  const auto h = static_cast<std::size_t>(height);
  if (rgba.size() != w * h * 4) return std::unexpected("pixels don't match the size");
  // PNG scanlines: filter byte 0 + RGBA.
  std::vector<std::uint8_t> raw;
  raw.reserve(h * (1 + w * 4));
  for (std::size_t y = 0; y < h; ++y) {
    raw.push_back(0);
    const auto* row = rgba.data() + y * w * 4;
    raw.insert(raw.end(), row, row + w * 4);
  }
  uLongf compLen = compressBound(static_cast<uLong>(raw.size()));
  std::vector<std::uint8_t> comp(compLen);
  if (compress2(comp.data(), &compLen, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK)
    return std::unexpected("zlib compression failed");
  comp.resize(compLen);

  std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  std::vector<std::uint8_t> ihdr;
  putU32(ihdr, static_cast<std::uint32_t>(width));
  putU32(ihdr, static_cast<std::uint32_t>(height));
  ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA, no interlace
  chunk(png, "IHDR", ihdr);
  chunk(png, "IDAT", comp);
  chunk(png, "IEND", {});
  return png;
}

std::expected<void, std::string> writePng(const std::filesystem::path& file, int width, int height,
                                          std::span<const std::uint8_t> rgba) {
  auto png = encodePng(width, height, rgba);
  if (!png) return std::unexpected(png.error());
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  if (!out) return std::unexpected("cannot write " + file.string());
  out.write(reinterpret_cast<const char*>(png->data()), static_cast<std::streamsize>(png->size()));
  return {};
}

std::expected<void, std::string> writeFramebufferPng(const std::filesystem::path& file, int width, int height) {
  if (width <= 0 || height <= 0) return std::unexpected("empty framebuffer");
  const auto w = static_cast<std::size_t>(width);
  const auto h = static_cast<std::size_t>(height);
  std::vector<std::uint8_t> pixels(w * h * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  std::vector<std::uint8_t> flipped(pixels.size());  // GL is bottom-up
  for (std::size_t y = 0; y < h; ++y)
    std::copy_n(pixels.data() + (h - 1 - y) * w * 4, w * 4, flipped.data() + y * w * 4);
  return writePng(file, width, height, flipped);
}

}  // namespace tormix::desktop
