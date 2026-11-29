#include <doctest/doctest.h>

#include <cmath>
#include <deque>

#include "tormix/scarlett2/client.hpp"
#include "tormix/scarlett2/protocol.hpp"

using namespace tormix::scarlett2;

namespace {

const Model& m18i20() {
  const Model* m = findModel(0x8201);
  REQUIRE(m != nullptr);
  return *m;
}

// Answers like the device: ACK after each command, then the queued response packet.
struct FakeTransport final : Transport {
  std::vector<std::vector<std::uint8_t>> sent;
  std::deque<std::vector<std::uint8_t>> responsePayloads;
  std::deque<std::uint32_t> notes;
  std::uint16_t lastSeq = 0;
  std::uint32_t lastCmd = 0;
  bool answerInitWithSeqZero = true;

  std::expected<void, std::string> controlOut(std::uint8_t request, std::span<const std::uint8_t> data) override {
    REQUIRE(request == kRequestCommand);
    sent.emplace_back(data.begin(), data.end());
    lastCmd = readLe32(data, 0);
    lastSeq = readLe16(data, 6);
    notes.push_back(kNotifyAck);
    return {};
  }
  std::expected<std::vector<std::uint8_t>, std::string> controlIn(std::uint8_t request, std::uint16_t length) override {
    if (request == kRequestInit) return std::vector<std::uint8_t>(length, 0);
    REQUIRE(request == kRequestResponse);
    std::vector<std::uint8_t> payload;
    if (!responsePayloads.empty()) {
      payload = std::move(responsePayloads.front());
      responsePayloads.pop_front();
    }
    const bool init = lastCmd == cmd::Init1 || lastCmd == cmd::Init2;
    auto p = encodeRequest(lastCmd, init && answerInitWithSeqZero ? std::uint16_t{0} : lastSeq, payload);
    p.resize(length, 0);
    return p;
  }
  std::optional<std::uint32_t> waitNotification(std::chrono::milliseconds) override {
    if (notes.empty()) return std::nullopt;
    auto n = notes.front();
    notes.pop_front();
    return n;
  }
};

}  // namespace

TEST_CASE("scarlett2: request packets have the documented header") {
  const std::vector<std::uint8_t> payload{0xAA, 0xBB};
  const auto p = encodeRequest(cmd::GetData, 0x1234, payload);
  REQUIRE(p.size() == 18);
  CHECK(readLe32(p, 0) == 0x00800000);
  CHECK(readLe16(p, 4) == 2);
  CHECK(readLe16(p, 6) == 0x1234);
  CHECK(readLe32(p, 8) == 0);
  CHECK(readLe32(p, 12) == 0);
  CHECK(p[16] == 0xAA);

  auto back = decodePacket(p);
  REQUIRE(back);
  CHECK(back->cmd == cmd::GetData);
  CHECK(back->data.size() == 2);
}

TEST_CASE("scarlett2: only reading commands count as read-only") {
  CHECK(isReadOnly(cmd::GetData));
  CHECK(isReadOnly(cmd::GetMeter));
  CHECK(isReadOnly(cmd::Init2));
  CHECK_FALSE(isReadOnly(cmd::SetData));
  CHECK_FALSE(isReadOnly(cmd::SetMix));
  CHECK_FALSE(isReadOnly(cmd::SetMux));
  CHECK_FALSE(isReadOnly(cmd::DataCmd));
  CHECK_FALSE(isReadOnly(0x00000003));  // reboot
}

TEST_CASE("scarlett2: 18i20 2nd gen port counts") {
  const auto& m = m18i20();
  CHECK(sourceCount(m) == 49);
  CHECK(destinationCount(m) == 56);
  CHECK(lineOutCount(m) == 10);
  CHECK(mixCount(m) == 10);
  CHECK(mixInputCount(m) == 18);
}

TEST_CASE("scarlett2: flat indexes and port ids round-trip") {
  const auto& m = m18i20();
  for (int i = 0; i < sourceCount(m); ++i) {
    auto p = sourceAt(m, i);
    REQUIRE(p);
    CHECK(sourceIndex(m, *p) == i);
    auto q = portFromId(m, portId(*p), false);
    REQUIRE(q);
    CHECK(*q == *p);
  }
  for (int i = 0; i < destinationCount(m); ++i) {
    auto p = destinationAt(m, i);
    REQUIRE(p);
    CHECK(destinationIndex(m, *p) == i);
  }
  CHECK(portId({PortType::Analogue, 2}) == 0x082);
  CHECK(portId({PortType::Mix, 1}) == 0x301);
  CHECK(portId({PortType::Pcm, 0}) == 0x600);
  CHECK_FALSE(portFromId(m, 0x080 + 10, true));  // only 10 line outs: 0x080..0x089
  CHECK_FALSE(sourceAt(m, 49));
}

