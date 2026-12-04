#include <doctest/doctest.h>

#include <array>

#include "tormix/midi/sysex.hpp"

using namespace tormix::midi;
using namespace tormix::midi::sysex;

TEST_CASE("sysex: .syx files split into messages and join back") {
  const std::vector<std::uint8_t> file{0xF0, 0x41, 0x10, 0xF7, 0x00, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7};
  auto msgs = split(file);
  REQUIRE(msgs);
  REQUIRE(msgs->size() == 2);  // the stray 00 between them is skipped
  CHECK((*msgs)[0].bytes == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0xF7});
  CHECK(join(*msgs) == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0xF7, 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7});

  CHECK_FALSE(split(std::vector<std::uint8_t>{0xF0, 0x41, 0x10}));        // no end
  CHECK_FALSE(split(std::vector<std::uint8_t>{0xF0, 0x41, 0x90, 0xF7}));  // broken by a status byte
  CHECK(split(std::vector<std::uint8_t>{})->empty());
}

TEST_CASE("sysex: hex text") {
  auto b = parseHex("F0 41,10 0x00 $64 f7");
  REQUIRE(b);
  CHECK(*b == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x64, 0xF7});
  CHECK(*parseHex("F04110F7") == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0xF7});
  auto bad = parseHex("F0 G1 F7");
  REQUIRE_FALSE(bad);
  CHECK(bad.error() == "'G1' is not a hex byte");
  CHECK(hex(std::vector<std::uint8_t>{0xF0, 0x41, 0xF7}) == "F0 41 F7");
  CHECK(hex(std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0xF7}, 2) == "F0 41 ... (4 bytes)");
}

TEST_CASE("sysex: Roland requests and data sets") {
  // INTEGRA-7 (model 00 00 64), request 64 bytes at 18 00 00 00 (the temporary Studio Set).
  const std::vector<std::uint8_t> model{0x00, 0x00, 0x64};
  const auto rq = rolandRequest(0x10, model, 0x18000000, 0x40);
  CHECK(rq.bytes == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x18, 0x00, 0x00, 0x00,
                                              0x00, 0x00, 0x00, 0x40, 0x28, 0xF7});
  auto r = parseRoland(rq);
  REQUIRE(r);
  CHECK(r->model == model);
  CHECK(r->command == 0x11);
  CHECK(r->address == 0x18000000);
  CHECK(describe(rq).manufacturer == "Roland");
  CHECK(describe(rq).what == "Data request (RQ1) at 18 00 00 00");

  // A data set with a one-byte model id and a 3-byte address (a U-110, model 23): found
  // by its checksum.
  Message dt;
  dt.bytes = {0xF0, 0x41, 0x0F, 0x23, 0x12, 0x02, 0x04, 0x00, 0x05, 0x06, 0x00, 0xF7};
  dt.bytes[dt.bytes.size() - 2] = rolandChecksum(std::vector<std::uint8_t>{0x02, 0x04, 0x00, 0x05, 0x06});
  auto d = parseRoland(dt);
  REQUIRE(d);
  CHECK(d->model == std::vector<std::uint8_t>{0x23});
  CHECK(d->addressSize == 3);
  CHECK(d->address == 0x020400);
  CHECK(d->data == std::vector<std::uint8_t>{0x05, 0x06});
  CHECK(describe(dt).what == "Data set (DT1) at 02 04 00, 2 bytes");

  // A wrong checksum: not taken for a DT1.
  dt.bytes[dt.bytes.size() - 2] ^= 0x01;
  CHECK_FALSE(parseRoland(dt));
}

TEST_CASE("sysex: identity request and reply, manufacturers") {
  CHECK(identityRequest().bytes == std::vector<std::uint8_t>{0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7});
  CHECK(describe(identityRequest()).what == "Identity request");
  Message reply;
  reply.bytes = {0xF0, 0x7E, 0x10, 0x06, 0x02, 0x41, 0x64, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0xF7};
  CHECK(describe(reply).what == "Identity reply: Roland");
  Message behringer;
  behringer.bytes = {0xF0, 0x00, 0x20, 0x32, 0x01, 0xF7};
  CHECK(describe(behringer).manufacturer == "Behringer");
}

