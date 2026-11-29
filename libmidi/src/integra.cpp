#include "oqm/midi/integra.hpp"

#include <algorithm>
#include <array>

namespace oqm::midi::integra {

namespace {

// Bank select of each expansion, from the INTEGRA-7 MIDI Implementation ("The Expansion
// Sounds corresponding to each Bank Select"): SRX tones MSB 93 / kits MSB 92, LSB per board
// (larger boards span several LSBs); ExSN tones MSB 89 / kits MSB 88; ExPCM tones 97 / kits 96.
constexpr std::array<BankRange, 2> kSrx01{{{93, 0, 0}, {92, 0, 0}}};
constexpr std::array<BankRange, 1> kSrx02{{{93, 1, 1}}};
constexpr std::array<BankRange, 2> kSrx03{{{93, 2, 2}, {92, 2, 2}}};
constexpr std::array<BankRange, 1> kSrx04{{{93, 3, 3}}};
constexpr std::array<BankRange, 2> kSrx05{{{93, 4, 6}, {92, 4, 4}}};
constexpr std::array<BankRange, 2> kSrx06{{{93, 7, 10}, {92, 7, 7}}};
constexpr std::array<BankRange, 2> kSrx07{{{93, 11, 14}, {92, 11, 11}}};
constexpr std::array<BankRange, 2> kSrx08{{{93, 15, 18}, {92, 15, 15}}};
constexpr std::array<BankRange, 2> kSrx09{{{93, 19, 22}, {92, 19, 19}}};
constexpr std::array<BankRange, 1> kSrx10{{{93, 23, 23}}};
constexpr std::array<BankRange, 1> kSrx11{{{93, 24, 24}}};
constexpr std::array<BankRange, 1> kSrx12{{{93, 26, 26}}};
constexpr std::array<BankRange, 1> kExSn1{{{89, 96, 96}}};
constexpr std::array<BankRange, 1> kExSn2{{{89, 97, 97}}};
constexpr std::array<BankRange, 1> kExSn3{{{89, 98, 98}}};
constexpr std::array<BankRange, 1> kExSn4{{{89, 99, 99}}};
constexpr std::array<BankRange, 1> kExSn5{{{89, 100, 100}}};
constexpr std::array<BankRange, 1> kExSn6{{{88, 101, 101}}};
constexpr std::array<BankRange, 2> kExPcm{{{97, 0, 3}, {96, 0, 0}}};

constexpr std::array<Expansion, 19> kExpansions{{
    {"SRX-01", "SRX-01 Dynamic Drum Kits", 93, 0, kSrx01},
    {"SRX-02", "SRX-02 Concert Piano", 93, 1, kSrx02},
    {"SRX-03", "SRX-03 Studio SRX", 93, 2, kSrx03},
    {"SRX-04", "SRX-04 Symphonique Strings", 93, 3, kSrx04},
    {"SRX-05", "SRX-05 Supreme Dance", 93, 4, kSrx05},
    {"SRX-06", "SRX-06 Complete Orchestra", 93, 7, kSrx06},
    {"SRX-07", "SRX-07 Ultimate Keys", 93, 11, kSrx07},
    {"SRX-08", "SRX-08 Platinum Trax", 93, 15, kSrx08},
    {"SRX-09", "SRX-09 World Collection", 93, 19, kSrx09},
    {"SRX-10", "SRX-10 Big Brass Ensemble", 93, 23, kSrx10},
    {"SRX-11", "SRX-11 Complete Piano", 93, 24, kSrx11},
    {"SRX-12", "SRX-12 Classic EPs", 93, 26, kSrx12},
    {"ExSN1", "ExSN1 Ethnic", 89, 96, kExSn1},
    {"ExSN2", "ExSN2 Wood Winds", 89, 97, kExSn2},
    {"ExSN3", "ExSN3 Session", 89, 98, kExSn3},
    {"ExSN4", "ExSN4 A.Guitar", 89, 99, kExSn4},
    {"ExSN5", "ExSN5 Brass", 89, 100, kExSn5},
    {"ExSN6", "ExSN6 SFX", 88, 101, kExSn6},
    {"ExPCM", "ExPCM HQ GM2 + HQ PCM Sound Collection", 97, 0, kExPcm},
}};

}  // namespace

std::span<const Expansion> expansions() { return kExpansions; }

const Expansion* expansionFor(const Patch& p) {
  for (const auto& e : kExpansions)
    for (const auto& b : e.banks)
      if (p.bankMsb == b.msb && p.bankLsb >= b.lsbFrom && p.bankLsb <= b.lsbTo) return &e;
  return nullptr;
}

Message probeRequest(const Expansion& e) {
  // F0 41 <device 10> <model 00 00 64> <RQ1 11> <addr 0F 00 04 02> <MSB LSB PC> <count 1> <sum> F7
  // (the INTEGRA-7 ignores the checksum on this request, as cubase_patchnames relies on)
  return {0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x0F, 0x00, 0x04, 0x02,
          static_cast<std::uint8_t>(e.probeMsb), static_cast<std::uint8_t>(e.probeLsb), 0x00, 0x01, 0x7F, 0xF7};
}

std::optional<std::string> probeReply(const Message& m, const Expansion& e) {
  // DT1: F0 41 dev 00 00 64 12 <addr 4> <MSB LSB PC> <category> <?> <name 16> <sum> F7
  const auto& b = m.bytes;
  if (b.size() < 33 || b[0] != 0xF0 || b[1] != 0x41 || b[4] != 0x00 || b[5] != 0x64 || b[6] != 0x12) return std::nullopt;
  if (b[11] != e.probeMsb || b[12] != e.probeLsb) return std::nullopt;  // zeros: not loaded
  std::string name(b.begin() + 16, b.begin() + 32);
  while (!name.empty() && name.back() == ' ') name.pop_back();
  return name.empty() ? std::string("?") : name;
}

}  // namespace oqm::midi::integra
