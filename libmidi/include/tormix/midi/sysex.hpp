#pragma once
// System exclusive (SysEx) helpers, device-independent: .syx files, hex text, and what a
// message is (manufacturer; for Roland, a data set or request with its address, checked).
// Pure; the SysEx utility in the app and sound import build on this.

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/message.hpp"

namespace tormix::midi::sysex {

// A .syx file is SysEx messages back to back (F0 ... F7 F0 ... F7). Bytes outside a message
// are skipped; a message cut off at the end of the file is an error, as is one interrupted
// by another status byte.
[[nodiscard]] std::expected<std::vector<Message>, std::string> split(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::vector<std::uint8_t> join(std::span<const Message> messages);

// "F0 41 10 00 00 64 11 ... F7": hex bytes separated by spaces, commas or nothing; "0x" and
// "$" prefixes allowed. Errors are readable ("'G1' is not a hex byte").
[[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> parseHex(std::string_view text);
// The bytes as "F0 41 10 ...", at most `maxBytes` of them (then " ... (n bytes)"); 0: all.
[[nodiscard]] std::string hex(std::span<const std::uint8_t> bytes, std::size_t maxBytes = 0);

// The universal Identity Request (F0 7E <device> 06 01 F7); most devices answer with their
// manufacturer, family and version. Device 7F = all.
[[nodiscard]] Message identityRequest(int device = 0x7F);

// What a SysEx message is, for a list.
struct Info {
  std::string manufacturer;  // "Roland", "Yamaha", "Universal (non-realtime)", "id 00 20 32"
  std::string what;          // "Data set (DT1) at 18 00 00 00, 64 bytes", "Identity reply", ...
};
[[nodiscard]] Info describe(const Message& m);

// Roland: data set (DT1, 0x12) and data request (RQ1, 0x11), with a 1..4 byte model id and
// a 4-byte address, or 3 bytes for older gear (D-50, MT-32 family, U-110, U-20).
struct Roland {
  int device = 0x10;                 // 0x10 = device id 17, the usual default
  std::vector<std::uint8_t> model;   // INTEGRA-7: 00 00 64
  std::uint8_t command = 0;          // 0x12 DT1, 0x11 RQ1
  std::uint32_t address = 0;
  int addressSize = 4;               // bytes: 4, or 3 on older gear
  std::vector<std::uint8_t> data;    // DT1: the data; RQ1: the size
  bool checksumOk = false;
};
// Recognises a Roland DT1/RQ1 by finding the model id length whose checksum fits. Also the
// handshake messages that carry an address (WSD 0x40, RQD 0x41, DAT 0x42).
[[nodiscard]] std::optional<Roland> parseRoland(const Message& m);

// The Roland handshake (older gear such as the D-50/D-05 in bulk dump): the sender asks
// (WSD), then waits for an acknowledgement (ACK) before each data block (DAT) and after the
// end (EOD). Without the answers the dump stops after the first message.
struct Handshake {
  enum class Kind : std::uint8_t { WantToSend, Data, End, Error, Reject } kind;
  int device = 0;
  std::vector<std::uint8_t> model;
};
// A handshake message from a device that expects an answer (or stops: Error, Reject).
[[nodiscard]] std::optional<Handshake> parseHandshake(const Message& m);
// ACK (0x43) / ERR (0x4E) for it.
[[nodiscard]] Message rolandAck(const Handshake& h);
[[nodiscard]] Message rolandError(const Handshake& h);
// A DAT message as the DT1 with the same address and data (same checksum), which a device
// takes without a handshake: what a .syx keeps. Other messages: unchanged.
[[nodiscard]] Message dataAsDt1(const Message& m);
// Roland checksum: (128 - sum % 128) % 128 over address and data.
[[nodiscard]] std::uint8_t rolandChecksum(std::span<const std::uint8_t> addressAndData);
// An RQ1. Address and size as Roland writes them: four 7-bit bytes (size 128 is 0x00000100,
// not 0x80); roland7() packs a plain count.
[[nodiscard]] Message rolandRequest(int device, std::span<const std::uint8_t> model, std::uint32_t address,
                                    std::uint32_t size);
// A DT1 setting `data` at `address` (four 7-bit bytes, as rolandRequest).
[[nodiscard]] Message rolandSet(int device, std::span<const std::uint8_t> model, std::uint32_t address,
                                std::span<const std::uint8_t> data);
// A name stored as `n` fixed-width ASCII bytes from `from` (patch and set names in dumps):
// unprintable bytes read as spaces, the padding at the end dropped. Stops at the data's end.
[[nodiscard]] std::string nameAt(std::span<const std::uint8_t> bytes, std::size_t from, std::size_t n);
// A plain number in Roland's 7-bit bytes: 128 -> 0x00000100.
[[nodiscard]] constexpr std::uint32_t roland7(std::uint32_t n) {
  return (n & 0x7F) | ((n >> 7) & 0x7F) << 8 | ((n >> 14) & 0x7F) << 16 | ((n >> 21) & 0x7F) << 24;
}
// Already in 7-bit bytes (no byte above 0x7F).
[[nodiscard]] constexpr bool isRoland7(std::uint32_t v) { return (v & 0x80808080u) == 0; }

}  // namespace tormix::midi::sysex