#include "tormix/midi/integra.hpp"

TEST_CASE("integra: Tormix's own catalog answers are recognised, loaded or not") {
  // A name answer for an expansion that isn't loaded: zeros, but still a catalog answer (0F ..).
  Message zeros;
  zeros.bytes = {0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x12, 0x0F, 0x00, 0x04, 0x02};
  zeros.bytes.resize(33, 0x00);
  zeros.bytes.push_back(0x00);
  zeros.bytes.push_back(0xF7);
  CHECK(integra::isCatalogReply(zeros));
  CHECK_FALSE(integra::probeReply(zeros, integra::expansions()[0]));
  // A data set elsewhere (the temporary Studio Set at 18 ..) is not.
  zeros.bytes[7] = 0x18;
  CHECK_FALSE(integra::isCatalogReply(zeros));
}

TEST_CASE("integra: System Master Level, read and set") {
  using namespace tormix::midi;
  // Address 02 00 00 05, size 1; checksums as the INTEGRA-7 MIDI Implementation computes them.
  CHECK(integra::masterLevelRequest().bytes ==
        std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01, 0x78, 0xF7});
  const auto set = integra::masterLevelSet(90);
  CHECK(set.bytes == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x12, 0x02, 0x00, 0x00, 0x05, 0x5A, 0x1F, 0xF7});
  CHECK(integra::masterLevelReply(set) == 90);  // the device answers with the same DT1
  CHECK(integra::masterLevelSet(300).bytes[11] == 127);
  CHECK_FALSE(integra::masterLevelReply(integra::studioSetCurrentNameRequest()));
}

#include <format>

#include "tormix/midi/sound_import.hpp"

namespace {
// A U-110 patch message: DT1 at 02 slot 00, 64 bytes as 128 4-bit halves (low first).
Message u110Message(int slot, const std::string& name) {
  std::vector<std::uint8_t> bytes(64, 0);
  for (std::size_t i = 0; i < name.size() && i < 10; ++i) bytes[4 + i] = static_cast<std::uint8_t>(name[i]);
  std::vector<std::uint8_t> body{0x02, static_cast<std::uint8_t>(slot), 0x00};
  for (auto b : bytes) {
    body.push_back(b & 0x0F);
    body.push_back(b >> 4);
  }
  Message m;
  m.bytes = {0xF0, 0x41, 0x0F, 0x23, 0x12};
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(rolandChecksum(body));
  m.bytes.push_back(0xF7);
  return m;
}
}  // namespace

TEST_CASE("sound import: a Roland U-110 patch dump becomes its patch list") {
  std::vector<Message> dump;
  for (int p = 0; p < 64; ++p) {
    dump.push_back(u110Message(p * 2, p == 0 ? "Ac.Piano  " : std::format("Patch{:02}", p)));
    dump.push_back(u110Message(p * 2 + 1, ""));  // the second half of the patch
  }
  REQUIRE(dump[0].bytes.size() == 138);  // as the real device sends them
  auto found = soundimport::recognise(dump);
  REQUIRE(found);
  CHECK(found->device == "Roland U-110");
  CHECK(found->what == "64 patches");

  auto prof = soundimport::read(dump);
  REQUIRE(prof);
  CHECK(prof->id == "u-110");
  CHECK(prof->bank == InstrumentProfile::Bank::None);
  // Patches are whole-module setups, recalled on the control channel: scenes.
  CHECK(prof->patches.empty());
  CHECK(prof->scenes.name == "Patch");
  CHECK(prof->scenes.channel == 16);
  CHECK(prof->scenes.count == 64);
  REQUIRE(prof->scenes.names.size() == 64);
  CHECK(prof->scenes.names[0] == "Ac.Piano");  // trailing spaces trimmed
  CHECK(prof->scenes.names[63] == "Patch63");

  // The names survive the instrument file.
  auto again = profileFromJson(profileToJson(*prof));
  REQUIRE(again);
  CHECK(again->scenes.names == prof->scenes.names);

  // Half a dump: recognised, but not imported.
  dump.resize(40);
  CHECK(soundimport::recognise(dump)->what == "20 patches");
  auto partial = soundimport::read(dump);
  REQUIRE_FALSE(partial);
  CHECK(partial.error() == "the dump has 20 of the 64 patches; dump all of them");

  // Other SysEx: nothing.
  const std::array other{identityRequest()};
  CHECK_FALSE(soundimport::recognise(other));
}

