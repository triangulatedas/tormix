#include "tormix/midi/sound_import.hpp"

#include <algorithm>
#include <array>
#include <functional>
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
  return sysex::nameAt(bytes, kU110NameAt, kU110NameLen);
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

// ---- Boss GX-700 ------------------------------------------------------------------------
constexpr std::uint8_t kGx700Model = 0x79;
constexpr int kGx700Patches = 200;
constexpr int kGx700User = 100;
constexpr std::size_t kGx700NameAt = 0x0E;  // in a patch's first message (pp 00 00 00)
constexpr std::size_t kGx700NameLen = 12;
constexpr int kGx700Programs = 128;
constexpr std::uint32_t kGx700MapAt = 0x02000100;  // 02 00 01 00: the program change map

// Presets 101-200 (ROM): read from a GX-700 on 2026-11-30.
constexpr std::array<std::string_view, 100> kGx700Presets{
    "STUDIO SPACE", "TUBE STACK", "SPACE OCTAVE", "EDDIES CH", "WAH SHIFTER", "METAL BOTTOM", "CLEAN CUTTIN",
    "1s:2s DELAY", "SUPER PHASER", "ANALOG OC", "JC-120 CLEAN", "VINTAGE TWIN", "MATCH DRIVE", "FAT BG DRIVE",
    "MS STACK", "SLDN LEAD", "5150 STEREO", "CRUNCH TWIN1", "BG 3VOICE", "OU812 STACK", "VINTAGE OD", "TURBO OD",
    "BLUES DRIVE", "DISTORTION", "TURBO DIST", "METAL ZONE", "FUZZzz...", "LIGHT CRUNCH", "CHORD DRIVE",
    "SIZZLE DIST", "SUBOCTAVE", "1NOTE CHORD", "FLANGE DRIVE", "MUTE PHASE", "AUTO VIBRATO", "INTE-RINGMOD",
    "IYA CRUNCH", "ROTARY", "SUPER CH", "STEP PHASER", "JAZZ TONE", "MID CUTTIN'", "COOL FUSION", "GRAYDON",
    "LANDAU JUICE", "LARRY'S 335", "RITE CHORUS", "LEE'S 335", "N RODGERS?", "HOLLOW BODY", "GATE SOLO",
    "LAUGHING", "PANNING WAH", "BIYO DRIVE", "NO RING", "CRUNCH TWIN2", "BG POWER STK", "SHARP DETUNE",
    "BLUES ECHO", "TREMOLO", "OD VINTAGE", "UK CRUNCH", "LUKE SPREAD", "HARD RIFF", "TEXAS FLOOD", "SLASH ZONE",
    "HARD SOLO", "DUB DRIVE", "METALLIC DS", "GRUNGE ECHO", "CLN ARPEGGIO", "ANALOG DELAY", "CARNIVAL",
    "ACOUSTICRISP", "TEMPO DELAY", "DRY BLUES", "INST MELODY", "VAI ECHO", "MIDRANGE DS", "TREBLE DRIVE",
    "RETRO TREMO", "'60s BK BEAT", "SURF MUSIC", "AMERICAN PH", "MODERN JIMI", "KOSS STACK", "RAY SLIDE",
    "VINTAGE", "VINTAGE SOLO", "BRIAN ECHO", "STRAT STACK", "STEREO DRIVE", "AUTO UP WAH", "TALKING MOD",
    "WINDOWS", "CAN'T STOP", "PEDAL WAH", "EXP HUMANIZE", "EXP P.SHIFT", "EXP DlyTIME"
};

constexpr std::uint32_t kGx700ChannelAt = 0x11;  // in the system block: receive channel - 1
constexpr std::uint32_t kGx700OmniAt = 0x12;     // 1 = omni on

struct Gx700Dump {
  std::map<int, std::string> names;      // patch 1-200 -> name
  int channel = 0;                       // receive channel 1-16, 0 = not in the dump
  bool omni = false;
  std::map<std::uint32_t, std::uint8_t> map;  // program change map bytes, by offset (0-255)
};

