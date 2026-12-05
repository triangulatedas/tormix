#pragma once
// UCNET framing as spoken by PreSonus ucdaemon (see PROTOCOL.md).
// Pure functions, no I/O, so everything here is unit-testable.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/types.hpp"

namespace tormix::ucnet {

inline constexpr std::uint16_t kDefaultPort = 49154;  // where ucdaemon usually listens, not always
// ucdaemon announces each device on this UDP port every few seconds ("DA").
inline constexpr std::uint16_t kDiscoveryPort = 47809;

// What an announcement tells: ucdaemon's TCP port (it picks a new one when it starts again,
// not always 49154) and the device's mixer endpoint (a new one each time the device comes
// back: 0x66, then 0x69 after switching it off and on).
struct Announcement {
  std::uint16_t port = 0;
  std::uint8_t mixer = 0;
  bool operator==(const Announcement&) const = default;
};
// "UC\0\1", the port little-endian (where other packets have their length), "DA", the mixer
// endpoint as the source; nullopt for anything else.
[[nodiscard]] std::optional<Announcement> parseAnnouncement(std::span<const std::byte> datagram);

// Endpoints inside ucdaemon, addressed by the dst byte of the cbytes.
inline constexpr std::uint8_t kEndpointMidi = 0x65;
inline constexpr std::uint8_t kEndpointMixer = 0x66;  // the first; a device that comes back gets another (Announcement)
inline constexpr std::uint8_t kEndpointDevices = 0x67;

struct Packet {
  std::string type;  // two ASCII chars: "JM", "ZM", "PV", "KA", "UM", ...
  std::uint8_t src = 0;
  std::uint8_t dst = 0;
  std::vector<std::byte> payload;
};

// The packet on the wire; empty when its body doesn't fit the header's 16-bit length.
[[nodiscard]] std::vector<std::byte> encode(const Packet& packet);

// Splits a TCP byte stream (or UDP datagrams) into packets.
class StreamDecoder {
 public:
  void feed(std::span<const std::byte> data);
  [[nodiscard]] std::optional<Packet> next();
  [[nodiscard]] std::size_t skippedBytes() const { return skipped_; }

 private:
  std::vector<std::byte> buffer_;
  std::size_t skipped_ = 0;
};

// --- builders ---
[[nodiscard]] Packet makeUdpAnnounce(std::uint8_t endpoint, std::uint16_t udpPort);  // "UM"
[[nodiscard]] Packet makeJson(std::uint8_t src, std::uint8_t dst, std::string_view json);  // "JM"
[[nodiscard]] Packet makeKeepAlive(std::uint8_t src, std::uint8_t dst);  // "KA"
[[nodiscard]] Packet makeParamValue(std::uint8_t src, std::uint8_t dst, std::string_view path, float value);  // "PV"
// "PS" text value: path \0, 2 zero bytes, UTF-8 text \0. "PC" color: path \0, 2 zero bytes, u32 LE 0xAABBGGRR.
[[nodiscard]] Packet makeStringValue(std::uint8_t src, std::uint8_t dst, std::string_view path, std::string_view text);
[[nodiscard]] Packet makeColorValue(std::uint8_t src, std::uint8_t dst, std::string_view path, std::uint32_t abgr);
// "FR" file request: u16 LE request id, name, two zero bytes. "Listscene" lists the stored scenes.
[[nodiscard]] Packet makeFileRequest(std::uint8_t src, std::uint8_t dst, std::uint16_t requestId, std::string_view name);

// --- parsers ---
// JSON text of a "JM" packet, or the decompressed body of "ZM"/"ZB".
[[nodiscard]] std::expected<std::string, Error> jsonText(const Packet& packet);

struct ParamValueMsg {
  std::string path;
  float value = 0.0f;
};
[[nodiscard]] std::expected<ParamValueMsg, Error> parseParamValue(const Packet& packet);

// "FD" file data: u16 LE request id, 12 header bytes (lengths), then the file content (JSON for "List..." requests).
struct FileDataMsg {
  std::uint16_t requestId = 0;
  std::string content;
};
[[nodiscard]] std::expected<FileDataMsg, Error> parseFileData(const Packet& packet);

struct StringValueMsg {
  std::string path;
  std::string text;
};
[[nodiscard]] std::expected<StringValueMsg, Error> parseStringValue(const Packet& packet);

// "PC": a color parameter. Same layout as PV, but the 4 value bytes are a u32 color.
struct ColorValueMsg {
  std::string path;
  std::uint32_t value = 0;  // as the device stores it (see quantum::colorFromDevice)
};
[[nodiscard]] std::expected<ColorValueMsg, Error> parseColorValue(const Packet& packet);

// "MS" meter datagram (UDP): "UC\0\1", 2 bytes, "MS", cbytes, "levl", u16 offset,
// u16 count, then count x u16 LE levels (65535 = full scale), then a trailer.
struct MeterMsg {
  std::uint16_t offset = 0;
  std::vector<std::uint16_t> levels;
};
[[nodiscard]] std::expected<MeterMsg, Error> parseMeters(std::span<const std::byte> datagram);

}  // namespace tormix::ucnet