namespace {
// A D-05/D-50 one-way bulk dump of one user bank: patch memory from 02-00-00, in 256-byte DT1
// chunks (model 14, 3-byte addresses). Names in the D-50's 64-character code.
std::vector<Message> d05Dump(const std::vector<std::string>& names) {
  constexpr std::string_view code = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234567890-";
  std::vector<std::uint8_t> mem(64 * 448, 0);
  for (std::size_t k = 0; k < names.size(); ++k)
    for (std::size_t i = 0; i < 18; ++i) {
      const char c = i < names[k].size() ? names[k][i] : ' ';
      mem[k * 448 + 384 + i] = static_cast<std::uint8_t>(code.find(c));
    }
  std::vector<Message> out;
  for (std::size_t at = 0; at < mem.size(); at += 256) {
    const std::uint32_t lin = (2u << 14) + static_cast<std::uint32_t>(at);
    std::vector<std::uint8_t> body{static_cast<std::uint8_t>((lin >> 14) & 0x7F), static_cast<std::uint8_t>((lin >> 7) & 0x7F),
                                   static_cast<std::uint8_t>(lin & 0x7F)};
    body.insert(body.end(), mem.begin() + static_cast<std::ptrdiff_t>(at),
                mem.begin() + static_cast<std::ptrdiff_t>(std::min(at + 256, mem.size())));
    Message m;
    m.bytes = {0xF0, 0x41, 0x00, 0x14, 0x12};
    m.bytes.insert(m.bytes.end(), body.begin(), body.end());
    m.bytes.push_back(rolandChecksum(body));
    m.bytes.push_back(0xF7);
    out.push_back(std::move(m));
  }
  return out;
}
}  // namespace

TEST_CASE("sound import: a Roland D-05 user bank dump fills the bank it came from") {
  std::vector<std::string> names(64);
  for (int k = 0; k < 64; ++k) names[static_cast<std::size_t>(k)] = std::format("My Patch {}", k + 1);
  names[0] = "Fantasia-2";
  const auto dump = d05Dump(names);
  auto found = soundimport::recognise(dump);
  REQUIRE(found);
  CHECK(found->device == "Roland D-05");
  CHECK(found->profileId == "d-05");
  REQUIRE(found->banks.size() == 8);
  CHECK(found->banks[2] == "U3");

  // Without a bank: asked for.
  CHECK_FALSE(soundimport::read(dump));

  // Into U3, on top of the built-in list: U3 renamed, the rest kept.
  const InstrumentProfile* builtin = nullptr;
  for (const auto& p : builtinProfiles())
    if (p.id == "d-05") builtin = &p;
  REQUIRE(builtin);
  auto prof = soundimport::read(dump, builtin, {.bank = 2});
  REQUIRE(prof);
  CHECK(prof->patches.size() == builtin->patches.size());
  auto find = [&](int lsb, int program) -> const Patch* {
    for (const auto& p : prof->patches)
      if (p.bankMsb == 87 && p.bankLsb == lsb && p.program == program) return &p;
    return nullptr;
  };
  REQUIRE(find(2, 0));
  CHECK(find(2, 0)->name == "Fantasia-2");
  CHECK(find(2, 63)->name == "My Patch 64");
  auto builtinName = [&](int lsb, int program) {
    for (const auto& p : builtin->patches)
      if (p.bankMsb == 87 && p.bankLsb == lsb && p.program == program) return p.name;
    return std::string{};
  };
  CHECK(find(0, 0)->name == builtinName(0, 0));  // another user bank: as it was
  CHECK(find(8, 0)->name == "Fantasia");         // the presets: as they were
  CHECK(prof->ports == builtin->ports);
}

