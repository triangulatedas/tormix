#include <doctest/doctest.h>

#include <zlib.h>

#include "tormix/midi/screen.hpp"

using namespace tormix::midi;
using namespace tormix::midi::screen;

namespace {
std::uint32_t get32(const std::vector<std::uint8_t>& v, std::size_t at) {
  return (std::uint32_t{v[at]} << 24) | (std::uint32_t{v[at + 1]} << 16) | (std::uint32_t{v[at + 2]} << 8) | v[at + 3];
}
// Undo pack7.
std::vector<std::uint8_t> unpack7(const std::vector<std::uint8_t>& in) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; i < in.size(); i += 8) {
    const std::uint8_t high = in[i];
    for (std::size_t j = 1; j < 8 && i + j < in.size(); ++j)
      out.push_back(static_cast<std::uint8_t>(in[i + j] | ((high >> (j - 1)) & 1) << 7));
  }
  return out;
}
}  // namespace

TEST_CASE("screen: 7-bit packing") {
  CHECK(pack7({0x20, 0x78, 0x00, 0x3C, 0x00, 0x90, 0x01}) ==
        std::vector<std::uint8_t>{0x20, 0x20, 0x78, 0x00, 0x3C, 0x00, 0x10, 0x01});  // like the chart's "20 20"
  CHECK(pack7({0xFF, 0x01, 0x80, 0x02, 0x03, 0x04, 0x05, 0x86}) ==
        std::vector<std::uint8_t>{0x05, 0x7F, 0x01, 0x00, 0x02, 0x03, 0x04, 0x05, 0x01, 0x06});
  CHECK(pack7({}).empty());
}

TEST_CASE("screen: a PNG zlib and a viewer can read") {
  Bitmap b(3, 2, 0x102030);
  b.set(2, 1, 0xFF8000);
  const auto png = encodePng(b);
  REQUIRE(png.size() > 8 + 25 + 12 + 12);
  CHECK(std::vector<std::uint8_t>(png.begin(), png.begin() + 8) ==
        std::vector<std::uint8_t>{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'});
  CHECK(get32(png, 8) == 13);
  CHECK(std::string(png.begin() + 12, png.begin() + 16) == "IHDR");
  CHECK(get32(png, 16) == 3);
  CHECK(get32(png, 20) == 2);
  // The IHDR's CRC.
  CHECK(get32(png, 29) == static_cast<std::uint32_t>(crc32(0, png.data() + 12, 17)));
  const auto idatLen = get32(png, 33);
  CHECK(std::string(png.begin() + 37, png.begin() + 41) == "IDAT");
  std::vector<std::uint8_t> raw(2 * (1 + 9));
  auto rawLen = static_cast<uLongf>(raw.size());
  REQUIRE(uncompress(raw.data(), &rawLen, png.data() + 41, idatLen) == Z_OK);
  CHECK(rawLen == raw.size());
  CHECK(raw == std::vector<std::uint8_t>{0, 0x10, 0x20, 0x30, 0x10, 0x20, 0x30, 0x10, 0x20, 0x30,
                                         0, 0x10, 0x20, 0x30, 0x10, 0x20, 0x30, 0xFF, 0x80, 0x00});
  CHECK(std::string(png.end() - 8, png.end() - 4) == "IEND");
}

TEST_CASE("screen: an MPC Studio Mk2 tile message") {
  Bitmap frame(mpc::kWidth, mpc::kHeight, 0x000000);
  frame.fillRect(120, 60, 40, 20, 0x4FC3FF);
  const auto m = mpc::tileMessage(frame, mpc::kTiles[5]);
  REQUIRE(m);
  const auto& b = m->bytes;
  CHECK(std::vector<std::uint8_t>(b.begin(), b.begin() + 5) == std::vector<std::uint8_t>{0xF0, 0x47, 0x7F, 0x4A, 0x04});
  CHECK(b.back() == 0xF7);
  for (std::size_t i = 1; i + 1 < b.size(); ++i) CHECK(b[i] < 0x80);
  // The length counts the packed bytes after it.
  const std::size_t len = (std::size_t{b[5]} << 7) | b[6];
  CHECK(len == b.size() - 8);
  const auto body = unpack7(std::vector<std::uint8_t>(b.begin() + 7, b.end() - 1));
  CHECK(body[0] == 0x20);
  CHECK(body[1] == 120);
  CHECK(body[2] == 0);
  CHECK(body[3] == 60);
  CHECK(body[4] == 0);
  const std::size_t pngSize = body[5] | std::size_t{body[6]} << 8;
  CHECK(pngSize == body.size() - 7);
  CHECK(std::vector<std::uint8_t>(body.begin() + 7, body.end()) == encodePng(frame.crop(120, 60, 40, 20)));
}

TEST_CASE("screen: the length matches the community chart's formula where that formula holds") {
  // The chart: (packed PNG + 16) + (packed PNG / 128 * 128 - 8), as two bytes. That is our
  // 7-bit length (packed PNG + 8, the 8 being the packed tile header) while the packed PNG
  // and packed PNG + 8 fall in the same 128.
  for (int seed = 1; seed < 40; ++seed) {
    Bitmap frame(mpc::kWidth, mpc::kHeight, 0);
    for (int i = 0; i < seed * 7; ++i) frame.set((i * 37) % 60, (i * 11) % 60, static_cast<std::uint32_t>(i * 2654435761u) & 0xFFFFFF);
    const auto m = mpc::tileMessage(frame, mpc::kTiles[0]);
    REQUIRE(m);
    const std::size_t len = (std::size_t{m->bytes[5]} << 7) | m->bytes[6];
    const std::size_t encPng = len - 8;
    if (encPng / 128 != (encPng + 8) / 128) continue;
    const std::size_t chart = encPng + 16 + encPng / 128 * 128 - 8;
    CHECK(m->bytes[5] == ((chart >> 8) & 0xFF));
    CHECK(m->bytes[6] == (chart & 0xFF));
  }
}

TEST_CASE("screen: only the tiles that changed are sent again") {
  Bitmap a(mpc::kWidth, mpc::kHeight, 0);
  CHECK(mpc::frameMessages(a).size() == 6);
  Bitmap b = a;
  b.set(130, 70, 0xFFFFFF);  // tile 6 only
  const auto changed = mpc::frameMessages(b, &a);
  REQUIRE(changed.size() == 1);
  CHECK(changed[0] == *mpc::tileMessage(b, mpc::kTiles[5]));
  CHECK(mpc::frameMessages(b, &b).empty());
}
