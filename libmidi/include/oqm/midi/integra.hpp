#pragma once
// Roland INTEGRA-7 helpers: which of its 19 expansions (12 SRX boards, 6 SuperNATURAL
// expansions and the PCM expansion) are loaded. The INTEGRA-7 holds up to 4 at a time and
// only reports patch names of loaded ones, so asking for the first patch of each tells.
// The request is the catalog query cubase_patchnames uses (RQ1 to 0F 00 04 02); read-only.

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "oqm/midi/message.hpp"
#include "oqm/midi/profiles.hpp"

namespace oqm::midi::integra {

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

// Asks for the name of the expansion's first patch.
Message probeRequest(const Expansion& e);
// The patch name if `m` answers the probe for `e` (the expansion is loaded); nullopt otherwise
// (another message, or zeros: not loaded).
std::optional<std::string> probeReply(const Message& m, const Expansion& e);

}  // namespace oqm::midi::integra
