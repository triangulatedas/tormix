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
