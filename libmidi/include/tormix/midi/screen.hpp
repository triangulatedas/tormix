#pragma once
// Pictures for controllers with a colour screen: an RGB bitmap, its PNG, and the SysEx that
// draws it. The Akai MPC Studio Mk2's 160 x 80 screen takes six PNG tiles, one SysEx each.
// Not in Akai's manuals: bcrowe306's community chart (github.com/bcrowe306/MPC-Studio-Mk2-
// Midi-Sysex-Charts) and its proof-of-concept code, read as Akai's usual SysEx frame:
//
//   F0 47 7F 4A 04 <len hi> <len lo> <7-bit packed: 20 x.lo x.hi y.lo y.hi n.lo n.hi png...> F7
//
// len = the packed bytes that follow (7 bits each); n = the PNG's size in bytes. Packing:
// each group of up to 7 bytes is led by a byte whose bit j is bit 7 of the group's byte j.

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "tormix/midi/message.hpp"

namespace tormix::midi::screen {

struct Bitmap {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgb;  // width * height * 3, rows top to bottom

  Bitmap() = default;
  Bitmap(int w, int h, std::uint32_t fill = 0);
  void set(int x, int y, std::uint32_t rgb);  // 0xRRGGBB; outside: ignored
  [[nodiscard]] std::uint32_t at(int x, int y) const;
  void fillRect(int x, int y, int w, int h, std::uint32_t rgb);
  [[nodiscard]] Bitmap crop(int x, int y, int w, int h) const;
  bool operator==(const Bitmap&) const = default;
};

// An 8-bit RGB PNG (deflated with zlib).
std::vector<std::uint8_t> encodePng(const Bitmap& b);

// 7-bit packing for SysEx: per group of up to 7 bytes, a byte with their high bits, then
// their low 7 bits.
std::vector<std::uint8_t> pack7(const std::vector<std::uint8_t>& in);

namespace mpc {
inline constexpr int kWidth = 160, kHeight = 80;
struct Tile {
  int x, y, w, h;
};
// The tiles, in the order Akai's software sends them.
inline constexpr std::array<Tile, 6> kTiles{{
    {0, 0, 60, 60}, {0, 60, 60, 20}, {60, 0, 60, 60}, {60, 60, 60, 20}, {120, 0, 40, 60}, {120, 60, 40, 20}}};
// The message that draws `tile` of `frame` (160 x 80); nullopt when the PNG is too big for
// one message (a 14-bit length).
std::optional<Message> tileMessage(const Bitmap& frame, const Tile& tile);
// The messages for the tiles that differ from `shown` (all of them without one).
std::vector<Message> frameMessages(const Bitmap& frame, const Bitmap* shown = nullptr);
}  // namespace mpc

}  // namespace tormix::midi::screen