TEST_CASE("sysex: the Roland handshake (D-50/D-05 bulk dump)") {
  // WSD: F0 41 dev 14 40 <address 3> <size 3> sum F7.
  Message wsd;
  const std::vector<std::uint8_t> body{0x02, 0x00, 0x00, 0x01, 0x60, 0x00};
  wsd.bytes = {0xF0, 0x41, 0x00, 0x14, 0x40};
  wsd.bytes.insert(wsd.bytes.end(), body.begin(), body.end());
  wsd.bytes.push_back(rolandChecksum(body));
  wsd.bytes.push_back(0xF7);
  auto h = parseHandshake(wsd);
  REQUIRE(h);
  CHECK(h->kind == Handshake::Kind::WantToSend);
  CHECK(h->model == std::vector<std::uint8_t>{0x14});
  CHECK(rolandAck(*h).bytes == std::vector<std::uint8_t>{0xF0, 0x41, 0x00, 0x14, 0x43, 0xF7});

  // DAT: answered, and kept as a DT1 with the same data and checksum.
  Message dat = wsd;
  dat.bytes[4] = 0x42;
  h = parseHandshake(dat);
  REQUIRE(h);
  CHECK(h->kind == Handshake::Kind::Data);
  const auto dt1 = dataAsDt1(dat);
  CHECK(dt1.bytes[4] == 0x12);
  CHECK(parseRoland(dt1));

  // EOD: F0 41 dev 14 45 F7.
  Message eod;
  eod.bytes = {0xF0, 0x41, 0x00, 0x14, 0x45, 0xF7};
  h = parseHandshake(eod);
  REQUIRE(h);
  CHECK(h->kind == Handshake::Kind::End);
  CHECK(describe(eod).what == "End of data (handshake)");

  // A plain data set isn't a handshake.
  Message dt = dat;
  dt.bytes[4] = 0x12;
  CHECK_FALSE(parseHandshake(dt));
}

namespace {
// A Boss GX-700 DT1 (model 79, 4-byte address).
Message gx700Message(std::uint32_t address, std::vector<std::uint8_t> data) {
  std::vector<std::uint8_t> body{static_cast<std::uint8_t>(address >> 24), static_cast<std::uint8_t>((address >> 16) & 0x7F),
                                 static_cast<std::uint8_t>((address >> 8) & 0x7F), static_cast<std::uint8_t>(address & 0x7F)};
  body.insert(body.end(), data.begin(), data.end());
  Message m;
  m.bytes = {0xF0, 0x41, 0x00, 0x79, 0x12};
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(rolandChecksum(body));
  m.bytes.push_back(0xF7);
  return m;
}
// Patch 1-200 as the GX-700 sends it: 14 messages, the name at offset 0E of the first.
void gx700Patch(std::vector<Message>& out, int patch, const std::string& name) {
  const auto area = static_cast<std::uint32_t>((patch - 1) / 100), pp = static_cast<std::uint32_t>((patch - 1) % 100);
  std::vector<std::uint8_t> first(0x50, 0);
  for (std::size_t i = 0; i < 12; ++i) first[0x0E + i] = static_cast<std::uint8_t>(i < name.size() ? name[i] : ' ');
  out.push_back(gx700Message(area << 24 | pp << 16, first));
  for (std::uint32_t ss = 1; ss < 14; ++ss) out.push_back(gx700Message(area << 24 | pp << 16 | ss << 8, {0, 1, 2, 3}));
}
// The system block: 02 00 00 00 and the program change map in two halves (02 00 01 00, 02 00 02 00).
void gx700System(std::vector<Message>& out, const std::vector<int>& map) {
  std::vector<std::uint8_t> sys(19, 0);
  sys[0x11] = 13;  // receive channel 14, omni off
  out.push_back(gx700Message(0x02000000, sys));
  std::vector<std::uint8_t> bytes;
  for (int patch : map) {
    bytes.push_back(static_cast<std::uint8_t>(patch >> 4));
    bytes.push_back(static_cast<std::uint8_t>(patch & 0x0F));
  }
  out.push_back(gx700Message(0x02000100, {bytes.begin(), bytes.begin() + 128}));
  out.push_back(gx700Message(0x02000200, {bytes.begin() + 128, bytes.end()}));
}
}  // namespace

