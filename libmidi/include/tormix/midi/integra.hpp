#pragma once
// Roland INTEGRA-7 helpers: which of its 19 expansions (12 SRX boards, 6 SuperNATURAL
// expansions and the PCM expansion) are loaded. The INTEGRA-7 holds up to 4 at a time and
// only reports patch names of loaded ones, so asking for the first patch of each tells.
// The request is the catalog query cubase_patchnames uses (RQ1 to 0F 00 04 02); read-only.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "tormix/midi/message.hpp"
#include "tormix/midi/profiles.hpp"

namespace tormix::midi::integra {

struct BankRange {
  int msb;
  int lsbFrom, lsbTo;
};

struct Expansion {
  std::string_view id;    // "SRX-05", "ExSN1", "ExPCM"
  std::string_view name;  // "SRX-05 Supreme Dance"
  int probeMsb, probeLsb; // bank of its first patch
  std::span<const BankRange> banks;  // all banks its tones and kits live in
};

std::span<const Expansion> expansions();

// The expansion a patch of the INTEGRA-7 profile needs; nullptr for built-in sounds.
const Expansion* expansionFor(const Patch& p);

// An answer from the catalog (the data at 0F ..: patch and Studio Set names), loaded or not.
bool isCatalogReply(const Message& m);

// Asks for the name of the expansion's first patch.
Message probeRequest(const Expansion& e);
// The patch name if `m` answers the probe for `e` (the expansion is loaded); nullopt otherwise
// (another message, or zeros: not loaded).
std::optional<std::string> probeReply(const Message& m, const Expansion& e);

// ---- Studio Sets ------------------------------------------------------------------
// The 64 Studio Sets are user memory: their names are read from the INTEGRA-7 (the same
// catalog query, at 0F 00 03 02 for bank 85/0). One request, 64 replies.
inline constexpr int kStudioSets = 64;
Message studioSetNamesRequest();
struct StudioSetName {
  int index;  // 0..63 (the program change on the control channel)
  std::string name;
};
std::optional<StudioSetName> studioSetNameReply(const Message& m);

// One part of the Studio Set that is loaded now (the temporary Studio Set at 18 00 00 00):
// the channel it listens on and the tone it plays.
struct Part {
  int number = 0;      // 1..16
  int channel = 0;     // receive channel 1..16
  bool receive = true; // receive switch
  int bankMsb = 0, bankLsb = 0, program = 0;
  int level = 0;       // 0..127
};
Message partRequest(int number);  // RQ1 for part 1..16 (with Roland checksum)
std::optional<Part> partReply(const Message& m);
// The loaded Studio Set's name.
Message studioSetCurrentNameRequest();
std::optional<std::string> studioSetCurrentNameReply(const Message& m);

// System Common > Master Level (address 02 00 00 05, 0..127; MIDI Implementation p. 13:
// "SYSTEM:SOUND Master Level" on the device). The INTEGRA-7's digital outputs follow it.
inline constexpr int kMasterLevelMax = 127;
Message masterLevelRequest();         // RQ1, one byte
Message masterLevelSet(int level);    // DT1
std::optional<int> masterLevelReply(const Message& m);

// Roland checksum over address and data bytes.
std::uint8_t checksum(std::span<const std::uint8_t> bytes);

}  // namespace tormix::midi::integra
