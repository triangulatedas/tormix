#pragma once
// Sound import: a device's dump (SysEx, from the device or a .syx file) as an instrument
// profile with the device's own sound names. One reader per device format; pure, tested.
//
// Readers:
//   Roland U-110: a patch dump (Bulk dump of the patches: 64 patches, two DT1 messages each,
//   at 02 pp 00; the data split into 4-bit halves, low half first; the name is bytes 4-13 of
//   a patch's first message). Patch n is program change n (0-based).

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "tormix/midi/message.hpp"
#include "tormix/midi/profiles.hpp"

namespace tormix::midi::soundimport {

// What a set of messages holds, if a reader knows it.
struct Found {
  std::string device;  // "Roland U-110"
  std::string what;    // "64 patches"
};
[[nodiscard]] std::optional<Found> recognise(std::span<const Message> messages);

// The sounds as an instrument profile (id from the device, e.g. "u-110"). Readable errors
// ("the dump has 40 of the 64 patches").
[[nodiscard]] std::expected<InstrumentProfile, std::string> read(std::span<const Message> messages);

}  // namespace tormix::midi::soundimport