TEST_CASE("sound import: a Boss GX-700 dump becomes its 128 programs, named after the mapped patches") {
  std::vector<Message> dump;
  for (int p = 1; p <= 100; ++p) gx700Patch(dump, p, p == 1 ? "VAI ECHO" : std::format("USER {}", p));
  std::vector<int> map(128);
  for (int n = 0; n < 128; ++n) map[static_cast<std::size_t>(n)] = n + 1;
  map[4] = 155;  // program 5 -> preset 155
  map[127] = 200;
  gx700System(dump, map);

  auto found = soundimport::recognise(dump);
  REQUIRE(found);
  CHECK(found->device == "Boss GX-700");
  CHECK(found->profileId == "gx-700");
  CHECK(found->what == "100 user and 0 preset patches, program change map; it receives on channel 14");

  auto prof = soundimport::read(dump);
  REQUIRE(prof);
  CHECK(prof->bank == InstrumentProfile::Bank::None);
  CHECK_FALSE(prof->volumeCc);
  CHECK(prof->channel == 14);  // its MIDI CHANNEL setting, from the system block
  REQUIRE(prof->patches.size() == 128);
  CHECK(prof->patches[0].name == "1 VAI ECHO");
  CHECK(prof->patches[0].category == "User patch 1");
  CHECK(prof->patches[4].program == 4);
  CHECK(prof->patches[4].name == "155 NO RING");  // a preset: built in, not in the dump
  CHECK(prof->patches[4].category == "Preset patch 155");
  CHECK(prof->patches[100].name == "101 STUDIO SPACE");
  CHECK(prof->patches[127].name == "200 EXP DlyTIME");

  // Names from the dump win over the built-in preset names.
  gx700Patch(dump, 101, "MY SPACE");
  CHECK(soundimport::read(dump)->patches[100].name == "101 MY SPACE");

  // No map: the factory one (program n = patch n).
  std::vector<Message> users;
  for (int p = 1; p <= 100; ++p) gx700Patch(users, p, "X");
  CHECK(soundimport::recognise(users)->what == "100 user and 0 preset patches, no program change map (the factory one is used)");
  CHECK(soundimport::read(users)->patches[4].name == "5 X");

  // User patches missing: said so.
  std::vector<Message> few;
  gx700Patch(few, 1, "ONE");
  auto partial = soundimport::read(few);
  REQUIRE_FALSE(partial);
  CHECK(partial.error() == "99 of the programs select user patches the dump doesn't have; get all user patches");
}

TEST_CASE("sound import: device types - asking a GX-700 (read-only requests on device id 00)") {
  const auto list = soundimport::deviceTypes();
  REQUIRE(list.size() == 5);
  CHECK(list[0].name == "Boss GX-700");
  REQUIRE(list[0].ask);
  REQUIRE(list[0].ask->requests.size() == 3);
  CHECK(list[0].ask->requests[0].bytes ==
        std::vector<std::uint8_t>{0xF0, 0x41, 0x00, 0x79, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x63, 0x0D, 0x7F, 0x11, 0xF7});
  CHECK(list[0].ask->requests[2].bytes[5] == 0x02);
  CHECK(list[1].name == "Roland GR-55");
  CHECK(list[2].name == "Alesis MidiVerb 4");
  CHECK_FALSE(list[2].ask);  // dumped from its panel
}

namespace {
// A GR-55 answer to a name request: DT1 at 20+k/128 k%128 00 01, 16 characters.
Message gr55Name(int k, const std::string& name) {
  std::vector<std::uint8_t> body{static_cast<std::uint8_t>(0x20 + k / 128), static_cast<std::uint8_t>(k % 128), 0x00, 0x01};
  for (std::size_t i = 0; i < 16; ++i) body.push_back(static_cast<std::uint8_t>(i < name.size() ? name[i] : ' '));
  Message m;
  m.bytes = {0xF0, 0x41, 0x10, 0x00, 0x00, 0x53, 0x12};
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(rolandChecksum(body));
  m.bytes.push_back(0xF7);
  return m;
}
}  // namespace

