#pragma once
// Sound import: a device's dump (SysEx, from the device or a .syx file) as an instrument
// profile with the device's own sound names. One reader per device format; pure, tested.
//
// Readers:
//   Roland U-110: a patch dump (64 patches, two DT1 messages each, at 02 pp 00; model 23,
//   3-byte addresses; the data split into 4-bit halves, low half first; the name is bytes
//   4-13 of a patch's first message). A patch is a whole-module setup (a scene): program
//   change n (0-based) on the control channel, 16.
//   Roland D-05 (and D-50): a one-way bulk dump of one user bank (BulkDump.O: SHIFT+F1 in
//   Function > B.Dump): DT1, model 14, 3-byte addresses, the 64 patches from 02-00-00, 448
//   address units apart; the name is 18 characters at the patch's offset 00-03-00, in the
//   D-50's code (0 space, 1-26 A-Z, 27-52 a-z, 53-61 1-9, 62 0, 63 -). The dump doesn't
//   say which user bank (U1-U8) it is: the user picks. Built on the built-in D-05 list.

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/midi/profiles.hpp"

namespace tormix::midi::soundimport {

// What a set of messages holds, if a reader knows it.
struct Found {
  std::string device;     // "Roland U-110"
  std::string what;       // "64 patches"
  std::string profileId;  // the profile it fills: "u-110"
  // When the dump doesn't say where it belongs: the choices ("U1".."U8") and what they are.
  std::vector<std::string> banks;
  std::string bankQuestion;  // "Which user bank was dumped?"
};
[[nodiscard]] std::optional<Found> recognise(std::span<const Message> messages);

struct Options {
  int bank = -1;  // index into Found::banks, when it has choices
};
// The sounds as an instrument profile (Found::profileId). `existing`: that profile as it is
// now (imported before, or built in), to build on, so other banks are kept; may be null.
// Readable errors ("the dump has 40 of the 64 patches", "choose the bank").
[[nodiscard]] std::expected<InstrumentProfile, std::string> read(std::span<const Message> messages,
                                                                 const InstrumentProfile* existing = nullptr,
                                                                 Options options = {});

}  // namespace tormix::midi::soundimport
