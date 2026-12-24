#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <vector>

#include <zlib.h>

#include "tormix/quantum/ucnet.hpp"

using namespace tormix::ucnet;

namespace {

std::vector<std::byte> bytesFromHex(std::string_view hex) {
  std::vector<std::byte> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
    out.push_back(std::byte(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  return out;
}

}  // namespace

TEST_CASE("encode/decode round trip") {
  auto pv = makeParamValue(0x6a, kEndpointMixer, "line/ch5/48v", 1.0f);
  auto wire = encode(pv);
  CHECK(wire.size() == 6 + 6 + pv.payload.size());
  CHECK(std::memcmp(wire.data(), "UC\x00\x01", 4) == 0);

  StreamDecoder dec;
  dec.feed(wire);
  auto p = dec.next();
  REQUIRE(p);
  CHECK(p->type == "PV");
  CHECK(p->src == 0x6a);
  CHECK(p->dst == kEndpointMixer);
  auto msg = parseParamValue(*p);
  REQUIRE(msg);
  CHECK(msg->path == "line/ch5/48v");
  CHECK(msg->value == 1.0f);
  CHECK_FALSE(dec.next());
}

TEST_CASE("PC color payload as observed on the wire") {
  // "line/ch23/color" \0 00 00 + bytes 38 fc 2a ff: green #38FC2A set in Universal Control
  Packet p{.type = "PC", .src = 0x66, .dst = 0x6a,
           .payload = bytesFromHex("6c696e652f636832332f636f6c6f7200000038fc2aff")};
  auto msg = parseColorValue(p);
  REQUIRE(msg);
  CHECK(msg->path == "line/ch23/color");
  CHECK(msg->value == 0xFF2AFC38u);
  CHECK_FALSE(parseParamValue(p));  // wrong type
}

TEST_CASE("MS meter datagram as observed on the wire") {
  // Header + 66 levels; In 9/10 (slots 8, 9) and main L/R (36, 37) carry the Integra7 demo.
  std::string hex = "5543000102c04d5366006a006c65766c00004200";
  for (int i = 0; i < 66; ++i) {
    const unsigned v = i == 8 ? 3608 : i == 9 ? 5900 : i == 36 ? 616 : i == 37 ? 1007 : 0;
    hex += std::format("{:02x}{:02x}", v & 0xFF, v >> 8);
  }
  hex += "03000000002400040024001c00070040000200";  // trailer, meaning unknown
  const auto bytes = bytesFromHex(hex);
  REQUIRE(bytes.size() == 171);
  auto msg = parseMeters(bytes);
  REQUIRE(msg);
  CHECK(msg->offset == 0);
  REQUIRE(msg->levels.size() == 66);
  CHECK(msg->levels[8] == 3608);
  CHECK(msg->levels[37] == 1007);
  CHECK_FALSE(parseMeters(std::span(bytes).first(30)));  // truncated
}

TEST_CASE("scene list request and reply as observed on the wire") {
  const auto fr = makeFileRequest(0x6a, 0x66, 1, "Listscene");
  CHECK(fr.type == "FR");
  CHECK(fr.payload == bytesFromHex("01004c6973747363656e650000"));
  const std::string json = R"({"files": [{"name": "No sound.scene","title": "No sound.scene"}]})";
  std::string hex = "010000000000";
  hex += std::format("{:02x}00", json.size());
  hex += "00000000";
  hex += std::format("{:02x}00", json.size());
  for (unsigned char c : json) hex += std::format("{:02x}", c);
  auto fd = parseFileData(Packet{.type = "FD", .src = 0x66, .dst = 0x6a, .payload = bytesFromHex(hex)});
  REQUIRE(fd);
  CHECK(fd->requestId == 1);
  CHECK(fd->content == json);
}

TEST_CASE("PS and PC writes as Universal Control sends them") {
  // Renaming ADAT 13 to "Test13"
  const auto ps = makeStringValue(0x6a, 0x66, "line/ch23/username", "Test13");
  CHECK(ps.type == "PS");
  CHECK(ps.payload == bytesFromHex("6c696e652f636832332f757365726e616d6500000054657374313300"));
  auto back = parseStringValue(Packet{.type = "PS", .src = 0x66, .dst = 0x6a, .payload = ps.payload});
  REQUIRE(back);
  CHECK(back->path == "line/ch23/username");
  CHECK(back->text == "Test13");
  // Setting ADAT 13 to purple #D21CF0
  const auto pc = makeColorValue(0x6a, 0x66, "line/ch23/color", 0xFFF01CD2u);
  CHECK(pc.payload == bytesFromHex("6c696e652f636832332f636f6c6f72000000d21cf0ff"));
}

TEST_CASE("PV payload as observed on the wire") {
  // "line/ch8/volume" \0 00 00 + f32 LE 0.852941
  Packet p{.type = "PV", .src = 0x66, .dst = 0x6a,
           .payload = bytesFromHex("6c696e652f6368382f766f6c756d65000000585a5a3f")};
  auto msg = parseParamValue(p);
  REQUIRE(msg);
  CHECK(msg->path == "line/ch8/volume");
  CHECK(msg->value == doctest::Approx(0.852941f).epsilon(1e-5));
  // and we encode it byte-identically
  CHECK(makeParamValue(0x66, 0x6a, msg->path, msg->value).payload == p.payload);
}

TEST_CASE("decoder handles split, concatenated and garbage input") {
  auto a = encode(makeKeepAlive(0x6a, kEndpointMixer));
  auto b = encode(makeJson(0x6a, kEndpointMixer, R"({"id":"Subscribe"})"));
  std::vector<std::byte> stream = {std::byte{0xde}, std::byte{0xad}};
  stream.insert(stream.end(), a.begin(), a.end());
  stream.insert(stream.end(), b.begin(), b.end());

  StreamDecoder dec;
  std::vector<Packet> got;
  for (auto byte : stream) {  // worst case: one byte at a time
    dec.feed(std::span(&byte, 1));
    while (auto p = dec.next()) got.push_back(std::move(*p));
  }
  REQUIRE(got.size() == 2);
  CHECK(got[0].type == "KA");
  CHECK(got[1].type == "JM");
  CHECK(jsonText(got[1]).value() == R"({"id":"Subscribe"})");
  CHECK(dec.skippedBytes() == 2);
}

TEST_CASE("UM announces the UDP port little-endian with src 0") {
  auto p = makeUdpAnnounce(kEndpointMixer, 0xc0c7);
  CHECK(p.src == 0);
  CHECK(p.dst == kEndpointMixer);
  CHECK(p.payload == bytesFromHex("c7c0"));
}

TEST_CASE("ZM payload is u32 compressed size + zlib JSON") {
  // Large and repetitive, so it inflates to far more than the compressed size.
  std::string json = R"({"id": "Synchronize","pad": ")" + std::string(100000, 'x') + R"("})";
  uLongf compLen = compressBound(static_cast<uLong>(json.size()));
  std::vector<Bytef> comp(compLen);
  REQUIRE(compress(comp.data(), &compLen, reinterpret_cast<const Bytef*>(json.data()), static_cast<uLong>(json.size())) == Z_OK);
  Packet p{.type = "ZM", .src = 0x65, .dst = 0x6a, .payload = {}};
  const auto n = static_cast<std::uint32_t>(compLen);
  for (int i = 0; i < 4; ++i) p.payload.push_back(std::byte((n >> (8 * i)) & 0xFF));
  for (uLongf i = 0; i < compLen; ++i) p.payload.push_back(std::byte(comp[i]));
  auto text = jsonText(p);
  REQUIRE(text);
  CHECK(*text == json);
}

TEST_CASE("announcement: ucdaemon's TCP port and the mixer endpoint, as captured after it started again on 62804") {
  const unsigned char da[] = {0x55, 0x43, 0x00, 0x01, 0x54, 0xf5, 0x44, 0x41, 0x66, 0x00, 0x00, 0x00, 0x02, 0x00,
                              0x00, 0x80, 'Q', 'u', 'a', 'n', 't', 'u', 'm', 0x00};
  const auto a = tormix::ucnet::parseAnnouncement(std::as_bytes(std::span(da)));
  REQUIRE(a);
  CHECK(a->port == 62804);
  CHECK(a->mixer == 0x66);
  const unsigned char other[] = {0x55, 0x43, 0x00, 0x01, 0x54, 0xf5, 0x4b, 0x41};  // "KA": not an announcement
  CHECK_FALSE(tormix::ucnet::parseAnnouncement(std::as_bytes(std::span(other))));
  CHECK_FALSE(tormix::ucnet::parseAnnouncement(std::as_bytes(std::span(da).first(5))));
}

TEST_CASE("announcement on Windows: the Quantum, not the other endpoints the service announces") {
  // PreSonus Hardware Access Service (Universal Control for Windows) on port 49670, as captured.
  const auto quantum = bytesFromHex(
      "5543000106c244416700000002000080dfe4d39cd59bb54fb92a80cda39909b3"
      "5175616e74756d20484420382f37373100415544005154394532343231303038300000");
  const auto obs = bytesFromHex(
      "5543000106c244419300000000000080aa46c054d447874a86efd8225458ea73"
      "4f425352656d6f74654164617074657200444157000000");
  const auto a = tormix::ucnet::parseAnnouncement(quantum);
  REQUIRE(a);
  CHECK(a->port == 49670);
  CHECK(a->mixer == 0x67);
  CHECK_FALSE(tormix::ucnet::parseAnnouncement(obs));
}