TEST_CASE("scarlett2: routing entries decode to source per destination") {
  const auto& m = m18i20();
  std::vector<std::uint8_t> data;
  // Monitor L (Analogue out 1) <- Mix A ; To computer 1 <- Analogue in 1 ; Mixer in 3 <- Playback 2
  appendLe32(data, (0x300u << 12) | 0x080u);
  appendLe32(data, (0x080u << 12) | 0x600u);
  appendLe32(data, (0x601u << 12) | 0x302u);
  appendLe32(data, (0x000u << 12) | 0x081u);  // Line out 2 <- Off
  const auto r = decodeRouting(m, data);
  REQUIRE(r.size() == 56);
  CHECK(sourceName(m, *sourceAt(m, r[0])) == "Mix A");
  CHECK(sourceName(m, *sourceAt(m, r[destinationIndex(m, {PortType::Pcm, 0})])) == "Analogue in 1");
  CHECK(sourceName(m, *sourceAt(m, r[destinationIndex(m, {PortType::Mix, 2})])) == "Playback 2");
  CHECK(sourceName(m, *sourceAt(m, r[1])) == "Off");
  CHECK(r[2] == -1);  // not reported
  CHECK(destinationName(m, {PortType::Analogue, 0}) == "Line out 1 (Monitor L)");
}

TEST_CASE("scarlett2: levels") {
  CHECK(mixValueToDb(8192) == doctest::Approx(0.0));
  CHECK(mixValueToDb(4105) == doctest::Approx(-6.0).epsilon(0.01));
  CHECK(std::isinf(mixValueToDb(0)));
  CHECK(meterToDbfs(4095) == doctest::Approx(0.0));
  CHECK(std::isinf(meterToDbfs(0)));
  const auto& m = m18i20();
  CHECK(meterDestination(m, 0) == 38);   // first meter: To computer 1
  CHECK(meterDestination(m, 17) == 55);
  CHECK(meterDestination(m, 18) == 0);   // then Line out 1 ...
  CHECK(meterDestination(m, 55) == 37);
  CHECK(meterDestination(m, 56) == -1);
}

TEST_CASE("scarlett2: client init reads the firmware and resets the sequence") {
  FakeTransport t;
  std::vector<std::uint8_t> init2(84, 0);
  init2[8] = 0x75;  // 1653 = 0x675
  init2[9] = 0x06;
  t.responsePayloads.push_back({});      // INIT_1
  t.responsePayloads.push_back(init2);   // INIT_2
  Client c(t, m18i20());
  auto r = c.init();
  REQUIRE_MESSAGE(r, (r ? "" : r.error()));
  CHECK(c.firmware() == 1653);
  REQUIRE(t.sent.size() == 2);
  CHECK(readLe16(t.sent[0], 6) == 1);
  CHECK(readLe16(t.sent[1], 6) == 1);

  // Next request continues at 2 and must match exactly.
  t.answerInitWithSeqZero = false;
  t.responsePayloads.push_back({1, 0, 0, 0});
  auto sync = c.getSync();
  REQUIRE(sync);
  CHECK(*sync);
  CHECK(readLe16(t.sent[2], 6) == 2);
}

TEST_CASE("scarlett2: client refuses commands that change the device") {
  FakeTransport t;
  Client c(t, m18i20());
  auto r = c.request(cmd::SetData, std::vector<std::uint8_t>{0, 0, 0, 0}, 0);
  CHECK_FALSE(r);
  CHECK(t.sent.empty());  // nothing went out
}

TEST_CASE("scarlett2: client getData and getMix decode payloads") {
  FakeTransport t;
  t.answerInitWithSeqZero = false;
  Client c(t, m18i20());
  t.responsePayloads.push_back({0xF6, 0xFF});  // -10 dB as s16
  auto d = c.getData(0x76, 2);
  REQUIRE(d);
  CHECK(static_cast<std::int16_t>(readLe16(*d, 0)) == -10);
  CHECK(readLe32(t.sent[0], 16) == 0x76);  // offset
  CHECK(readLe32(t.sent[0], 20) == 2);     // size

  std::vector<std::uint8_t> gains;
  for (int i = 0; i < 18; ++i) appendLe16(gains, i == 0 ? 8192 : 0);
  t.responsePayloads.push_back(gains);
  auto mix = c.getMix(3);
  REQUIRE(mix);
  CHECK(mix->size() == 18);
  CHECK((*mix)[0] == 8192);
  CHECK(readLe16(t.sent[1], 16) == 3);   // mix number
  CHECK(readLe16(t.sent[1], 18) == 18);  // inputs
}

TEST_CASE("scarlett2: a wrong answer is reported, not used") {
  FakeTransport t;
  t.answerInitWithSeqZero = false;
  Client c(t, m18i20());
  t.responsePayloads.push_back({1, 2});  // 2 bytes, but 4 expected
  auto sync = c.getSync();
  CHECK_FALSE(sync);
}