Gx700Dump gx700(std::span<const Message> messages) {
  Gx700Dump d;
  for (const auto& m : messages) {
    const auto r = sysex::parseRoland(m);
    if (!r || r->command != 0x12 || r->model != std::vector<std::uint8_t>{kGx700Model} || r->addressSize != 4) continue;
    const int area = static_cast<int>((r->address >> 24) & 0x7F);
    const int pp = static_cast<int>((r->address >> 16) & 0x7F);
    if ((area == 0 || area == 1) && pp < kGx700User && (r->address & 0xFFFF) == 0 &&
        r->data.size() >= kGx700NameAt + kGx700NameLen) {
      d.names[area * kGx700User + pp + 1] = sysex::nameAt(r->data, kGx700NameAt, kGx700NameLen);
    } else if (area == 2 && ((r->address >> 16) & 0x7F) == 0) {
      // System block: keep what falls in the map (02 00 01 00 - 02 00 02 7F).
      const auto at = linear(r->address & 0xFFFFFF);
      if (at <= kGx700ChannelAt && at + r->data.size() > kGx700ChannelAt)
        d.channel = (r->data[kGx700ChannelAt - at] & 0x0F) + 1;
      if (at <= kGx700OmniAt && at + r->data.size() > kGx700OmniAt) d.omni = r->data[kGx700OmniAt - at] != 0;
      const auto mapAt = linear(kGx700MapAt & 0xFFFFFF);
      for (std::size_t i = 0; i < r->data.size(); ++i) {
        const auto a = at + static_cast<std::uint32_t>(i);
        if (a >= mapAt && a < mapAt + 2 * kGx700Programs) d.map[a - mapAt] = r->data[i];
      }
    }
  }
  return d;
}

// Program n (0-127) -> patch (1-200); the factory map (n + 1) without a complete map.
std::vector<int> gx700Programs(const Gx700Dump& d) {
  std::vector<int> out(kGx700Programs);
  const bool haveMap = d.map.size() == 2 * kGx700Programs;
  for (int n = 0; n < kGx700Programs; ++n) {
    int patch = n + 1;
    if (haveMap) {
      const auto k = static_cast<std::uint32_t>(2 * n);
      patch = (d.map.at(k) & 0x0F) << 4 | (d.map.at(k + 1) & 0x0F);
    }
    out[static_cast<std::size_t>(n)] = patch >= 1 && patch <= kGx700Patches ? patch : n + 1;
  }
  return out;
}

// ---- Roland GR-55 ------------------------------------------------------------------------
const std::vector<std::uint8_t> kGr55Model{0x00, 0x00, 0x53};
constexpr int kGr55User = 297;
constexpr std::size_t kGr55NameLen = 16;

// User patch names in a dump, by index 0-296 (a name request's answer, or a whole patch).
std::map<int, std::string> gr55Names(std::span<const Message> messages) {
  std::map<int, std::string> out;
  for (const auto& m : messages) {
    const auto r = sysex::parseRoland(m);
    if (!r || r->command != 0x12 || r->model != kGr55Model || r->addressSize != 4) continue;
    const int a1 = static_cast<int>((r->address >> 24) & 0x7F), a2 = static_cast<int>((r->address >> 16) & 0x7F);
    const int index = (a1 - 0x20) * 128 + a2;
    if (a1 < 0x20 || index >= kGr55User || (r->address & 0xFFFF) > 1) continue;
    const std::size_t at = 1 - (r->address & 0xFFFF);  // the name starts at offset 00 01
    if (r->data.size() < at + kGr55NameLen) continue;
    out[index] = sysex::nameAt(r->data, at, kGr55NameLen);
  }
  return out;
}

// ---- Alesis MidiVerb 4 -------------------------------------------------------------------
constexpr std::array<std::uint8_t, 5> kMv4Header{0xF0, 0x00, 0x00, 0x0E, 0x11};
constexpr std::size_t kMv4Program = 42;  // bytes per program
constexpr std::size_t kMv4NameAt = 2, kMv4NameLen = 8;
constexpr int kMv4Programs = 128;

// The 128 User program names in a "Send MIDI Sysex: All" dump; empty if there is none.
std::vector<std::string> midiverb4Names(std::span<const Message> messages) {
  for (const auto& m : messages) {
    const auto& b = m.bytes;
    if (b.size() != 7 + kMv4Programs * kMv4Program + 1 || !std::equal(kMv4Header.begin(), kMv4Header.end(), b.begin()) ||
        b[6] != 0x03 || b.back() != 0xF7)
      continue;
    std::vector<std::string> names;
    for (int k = 0; k < kMv4Programs; ++k) {
      const std::size_t at = 7 + static_cast<std::size_t>(k) * kMv4Program + kMv4NameAt;
      std::string name;
      for (std::size_t i = at; i < at + kMv4NameLen; ++i)
        name += b[i] >= 0x20 && b[i] < 0x7F ? static_cast<char>(b[i]) : ' ';
      while (!name.empty() && name.back() == ' ') name.pop_back();
      names.push_back(std::move(name));
    }
    return names;
  }
  return {};
}

// The MIDI channel in a MidiVerb 4 dump's header (byte 5 = channel - 1); 0 if none.
int midiverb4Channel(std::span<const Message> messages) {
  for (const auto& m : messages)
    if (m.bytes.size() > 6 && std::equal(kMv4Header.begin(), kMv4Header.end(), m.bytes.begin()) && m.bytes[5] < 16)
      return m.bytes[5] + 1;
  return 0;
}

