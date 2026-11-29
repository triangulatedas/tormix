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
