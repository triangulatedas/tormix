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
//   Boss GX-700: DT1, model 79, 4-byte addresses. Patches 1-100 (user) at 00 pp 00 00 and
//   101-200 (preset) at 01 pp 00 00, 14 messages each (pp ss 00 00, ss = 00-0D); the name is
//   12 ASCII characters at offset 0E of the first. The system block at 02 00 00 00 holds the
//   program change map at 02 00 01 00: 128 entries of two 4-bit halves (high first), each the
//   patch (1-200) that program change n selects. The GX-700 has no bank select, so the list
//   is the 128 programs, named after their patches. Preset names are ROM (built in), so a
//   dump of the user patches alone is enough; without the map, the factory one (n = n).
//   Roland GR-55: DT1, model 00 00 53, 4-byte addresses. User patch n (0-296, 01-1..99-3) at
//   20+n/128 n%128 00 00; its 16-character name at offset 00 01 (Tormix asks for the names
//   only). Builds on the built-in GR-55 list (presets and program changes), renaming USER.
//   Alesis MidiVerb 4: "Send MIDI Sysex: All" (UTIL page 6) sends F0 00 00 0E 11 <channel-1>
//   03, then the 128 User programs, 42 bytes each, the 8-character name at bytes 2-9 (as
//   seen in a dump: the format isn't documented). Renames the User bank of the built-in list.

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

// Devices Tormix knows how to get sounds from: how to start a dump on each, and the read
// requests Tormix can send itself (sent one after another, each when the device has gone
// quiet after answering the last).
struct Ask {
  std::string what;  // "all 200 patches and the program change map"
  std::string note;  // "takes about 2 minutes"
  std::vector<Message> requests;
  // The next request goes out when the device has been quiet this long after answering.
  double quietSeconds = 1.5;
  // No answer within this long: stop (or, with skipUnanswered, go on with the next request).
  double timeoutSeconds = 5.0;
  bool skipUnanswered = false;
};
struct DeviceType {
  std::string id;          // the profile it fills: "gx-700"
  std::string name;        // "Boss GX-700"
  std::string dumpHow;     // how to start a dump on the device
  std::string receiveHow;  // what to do on the device before sending it data ("" = nothing)
  std::optional<Ask> ask;  // when Tormix can ask for it
};
[[nodiscard]] std::vector<DeviceType> deviceTypes();

}  // namespace tormix::midi::soundimport