std::string gr55Number(int k) { return std::format("{:02}-{}", k / 3 + 1, k % 3 + 1); }

std::string gx700Name(const Gx700Dump& d, int patch) {
  if (auto it = d.names.find(patch); it != d.names.end()) return it->second;
  if (patch > kGx700User) return std::string(kGx700Presets[static_cast<std::size_t>(patch - kGx700User - 1)]);
  return {};
}

}  // namespace

namespace {

using Result = std::expected<InstrumentProfile, std::string>;
// A dump read as one device's: what it holds, and how to make the profile from it (the
// parsed data captured, so a dump is parsed once).
struct Reading {
  Found found;
  std::function<Result(const InstrumentProfile* existing, Options options)> build;
};
using Reader = std::optional<Reading> (*)(std::span<const Message>);

std::optional<Reading> readU110(std::span<const Message> messages) {
  auto patches = u110Patches(messages);
  if (patches.empty()) return std::nullopt;
  Found f{"Roland U-110", std::format("{} patch{}", patches.size(), patches.size() == 1 ? "" : "es"), "u-110", {}, {}};
  return Reading{std::move(f), [patches = std::move(patches)](const InstrumentProfile*, Options) -> Result {
    if (patches.size() < static_cast<std::size_t>(kU110Patches))
      return std::unexpected(std::format("the dump has {} of the {} patches; dump all of them", patches.size(), kU110Patches));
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
    return p;
  }};
}

std::optional<Reading> readD05(std::span<const Message> messages) {
  auto names = d05Names(messages);
  if (names.empty()) return std::nullopt;
  Found f{"Roland D-05", std::format("{} patch{} (one user bank)", names.size(), names.size() == 1 ? "" : "es"), "d-05", {}, {}};
  for (int u = 1; u <= 8; ++u) f.banks.push_back(std::format("U{}", u));
  f.bankQuestion = "Which user bank did you dump? (the group selected on the D-05)";
  return Reading{std::move(f), [names = std::move(names)](const InstrumentProfile* existing, Options options) -> Result {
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
  }};
}

std::optional<Reading> readMidiverb4(std::span<const Message> messages) {
  auto names = midiverb4Names(messages);
  if (names.empty()) return std::nullopt;
  const int channel = midiverb4Channel(messages);
  return Reading{Found{"Alesis MidiVerb 4", "the 128 User programs", "midiverb-4", {}, {}},
                 [names = std::move(names), channel](const InstrumentProfile* existing, Options) -> Result {
                   if (!existing || existing->id != "midiverb-4")
                     return std::unexpected("the built-in MidiVerb 4 list is missing");
                   // Rename the User bank (bank select 1); the Preset bank stays.
                   InstrumentProfile p = *existing;
                   p.channel = channel;
                   for (auto& x : p.patches)
                     if (x.bankMsb == 1 && x.program >= 0 && x.program < kMv4Programs) {
                       const auto& n = names[static_cast<std::size_t>(x.program)];
                       x.name = n.empty() ? std::format("User {:03}", x.program) : std::format("{:03} {}", x.program, n);
                     }
                   return p;
                 }};
}

std::optional<Reading> readGr55(std::span<const Message> messages) {
  auto names = gr55Names(messages);
  if (names.empty()) return std::nullopt;
  Found f{"Roland GR-55", std::format("{} of the {} user patch names", names.size(), kGr55User), "gr-55", {}, {}};
  return Reading{std::move(f), [names = std::move(names)](const InstrumentProfile* existing, Options) -> Result {
    if (!existing || existing->id != "gr-55") return std::unexpected("the built-in GR-55 list is missing");
    // Rename the USER patches (bank MSB 0-2) that the dump names; the rest stays.
    InstrumentProfile p = *existing;
    for (auto& x : p.patches) {
      if (x.bankMsb < 0 || x.bankMsb > 2) continue;
      const int k = x.bankMsb * 128 + x.program;
      if (auto it = names.find(k); it != names.end())
        x.name = it->second.empty() ? gr55Number(k) : std::format("{} {}", gr55Number(k), it->second);
    }
    return p;
  }};
}

std::optional<Reading> readGx700(std::span<const Message> messages) {
  auto g = gx700(messages);
  if (g.names.empty() && g.map.empty()) return std::nullopt;
  int user = 0, preset = 0;
  for (const auto& [n, _] : g.names) (n <= kGx700User ? user : preset)++;
  std::string what = std::format("{} user and {} preset patches", user, preset);
  what += g.map.size() == 2 * kGx700Programs ? ", program change map" : ", no program change map (the factory one is used)";
  if (g.channel > 0) what += g.omni ? "; it receives on every channel (omni)" : std::format("; it receives on channel {}", g.channel);
  return Reading{Found{"Boss GX-700", what, "gx-700", {}, {}}, [g = std::move(g)](const InstrumentProfile*, Options) -> Result {
    const auto programs = gx700Programs(g);
    int missing = 0;
    for (int patch : programs)
      if (patch <= kGx700User && !g.names.contains(patch)) ++missing;
    if (missing > 0)
      return std::unexpected(std::format("{} of the programs select user patches the dump doesn't have; get all user patches",
                                         missing));
    // An effects unit: program change only (no bank select, no CC7/CC10 volume or pan).
    InstrumentProfile p;
    p.id = "gx-700";
    p.name = "Boss GX-700";
    p.manufacturer = "Boss";
    p.bank = InstrumentProfile::Bank::None;
    p.volumeCc = false;
    p.panCc = false;
    if (!g.omni) p.channel = g.channel;  // its MIDI CHANNEL setting, if the dump has the system block
    for (int n = 0; n < kGx700Programs; ++n) {
      const int patch = programs[static_cast<std::size_t>(n)];
      Patch x;
      x.program = n;
      x.name = std::format("{} {}", patch, gx700Name(g, patch));
      x.category = std::format("{} patch {}", patch <= kGx700User ? "User" : "Preset", patch);
      p.patches.push_back(std::move(x));
    }
    return p;
  }};
}

// Every format, in the one order both recognise() and read() try them.
constexpr std::array<Reader, 5> kReaders{readU110, readD05, readMidiverb4, readGr55, readGx700};

std::optional<Reading> reading(std::span<const Message> messages) {
  for (const auto r : kReaders)
    if (auto found = r(messages)) return found;
  return std::nullopt;
}

}  // namespace

