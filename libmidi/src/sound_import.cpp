#include "tormix/midi/sound_import.hpp"

#include <format>
#include <algorithm>
#include <map>

#include "tormix/midi/sysex.hpp"

namespace tormix::midi::soundimport {

namespace {

// ---- Roland U-110 ----------------------------------------------------------------------
constexpr std::uint8_t kU110Model = 0x23;
constexpr int kU110Patches = 64;
constexpr std::size_t kU110NameAt = 4;   // in a patch's decoded bytes
constexpr std::size_t kU110NameLen = 10;

// The U-110's patch messages: patch index -> its first message's decoded bytes.
std::map<int, std::vector<std::uint8_t>> u110Patches(std::span<const Message> messages) {
  std::map<int, std::vector<std::uint8_t>> out;
  for (const auto& m : messages) {
    const auto r = sysex::parseRoland(m);
    if (!r || r->command != 0x12 || r->model != std::vector<std::uint8_t>{kU110Model} || r->addressSize != 3) continue;
    const int area = static_cast<int>((r->address >> 16) & 0x7F);
    const int slot = static_cast<int>((r->address >> 8) & 0x7F);
    if (area != 0x02 || slot % 2 != 0 || r->data.size() < 2 * (kU110NameAt + kU110NameLen)) continue;
    std::vector<std::uint8_t> bytes;  // two 4-bit halves per byte, low half first
    for (std::size_t i = 0; i + 1 < r->data.size(); i += 2)
      bytes.push_back(static_cast<std::uint8_t>((r->data[i] & 0x0F) | ((r->data[i + 1] & 0x0F) << 4)));
    out[slot / 2] = std::move(bytes);
  }
  return out;
}

std::string u110Name(const std::vector<std::uint8_t>& bytes) {
  std::string name;
  for (std::size_t i = kU110NameAt; i < kU110NameAt + kU110NameLen && i < bytes.size(); ++i)
    name += bytes[i] >= 0x20 && bytes[i] < 0x7F ? static_cast<char>(bytes[i]) : ' ';
  while (!name.empty() && name.back() == ' ') name.pop_back();
  return name;
}

// ---- Roland D-05 / D-50 -----------------------------------------------------------------
constexpr std::uint8_t kD50Model = 0x14;
constexpr int kD05Patches = 64;
constexpr std::uint32_t kD05First = 2u << 14;  // 02-00-00, as a linear 7-bit address
constexpr std::uint32_t kD05Stride = 448;      // 03-40 apart
constexpr std::uint32_t kD05NameAt = 3u << 7;  // offset 00-03-00
constexpr std::size_t kD05NameLen = 18;
constexpr int kD05BankMsb = 87;

std::uint32_t linear(std::uint32_t address) {  // 3 bytes of 7 bits
  return ((address >> 16) & 0x7F) << 14 | ((address >> 8) & 0x7F) << 7 | (address & 0x7F);
}

// The D-05's patch names in a dump, by patch (0-63); only complete names.
std::map<int, std::string> d05Names(std::span<const Message> messages) {
  std::map<std::uint32_t, std::uint8_t> mem;  // linear address -> byte
  for (const auto& m : messages) {
    const auto r = sysex::parseRoland(m);
    if (!r || (r->command != 0x12 && r->command != 0x42) || r->model != std::vector<std::uint8_t>{kD50Model} ||
        r->addressSize != 3)
      continue;  // data sets: DT1, or DAT from a handshake dump
    const auto at = linear(r->address);
    for (std::size_t i = 0; i < r->data.size(); ++i) mem[at + static_cast<std::uint32_t>(i)] = r->data[i];
  }
  static constexpr std::string_view kCode = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234567890-";
  std::map<int, std::string> out;
  for (int k = 0; k < kD05Patches; ++k) {
    const auto at = kD05First + static_cast<std::uint32_t>(k) * kD05Stride + kD05NameAt;
    std::string name;
    bool complete = true;
    for (std::uint32_t i = 0; i < kD05NameLen && complete; ++i) {
      auto it = mem.find(at + i);
      if (it == mem.end()) complete = false;
      else name += it->second < kCode.size() ? kCode[it->second] : '?';
    }
    if (!complete) continue;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    out[k] = name;
  }
  return out;
}

}  // namespace

std::optional<Found> recognise(std::span<const Message> messages) {
  if (const auto p = u110Patches(messages); !p.empty())
    return Found{"Roland U-110", std::format("{} patch{}", p.size(), p.size() == 1 ? "" : "es"), "u-110", {}, {}};
  if (const auto n = d05Names(messages); !n.empty()) {
    Found f{"Roland D-05", std::format("{} patch{} (one user bank)", n.size(), n.size() == 1 ? "" : "es"), "d-05", {}, {}};
    for (int u = 1; u <= 8; ++u) f.banks.push_back(std::format("U{}", u));
    f.bankQuestion = "Which user bank did you dump? (the group selected on the D-05)";
    return f;
  }
  return std::nullopt;
}

std::expected<InstrumentProfile, std::string> read(std::span<const Message> messages, const InstrumentProfile* existing,
                                                   Options options) {
  if (const auto names = d05Names(messages); !names.empty()) {
    if (names.size() < static_cast<std::size_t>(kD05Patches))
      return std::unexpected(std::format("the dump has {} of the {} patches; dump the whole bank", names.size(), kD05Patches));
    if (options.bank < 0 || options.bank > 7) return std::unexpected("choose the user bank the dump came from");
    InstrumentProfile p;
    if (existing && existing->id == "d-05") p = *existing;
    else {
      p.id = "d-05";
      p.name = "Roland D-05";
      p.manufacturer = "Roland";
      p.bank = InstrumentProfile::Bank::MsbLsb;
    }
    // Replace that bank's patches (or add them), keep the rest.
    std::erase_if(p.patches, [&](const Patch& x) { return x.bankMsb == kD05BankMsb && x.bankLsb == options.bank; });
    const auto group = std::format("U{}: User {}", options.bank + 1, options.bank + 1);
    std::vector<Patch> bank;
    for (const auto& [k, name] : names) {
      Patch x;
      x.bankMsb = kD05BankMsb;
      x.bankLsb = options.bank;
      x.program = k;
      x.name = name.empty() ? std::format("U{}-{}{}", options.bank + 1, k / 8 + 1, k % 8 + 1) : name;
      x.group = group;
      bank.push_back(std::move(x));
    }
    // In bank order: user banks first (by LSB), then the rest as they were.
    auto pos = std::ranges::find_if(p.patches, [&](const Patch& x) {
      return x.bankMsb != kD05BankMsb || x.bankLsb > options.bank;
    });
    p.patches.insert(pos, bank.begin(), bank.end());
    return p;
  }
  const auto patches = u110Patches(messages);
  if (patches.empty())
    return std::unexpected("no sounds this version of Tormix can read (supported: Roland U-110 and D-05 dumps)");
  // A U-110 patch is the whole module's setup (its parts, their tones and channels): chosen
  // with a program change on the control channel (16 unless changed on the unit). A program
  // change on a part's channel picks that part's tone instead.
  InstrumentProfile p;
  p.id = "u-110";
  p.name = "Roland U-110";
  p.manufacturer = "Roland";
  p.bank = InstrumentProfile::Bank::None;
  p.scenes.name = "Patch";
  p.scenes.channel = 16;
  p.scenes.count = kU110Patches;
  p.scenes.names.assign(static_cast<std::size_t>(kU110Patches), {});
  for (const auto& [index, bytes] : patches) {
    auto name = u110Name(bytes);
    p.scenes.names[static_cast<std::size_t>(index)] = name.empty() ? std::format("Patch {}", index + 1) : name;
  }
  if (patches.size() < static_cast<std::size_t>(kU110Patches))
    return std::unexpected(std::format("the dump has {} of the {} patches; dump all of them", patches.size(), kU110Patches));
  return p;
}

}  // namespace tormix::midi::soundimport
