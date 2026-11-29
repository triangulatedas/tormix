#pragma once
// The Focusrite "Scarlett 2" USB control protocol (Scarlett 2nd/3rd gen, Clarett).
//
// Our own implementation, written from the protocol as documented by the Linux driver
// (sound/usb/mixer_scarlett2.c, by Geoffrey D. Bennett and others, who worked it out by
// watching Focusrite Control talk to an 18i20). Only facts are taken from it: command
// numbers, packet layout, port ids, offsets. See docs/SCARLETT_PLAN.md.
//
// Transport: the device's vendor-specific interface ("Focusrite Control", class 255).
//   request : class control OUT, bRequest 2, wIndex = interface, data = header + payload
//   ack     : 8 bytes on the interface's interrupt IN endpoint, bit 0 set
//   response: class control IN,  bRequest 3, wIndex = interface, data = header + payload
// Header (16 bytes, little endian): cmd u32, size u16 (payload), seq u16, error u32, pad u32.
// The sequence number goes up by one per request; the init steps reset it to 1.
//
// This file is pure: no USB, testable.

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::scarlett2 {

inline constexpr std::uint16_t kFocusriteVendorId = 0x1235;

// bRequest values on the control interface
inline constexpr std::uint8_t kRequestInit = 0;      // IN: 24 bytes, first init step
inline constexpr std::uint8_t kRequestCommand = 2;   // OUT: a command packet
inline constexpr std::uint8_t kRequestResponse = 3;  // IN: its response packet

inline constexpr std::uint32_t kNotifyAck = 0x00000001;
inline constexpr std::size_t kHeaderSize = 16;

namespace cmd {
// Read-only
inline constexpr std::uint32_t Init1 = 0x00000000;
inline constexpr std::uint32_t Init2 = 0x00000002;
inline constexpr std::uint32_t GetMeter = 0x00001001;
inline constexpr std::uint32_t GetMix = 0x00002001;
inline constexpr std::uint32_t GetMux = 0x00003001;
inline constexpr std::uint32_t GetSync = 0x00006004;
inline constexpr std::uint32_t GetData = 0x00800000;
// Change the device
inline constexpr std::uint32_t SetMix = 0x00002002;
inline constexpr std::uint32_t SetMux = 0x00003002;
inline constexpr std::uint32_t SetData = 0x00800001;
inline constexpr std::uint32_t DataCmd = 0x00800002;  // "activate" a changed setting / save
}  // namespace cmd

// DATA_CMD values: after SET_DATA, the device applies a setting when told which kind
// changed. 6 also saves the settings to the device's memory (kept when powered off).
namespace activate {
inline constexpr std::uint32_t LineOuts = 1;
inline constexpr std::uint32_t DimMute = 2;
inline constexpr std::uint32_t SwHw = 3;
inline constexpr std::uint32_t Save = 6;  // also the standalone switch
}  // namespace activate

// True for the commands that only read. Everything else changes the device.
[[nodiscard]] bool isReadOnly(std::uint32_t command);

struct Packet {
  std::uint32_t cmd = 0;
  std::uint16_t size = 0;
  std::uint16_t seq = 0;
  std::uint32_t error = 0;
  std::uint32_t pad = 0;
  std::vector<std::uint8_t> data;
};

[[nodiscard]] std::vector<std::uint8_t> encodeRequest(std::uint32_t command, std::uint16_t seq,
                                                      std::span<const std::uint8_t> payload);
[[nodiscard]] std::expected<Packet, std::string> decodePacket(std::span<const std::uint8_t> bytes);

// Checks a response against its request: same command and size, no error, matching
// sequence (except the init steps: request seq 1 may be answered with seq 0).
[[nodiscard]] std::expected<void, std::string> checkResponse(const Packet& resp, std::uint32_t command,
                                                             std::uint16_t seq, std::size_t expectedSize);

// ---------- ports and routing ----------

enum class PortType : std::uint8_t { None, Analogue, Spdif, Adat, Mix, Pcm };
inline constexpr std::size_t kPortTypes = 6;

// A port's count per direction: `sources` feed the routing (inputs, playback from the
// computer, mixer outputs); `destinations` are fed by it (outputs, recording channels to
// the computer, mixer inputs).
struct PortCount {
  int sources = 0;
  int destinations = 0;
};

struct Port {
  PortType type = PortType::None;
  int index = 0;  // 0-based within the type
  friend bool operator==(const Port&, const Port&) = default;
};

// Byte offsets of settings in the device's parameter memory (GET_DATA).
struct ConfigOffsets {
  std::uint32_t dimMute = 0;        // 2 bytes: mute (+0), dim (+1) of the monitor outputs
  std::uint32_t lineOutVolume = 0;  // s16 per line out, dB (-127..0)
  std::uint32_t muteSwitch = 0;     // 1 byte per line out
  std::uint32_t swHwSwitch = 0;     // 1 byte per line out: 1 = follows the front-panel knob
  std::uint32_t masterVolume = 0;   // s16: the front-panel monitor knob, dB
  std::uint32_t standalone = 0;     // 1 byte: keep routing when no computer is connected
};

struct MeterRange {
  int start = 0;  // first routing destination (flat index)
  int count = 0;
};

// One run of destinations in a SET_MUX table, in the order the device expects them.
// PortType::None = that many empty slots.
struct MuxRun {
  PortType type = PortType::None;
  int start = 0;
  int count = 0;
};
inline constexpr std::size_t kMuxTables = 3;  // 44.1/48 kHz, 88.2/96 kHz, 176.4/192 kHz

struct Model {
  std::string_view name;
  std::uint16_t productId = 0;
  std::array<PortCount, kPortTypes> ports{};
  std::array<std::string_view, 10> lineOutNames{};  // empty = numbered
  ConfigOffsets config;
  std::array<MeterRange, 3> meterMap{};  // meter i -> destination, in this order
  std::array<std::array<MuxRun, 7>, kMuxTables> muxTables{};  // SET_MUX layout per sample rate
};

// Known models (only the 18i20 2nd gen for now).
[[nodiscard]] const Model* findModel(std::uint16_t productId);
[[nodiscard]] std::span<const Model> models();

[[nodiscard]] int sourceCount(const Model& m);
[[nodiscard]] int destinationCount(const Model& m);
[[nodiscard]] int lineOutCount(const Model& m);
[[nodiscard]] int mixCount(const Model& m);       // mixer outputs (Mix A, B, ...)
[[nodiscard]] int mixInputCount(const Model& m);  // mixer inputs per mix

// Flat index <-> port. Order: None, Analogue, S/PDIF, ADAT, Mix, PCM (the device's order).
[[nodiscard]] std::optional<Port> sourceAt(const Model& m, int flat);
[[nodiscard]] std::optional<Port> destinationAt(const Model& m, int flat);
[[nodiscard]] int sourceIndex(const Model& m, Port p);       // -1 if none
[[nodiscard]] int destinationIndex(const Model& m, Port p);  // -1 if none

// The 12-bit id the device uses for a port in routing entries.
[[nodiscard]] std::uint16_t portId(Port p);
[[nodiscard]] std::optional<Port> portFromId(const Model& m, std::uint16_t id, bool destination);

// Names a musician reads: "Analogue in 3", "Playback 5", "Mix B" / "Monitor L", "Mixer in 4",
// "To computer 2".
[[nodiscard]] std::string sourceName(const Model& m, Port p);
[[nodiscard]] std::string destinationName(const Model& m, Port p);

// GET_MUX: one u32 per entry; low 12 bits destination id, next 12 the source id.
// Returns the source flat index for every destination (-1 = not reported).
[[nodiscard]] std::vector<int> decodeRouting(const Model& m, std::span<const std::uint8_t> data);

// SET_MUX payload for one table (0..2): pad u16, table u16, then one u32 per slot
// (destination id | source id << 12; 0 for empty slots). The device keeps one routing per
// sample-rate range; like the Linux driver we write the same routing to all three (the
// higher rates have fewer ADAT channels, so their tables are shorter).
// Fails when `routing` (source per destination) is incomplete: a partial table would
// silently disconnect outputs.
[[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> encodeSetMux(const Model& m,
                                                                                std::span<const int> routing,
                                                                                int table);

// SET_MIX payload: mix number u16, then one gain u16 per mixer input (mixInputCount).
// No answer payload; the device doesn't need an "activate" after it.
[[nodiscard]] std::vector<std::uint8_t> encodeSetMix(int mix, std::span<const std::uint16_t> gains);

// SET_DATA payload: offset u32, size u32, then `size` bytes of `value` (little endian).
[[nodiscard]] std::vector<std::uint8_t> encodeSetData(std::uint32_t offset, std::uint32_t size,
                                                      std::uint32_t value);

// ---------- levels ----------

// Mixer gain: 8192 = 0 dB, linear. 0 = off (-inf).
[[nodiscard]] double mixValueToDb(std::uint16_t value);
// dB -> mixer gain, on the device's grid: -80 .. +12 dB in 0.5 dB steps
// (int(8192 * 10^(dB/20))); at or below -80 dB: 0 (off).
inline constexpr double kMixMinDb = -80.0;
inline constexpr double kMixMaxDb = 12.0;
[[nodiscard]] std::uint16_t mixDbToValue(double db);
// Line out volume: dB, -127 (quietest) .. 0, as the device stores it.
inline constexpr int kLineOutMinDb = -127;
// Meter: 0..4095 linear peak. 0 = -inf.
[[nodiscard]] double meterToDbfs(std::uint32_t value);
// Meter i measures this destination (flat index), from the model's meter map; -1 if none.
[[nodiscard]] int meterDestination(const Model& m, int meterIndex);
// The device meters each routing source once: at the first destination (in meter order)
// it feeds; the values at later destinations fed by the same source aren't valid (on the
// 18i20 they wander 5-30 dB below the real level). Returns the level per
// source flat index (0 for sources that feed nothing).
[[nodiscard]] std::vector<std::uint32_t> levelsBySource(const Model& m, std::span<const int> routing,
                                                        std::span<const std::uint32_t> meters);

// ---------- byte helpers ----------
[[nodiscard]] std::uint16_t readLe16(std::span<const std::uint8_t> b, std::size_t at);
[[nodiscard]] std::uint32_t readLe32(std::span<const std::uint8_t> b, std::size_t at);
void appendLe16(std::vector<std::uint8_t>& out, std::uint16_t v);
void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t v);

}  // namespace tormix::scarlett2