std::optional<Found> recognise(std::span<const Message> messages) {
  auto r = reading(messages);
  return r ? std::optional(std::move(r->found)) : std::nullopt;
}

std::expected<InstrumentProfile, std::string> read(std::span<const Message> messages, const InstrumentProfile* existing,
                                                   Options options) {
  if (auto r = reading(messages)) return r->build(existing, options);
  return std::unexpected(
      "no sounds this version of Tormix can read (supported: Roland U-110, D-05 and GR-55, Boss GX-700, "
      "Alesis MidiVerb 4 dumps)");
}

namespace {
// The 297 user patch names, one request each (as the GR FloorBoard editor asks). Only these
// addresses: a request past the user area (22 29 on) crashed a GR-55.
Ask gr55Ask() {
  Ask a{"the names of its 297 user patches", "about 30 seconds", {}};
  for (int k = 0; k < kGr55User; ++k)
    a.requests.push_back(sysex::rolandRequest(0x10, kGr55Model,
                                              static_cast<std::uint32_t>((0x20 + k / 128) << 24 | (k % 128) << 16 | 1),
                                              kGr55NameLen));
  a.quietSeconds = 0.02;
  a.timeoutSeconds = 0.5;
  a.skipUnanswered = true;
  return a;
}
}  // namespace

std::vector<DeviceType> deviceTypes() {
  // The GX-700 answers requests on device id 00 (and 7F), whatever its MIDI channel; it
  // answers with whole patches whatever the size says: 00 63 0D 7F covers 100.
  const std::array<std::uint8_t, 1> gx{kGx700Model};
  return {
      DeviceType{"gx-700", "Boss GX-700",
                 "On the GX-700: TUNER/UTILITY, then PARAMETER to BULK DUMP; set start and end, press WRITE.",
                 "On the GX-700: TUNER/UTILITY, then PARAMETER to MIDI BULK LOAD; it waits for the data.",
                 Ask{"all 200 patches and the program change map",
                     "about 2 minutes: the GX-700 sends slowly",
                     {sysex::rolandRequest(0, gx, 0x00000000, 0x00630D7F),
                      sysex::rolandRequest(0, gx, 0x01000000, 0x00630D7F),
                      sysex::rolandRequest(0, gx, 0x02000000, 0x0000027F)}}},
      DeviceType{"gr-55", "Roland GR-55",
                 "The GR-55 can't send its patches from the panel: let Tormix ask it.", {}, gr55Ask()},
      DeviceType{"midiverb-4", "Alesis MidiVerb 4",
                 "On the MidiVerb 4: UTIL, then EDIT/PAGE to page 6 (Send MIDI Sysex); choose All, press the "
                 "flashing UTIL.",
                 {}, std::nullopt},
      DeviceType{"d-05", "Roland D-05",
                 "On the D-05: FUNCTION, B.Dump, then SHIFT+F1 (BulkDump.O). It sends the user bank selected now.",
                 {}, std::nullopt},
      DeviceType{"u-110", "Roland U-110", "On the U-110: start a bulk dump of its patches (see its manual).", {},
                 std::nullopt},
  };
}

}  // namespace tormix::midi::soundimport
