#include "tormix/midi/integra.hpp"
#include "tormix/midi/sysex.hpp"

#include <cassert>
#include <algorithm>
#include <array>

namespace tormix::midi::integra {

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

namespace {

constexpr std::uint8_t kModel[] = {0x00, 0x00, 0x64};

bool isDt1(const Message& m) {
  const auto& b = m.bytes;
  return b.size() >= 13 && b[0] == 0xF0 && b[1] == 0x41 && b[3] == kModel[0] && b[4] == kModel[1] &&
         b[5] == kModel[2] && b[6] == 0x12 && b.back() == 0xF7;
}

// A parameter's DT1 that arrived whole: its checksum (over address and data) adds up. (The
// catalog's answers at 0F .. aren't checked: the INTEGRA-7 is lax with those.)
bool isWholeDt1(const Message& m) {
  const auto& b = m.bytes;
  return isDt1(m) && sysex::rolandChecksum(std::span(b).subspan(7, b.size() - 9)) == b[b.size() - 2];
}

}  // namespace

bool isCatalogReply(const Message& m) { return isDt1(m) && m.bytes[7] == 0x0F; }

namespace {

std::string trimmed(const std::vector<std::uint8_t>& b, std::size_t from, std::size_t n) {
  std::string s;
  for (std::size_t i = from; i < from + n && i < b.size(); ++i) s += static_cast<char>(b[i] >= 0x20 && b[i] < 0x7F ? b[i] : ' ');
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

// RQ1 with a proper checksum: address 4 bytes, size 4 bytes.
Message rq1(std::uint32_t address, std::uint32_t size) {
  assert(sysex::isRoland7(address) && sysex::isRoland7(size) && "Roland addresses and sizes come in 7-bit bytes");
  std::vector<std::uint8_t> body;
  for (int shift : {24, 16, 8, 0}) body.push_back(static_cast<std::uint8_t>((address >> shift) & 0x7F));
  for (int shift : {24, 16, 8, 0}) body.push_back(static_cast<std::uint8_t>((size >> shift) & 0x7F));
  Message m{0xF0, 0x41, 0x10, kModel[0], kModel[1], kModel[2], 0x11};
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(checksum(body));
  m.bytes.push_back(0xF7);
  return m;
}

std::uint32_t addressOf(const Message& m) {
  const auto& b = m.bytes;
  return (std::uint32_t{b[7]} << 24) | (std::uint32_t{b[8]} << 16) | (std::uint32_t{b[9]} << 8) | b[10];
}

constexpr std::uint32_t kStudioSetCommon = 0x18000000;
constexpr std::uint32_t kMasterLevel = 0x02000005;  // System Common, Master Level
constexpr std::uint32_t kStudioSetPart1 = 0x18002000;  // part n at + (n-1) * 0x100
constexpr std::uint32_t kPartBytes = 0x0A;             // receive channel .. part level

}  // namespace

std::uint8_t checksum(std::span<const std::uint8_t> bytes) {
  unsigned sum = 0;
  for (auto b : bytes) sum += b;
  return static_cast<std::uint8_t>((128 - sum % 128) % 128);
}

Message studioSetNamesRequest() {
  // Same form as probeRequest: catalog at 0F 00 03 02, from bank 85/0 program 0, 64 entries.
  return {0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x0F, 0x00, 0x03, 0x02, 0x55, 0x00, 0x00, 0x40, 0x7F, 0xF7};
}

std::optional<StudioSetName> studioSetNameReply(const Message& m) {
  // F0 41 dev 00 00 64 12 <0F 00 03 02> <55 00 PC> <cat> <?> <name 16> <sum> F7
  const auto& b = m.bytes;
  if (!isDt1(m) || b.size() < 33 || addressOf(m) != 0x0F000302 || b[11] != 0x55 || b[12] != 0x00) return std::nullopt;
  if (b[13] >= kStudioSets) return std::nullopt;
  return StudioSetName{b[13], trimmed(b, 16, 16)};
}

Message partRequest(int number) {
  return rq1(kStudioSetPart1 + static_cast<std::uint32_t>(std::clamp(number, 1, 16) - 1) * 0x100, kPartBytes);
}

std::optional<Part> partReply(const Message& m) {
  // DT1 at 18 00 2n 00: 00 receive channel (0-15), 01 receive switch, 06 bank MSB,
  // 07 bank LSB, 08 program, 09 part level.
  const auto& b = m.bytes;
  if (!isWholeDt1(m) || b.size() < 11 + kPartBytes + 2) return std::nullopt;
  const auto a = addressOf(m);
  if ((a & 0xFFFFF0FF) != kStudioSetPart1) return std::nullopt;
  Part p;
  p.number = static_cast<int>((a >> 8) & 0x0F) + 1;
  const auto* d = b.data() + 11;
  p.channel = (d[0] & 0x0F) + 1;
  p.receive = d[1] != 0;
  p.bankMsb = d[6];
  p.bankLsb = d[7];
  p.program = d[8];
  p.level = d[9];
  return p;
}

Message studioSetCurrentNameRequest() { return rq1(kStudioSetCommon, 16); }

std::optional<std::string> studioSetCurrentNameReply(const Message& m) {
  if (!isWholeDt1(m) || m.bytes.size() < 11 + 16 + 2 || addressOf(m) != kStudioSetCommon) return std::nullopt;
  return trimmed(m.bytes, 11, 16);
}

Message masterLevelRequest() { return rq1(kMasterLevel, 1); }

Message masterLevelSet(int level) {
  const std::vector<std::uint8_t> body{0x02, 0x00, 0x00, 0x05, static_cast<std::uint8_t>(std::clamp(level, 0, kMasterLevelMax))};
  Message m{0xF0, 0x41, 0x10, kModel[0], kModel[1], kModel[2], 0x12};
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(checksum(body));
  m.bytes.push_back(0xF7);
  return m;
}

std::optional<int> masterLevelReply(const Message& m) {
  if (!isWholeDt1(m) || m.bytes.size() != 14 || addressOf(m) != kMasterLevel) return std::nullopt;
  return m.bytes[11];
}

}  // namespace tormix::midi::integra