TEST_CASE("sound import: GR-55 user patch names rename USER in the built-in list") {
  const InstrumentProfile* builtin = nullptr;
  for (const auto& p : builtinProfiles())
    if (p.id == "gr-55") builtin = &p;
  REQUIRE(builtin);
  REQUIRE(builtin->patches.size() == 657);  // 3 x 120 presets + 297 user
  CHECK(builtin->patches.front().name == "01-1 Metal Synth Lead");
  CHECK(builtin->patches.front().bankMsb == 16);
  CHECK(builtin->patches.front().bankLsb == 0);
  // OTHER 40-3: MSB 18, PC 103, as the unit sends it.
  CHECK(builtin->patches[359].name == "40-3 BritishRaceTrack");
  CHECK(builtin->patches[359].bankMsb == 18);
  CHECK(builtin->patches[359].program == 103);

  // The exact request: F0 41 10 00 00 53 11 20 00 00 01 00 00 00 10 sum F7; the last one at 22 28.
  const auto ask = soundimport::deviceTypes()[1].ask;
  REQUIRE(ask);
  REQUIRE(ask->requests.size() == 297);
  CHECK(ask->requests[0].bytes == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x53, 0x11, 0x20, 0x00, 0x00,
                                                           0x01, 0x00, 0x00, 0x00, 0x10, 0x4F, 0xF7});
  CHECK(ask->requests[296].bytes[7] == 0x22);
  CHECK(ask->requests[296].bytes[8] == 0x28);
  CHECK(ask->skipUnanswered);

  std::vector<Message> dump{gr55Name(0, "Clean"), gr55Name(296, "Gladiator")};
  auto found = soundimport::recognise(dump);
  REQUIRE(found);
  CHECK(found->device == "Roland GR-55");
  CHECK(found->what == "2 of the 297 user patch names");
  auto prof = soundimport::read(dump, builtin);
  REQUIRE(prof);
  auto user = [&](int k) {
    for (const auto& p : prof->patches)
      if (p.bankMsb == k / 128 && p.program == k % 128) return p.name;
    return std::string{};
  };
  CHECK(user(0) == "01-1 Clean");
  CHECK(user(1) == "01-2");  // not in the dump: as it was
  CHECK(user(296) == "99-3 Gladiator");
  CHECK(prof->patches.front().name == "01-1 Metal Synth Lead");  // presets kept
  CHECK_FALSE(soundimport::read(dump, nullptr));
}

TEST_CASE("sound import: a MidiVerb 4 dump of all User programs renames the User bank") {
  // F0 00 00 0E 11 <channel-1> 03, then 128 x 42 bytes, the name at bytes 2-9, F7.
  Message all;
  all.bytes = {0xF0, 0x00, 0x00, 0x0E, 0x11, 0x0D, 0x03};
  for (int k = 0; k < 128; ++k) {
    std::vector<std::uint8_t> prog(42, 0);
    prog[0] = 0x0F;
    const std::string name = k == 0 ? "Defeat" : k == 17 ? "BigHall" : "BlankPrg";
    for (std::size_t i = 0; i < 8; ++i) prog[2 + i] = static_cast<std::uint8_t>(i < name.size() ? name[i] : ' ');
    all.bytes.insert(all.bytes.end(), prog.begin(), prog.end());
  }
  all.bytes.push_back(0xF7);
  Message buffer;  // the edit buffer (02) comes along; not a location, so not used
  buffer.bytes = {0xF0, 0x00, 0x00, 0x0E, 0x11, 0x0D, 0x02, 0x00, 0x03, 'C', 'l', 'a', 's', 's', 'i', 'c', 'l', 0xF7};
  const std::vector dump{buffer, all};

  auto found = soundimport::recognise(dump);
  REQUIRE(found);
  CHECK(found->device == "Alesis MidiVerb 4");
  CHECK(found->profileId == "midiverb-4");

  const InstrumentProfile* builtin = nullptr;
  for (const auto& p : builtinProfiles())
    if (p.id == "midiverb-4") builtin = &p;
  REQUIRE(builtin);
  auto prof = soundimport::read(dump, builtin);
  REQUIRE(prof);
  CHECK(prof->patches[128].name == "000 Defeat");  // User 000: bank select 1
  CHECK(prof->patches[128].bankMsb == 1);
  CHECK(prof->patches[145].name == "017 BigHall");
  CHECK(prof->patches[18].name == "018 Large Hl");  // presets kept
  CHECK(prof->channel == 14);                       // from the dump's header (0D = channel 14)
  CHECK_FALSE(soundimport::read(std::vector{buffer}, builtin));
}
