#include "tormix/midi/sound_import.hpp"

#include <format>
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

}  // namespace

std::optional<Found> recognise(std::span<const Message> messages) {
  if (const auto p = u110Patches(messages); !p.empty())
    return Found{"Roland U-110", std::format("{} patch{}", p.size(), p.size() == 1 ? "" : "es")};
  return std::nullopt;
}

std::expected<InstrumentProfile, std::string> read(std::span<const Message> messages) {
  const auto patches = u110Patches(messages);
  if (patches.empty()) return std::unexpected("no sounds this version of Tormix can read (supported: Roland U-110 patch dumps)");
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