TEST_CASE("scarlett2: each source is metered at the first destination it feeds") {
  const auto& m = m18i20();
  std::vector<int> routing(56, 0);  // everything Off
  const int in1 = sourceIndex(m, {PortType::Analogue, 0});
  const int in3 = sourceIndex(m, {PortType::Analogue, 2});
  routing[destinationIndex(m, {PortType::Pcm, 0})] = in1;        // To computer 1 <- In 1 (meter 0)
  routing[destinationIndex(m, {PortType::Adat, 0})] = in1;       // ADAT out 1 <- In 1 (later: reads 0)
  routing[destinationIndex(m, {PortType::Adat, 2})] = in3;       // ADAT out 3 <- In 3 (first use)
  std::vector<std::uint32_t> meters(56, 0);
  meters[0] = 1000;
  meters[18 + destinationIndex(m, {PortType::Adat, 0})] = 0;
  meters[18 + destinationIndex(m, {PortType::Adat, 2})] = 500;
  const auto by = levelsBySource(m, routing, meters);
  CHECK(by[static_cast<std::size_t>(in1)] == 1000);
  CHECK(by[static_cast<std::size_t>(in3)] == 500);
  CHECK(by[0] == 0);  // Off
}

TEST_CASE("scarlett2: routing tables for all three sample-rate ranges") {
  const auto& m = m18i20();
  std::vector<int> routing(56, 0);
  const int in3 = sourceIndex(m, {PortType::Analogue, 2});
  const int adat3 = destinationIndex(m, {PortType::Adat, 2});
  const int adat6 = destinationIndex(m, {PortType::Adat, 5});
  routing[static_cast<std::size_t>(adat3)] = in3;
  routing[static_cast<std::size_t>(adat6)] = sourceIndex(m, {PortType::Pcm, 1});

  auto t0 = encodeSetMux(m, routing, 0);
  REQUIRE(t0);
  CHECK(t0->size() == 4 + 64 * 4);  // 18 + 10 + 2 + 8 + 18 + 8 empty slots
  CHECK(readLe16(*t0, 0) == 0);
  CHECK(readLe16(*t0, 2) == 0);
  // Slot order: PCM 18, Analogue 10, S/PDIF 2, then ADAT: ADAT out 3 is slot 32.
  CHECK(readLe32(*t0, 4 + 32 * 4) == ((0x082u << 12) | 0x202u));
  CHECK(readLe32(*t0, 4 + 35 * 4) == ((0x601u << 12) | 0x205u));
  CHECK(readLe32(*t0, 4 + 0 * 4) == 0x600u);  // To computer 1 <- Off
  CHECK(readLe32(*t0, 4 + 63 * 4) == 0u);     // empty slot
  // What GET_MUX reports in this layout decodes back to the same routing.
  std::vector<std::uint8_t> entries(t0->begin() + 4, t0->end());
  CHECK(decodeRouting(m, entries) == routing);

  auto t1 = encodeSetMux(m, routing, 1);
  REQUIRE(t1);
  CHECK(t1->size() == 4 + 56 * 4);  // 14 PCM, 4 ADAT at 88.2/96 kHz
  CHECK(readLe16(*t1, 2) == 1);
  CHECK(readLe32(*t1, 4 + (14 + 10 + 2 + 2) * 4) == ((0x082u << 12) | 0x202u));
  auto t2 = encodeSetMux(m, routing, 2);
  REQUIRE(t2);
  CHECK(t2->size() == 4 + 46 * 4);  // no ADAT at 176.4/192 kHz
  CHECK_FALSE(encodeSetMux(m, routing, 3));
}

TEST_CASE("scarlett2: an incomplete routing is never sent") {
  const auto& m = m18i20();
  std::vector<int> routing(56, 0);
  routing[10] = -1;  // unknown
  CHECK_FALSE(encodeSetMux(m, routing, 0));
  CHECK_FALSE(encodeSetMux(m, std::vector<int>(55, 0), 0));

  FakeTransport t;
  t.answerInitWithSeqZero = false;
  Client c(t, m);
  c.allowWrites(true);
  CHECK_FALSE(c.setRouting(routing));
  CHECK(t.sent.empty());
}

TEST_CASE("scarlett2: client writes routing and standalone only when allowed") {
  const auto& m = m18i20();
  FakeTransport t;
  t.answerInitWithSeqZero = false;
  Client c(t, m);
  std::vector<int> routing(56, 0);
  CHECK_FALSE(c.setRouting(routing));
  CHECK_FALSE(c.setStandalone(true));
  CHECK(t.sent.empty());

  c.allowWrites(true);
  REQUIRE(c.setRouting(routing));
  REQUIRE(t.sent.size() == 3);
  for (int i = 0; i < 3; ++i) {
    CHECK(readLe32(t.sent[static_cast<std::size_t>(i)], 0) == cmd::SetMux);
    CHECK(readLe16(t.sent[static_cast<std::size_t>(i)], 16 + 2) == i);  // table
  }

  REQUIRE(c.setStandalone(true));
  REQUIRE(t.sent.size() == 5);
  const auto& set = t.sent[3];
  CHECK(readLe32(set, 0) == cmd::SetData);
  CHECK(readLe16(set, 4) == 9);       // offset, size, 1 byte
  CHECK(readLe32(set, 16) == 0x8d);   // standalone
  CHECK(readLe32(set, 20) == 1);
  CHECK(set[24] == 1);
  CHECK(readLe32(t.sent[4], 0) == cmd::DataCmd);
  CHECK(readLe32(t.sent[4], 16) == activate::Save);
}
