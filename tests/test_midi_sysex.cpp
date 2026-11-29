#include <doctest/doctest.h>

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

  // A data set with a one-byte model id (older Roland gear): found by its checksum.
  Message dt;
  dt.bytes = {0xF0, 0x41, 0x10, 0x16, 0x12, 0x00, 0x00, 0x01, 0x00, 0x05, 0x00, 0xF7};
  dt.bytes[dt.bytes.size() - 2] = rolandChecksum(std::vector<std::uint8_t>{0x00, 0x00, 0x01, 0x00, 0x05});
  auto d = parseRoland(dt);
  REQUIRE(d);
  CHECK(d->model == std::vector<std::uint8_t>{0x16});
  CHECK(d->data == std::vector<std::uint8_t>{0x05});
  CHECK(describe(dt).what == "Data set (DT1) at 00 00 01 00, 1 bytes");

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
