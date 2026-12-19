#include <doctest/doctest.h>

#include <bit>
#include <deque>

#include "tormix/mixer/bytes.hpp"
#include "tormix/quantum/usb.hpp"
#include "tormix/quantum/usb_protocol.hpp"

using namespace tormix::quantum::usb;

namespace {

std::vector<std::uint8_t> hex(std::string_view h) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; i + 1 < h.size(); i += 2)
    out.push_back(static_cast<std::uint8_t>(std::stoi(std::string(h.substr(i, 2)), nullptr, 16)));
  return out;
}

// Messages as Universal Control sent them to a Quantum HD 8 at connect (capture 10).
constexpr std::string_view kSetMuteButton = "2800010101000000507465536c707041000000006972615014000000000000000400000006000000";
constexpr std::string_view kSetMain = "2800010122000000507465536c707041000000006172615014000000000000000200000085ce86c1";
constexpr std::string_view kSetName =
    "4400010129000000507465536c7070410100000032337453300000000000000000000000496e202031000000000000000000000000000000000000000000"
    "000000000000";

}  // namespace

TEST_CASE("quantum usb: four-letter codes are the u32 whose bytes read backwards on the wire") {
  std::vector<std::uint8_t> b;
  tormix::bytes::appendLe32(b, kGet);
  CHECK(std::string(b.begin(), b.end()) == "PteG");
  CHECK(fourccText(kStatus) == "QUSt");
}

TEST_CASE("quantum usb: a captured SetP Pari decodes, and encodes back to the same bytes") {
  const auto bytes = hex(kSetMuteButton);
  auto m = decode(bytes);
  REQUIRE(m);
  CHECK_FALSE(m->fromDevice);
  CHECK(m->seq == 1);
  CHECK(m->op == kSet);
  CHECK(m->target == kAppl);
  CHECK(m->section == kSectionGlobal);
  CHECK(m->kind == kInt);
  auto s = parseSetting(*m);
  REQUIRE(s);
  CHECK(s->ch == 0);
  CHECK(s->id == 4);  // main encoder
  CHECK(s->i == 6);   // All + ADAT
  CHECK(encode(*m) == bytes);
  CHECK(encode(makeSetInt(1, kSectionGlobal, 0, 4, 6)) == bytes);
}

TEST_CASE("quantum usb: float and name settings") {
  auto m = decode(hex(kSetMain));
  REQUIRE(m);
  auto s = parseSetting(*m);
  REQUIRE(s);
  CHECK(s->kind == kFloat);
  CHECK(s->id == 2);
  CHECK(s->f == doctest::Approx(-16.8508));
  CHECK(encode(makeSetFloat(0x22, kSectionGlobal, 0, 2, s->f)) == hex(kSetMain));

  auto n = decode(hex(kSetName));
  REQUIRE(n);
  auto name = parseSetting(*n);
  REQUIRE(name);
  CHECK(name->section == kSectionInput);
  CHECK(name->id == 0);
  CHECK(name->name == "In  1");
  CHECK(encode(makeSetName(0x29, kSectionInput, 0, 0, "In  1")) == hex(kSetName));
}

TEST_CASE("quantum usb: the status request is the header and zeros for the device to fill") {
  const auto b = encode(makeStatusRequest(0x91, 724));
  CHECK(b.size() == 752);
  CHECK(std::vector(b.begin(), b.begin() + 28) == hex("f002010191000000507465476c7070410000000074535551dc020000"));
}

TEST_CASE("quantum usb: an ack is the header alone") {
  auto m = decode(hex("0800018102000000"));
  REQUIRE(m);
  CHECK(m->fromDevice);
  CHECK(m->seq == 2);
  CHECK(m->op == 0);
  CHECK_FALSE(decode(hex("0800")));
  CHECK_FALSE(decode(hex("1000018102000000")));  // says 16 bytes, has 8
}

TEST_CASE("quantum usb: gains go 60 to a message, each message the full size") {
  std::vector<Gain> gains;
  for (std::uint8_t mix = 0; mix < 15; ++mix)
    for (std::uint8_t side = 0; side < 2; ++side)
      for (std::uint8_t src = 0; src < 36; ++src) gains.push_back({src, mix, side, kGainOff});
  gains[3].db = -6.0f;
  auto msgs = makeSetGains(5, gains);
  REQUIRE(msgs.size() == 18);
  for (const auto& m : msgs) CHECK(encode(m).size() == 516);
  CHECK(msgs[1].seq == 6);
  auto back = parseGains(msgs[0]);
  REQUIRE(back);
  REQUIRE(back->size() == 60);
  CHECK((*back)[3] == Gain{3, 0, 0, -6.0f});
  CHECK((*back)[59] == Gain{23, 0, 1, kGainOff});

  auto last = makeSetGains(0, std::span(gains).first(61));
  REQUIRE(last.size() == 2);
  CHECK(encode(last[1]).size() == 516);
  CHECK(parseGains(last[1])->size() == 1);
}

TEST_CASE("quantum usb: the HD 8 status block") {
  const auto* l = findLayout(0x0210);
  REQUIRE(l != nullptr);
  CHECK(findLayout(0x0001) == nullptr);
  std::vector<std::uint8_t> body(l->size, 0);
  auto putF = [&](std::size_t at, float v) {
    const auto u = std::bit_cast<std::uint32_t>(v);
    for (int i = 0; i < 4; ++i) body[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(u >> (8 * i));
  };
  putF(0, 0.5f);       // In 1 meter
  putF(284, -18.5f);   // main
  body[280] = 2;       // muted
  body[308] = 26;      // speaker switching A - B
  body[336] = 13;      // phones 1 <- Loopback 1
  for (std::size_t i = 0; i < 9; ++i) body[320 + i] = static_cast<std::uint8_t>("3.03.1122"[i]);
  const std::size_t in2 = 348 + 19;
  putF(in2, 30.0f);
  putF(in2 + 4, -2.0f);
  body[in2 + 9] = 1;
  body[in2 + 13] = 1;
  body[in2 + 15] = 3;

  auto s = parseStatus(body, *l);
  REQUIRE(s);
  CHECK(s->inputMeters.size() == 36);
  CHECK(s->inputMeters[0] == 0.5f);
  CHECK(s->firmware == "3.03.1122");
  REQUIRE(s->inputs.size() == 8);
  CHECK(s->inputs[1].gain == 30.0f);
  CHECK(s->inputs[1].trim == -2.0f);
  CHECK(s->inputs[1].phantom);
  CHECK(s->inputs[1].link);
  CHECK_FALSE(s->inputs[1].pad);
  CHECK(s->inputs[1].autoGainState == 3);

  const std::vector<std::string> playback = {"Main Left", "Main Right", "Output 3", "Output 4", "Output 5", "Output 6",
                                             "Output 7", "Output 8", "Output 9", "Output 10", "Reamp 1", "Reamp 2",
                                             "SPDIF Out Left", "SPDIF Out Right", "ADAT Out 1", "ADAT Out 2", "ADAT Out 3",
                                             "ADAT Out 4", "ADAT Out 5", "ADAT Out 6", "ADAT Out 7", "ADAT Out 8",
                                             "ADAT Out 9", "ADAT Out 10", "ADAT Out 11", "ADAT Out 12", "ADAT Out 13",
                                             "ADAT Out 14", "ADAT Out 15", "ADAT Out 16"};
  std::vector<std::string> capture(30, "x");
  capture[8] = "Loopback 1 Left";
  capture[9] = "Loopback 1 Right";
  capture[10] = "Loopback 2 Left";
  capture[11] = "Loopback 2 Right";
  const auto mixes = mixNames(*l, capture, playback);
  REQUIRE(mixes.size() == 15);
  CHECK(mixes[0] == "Main");
  CHECK(mixes[1] == "Output 3/4");
  CHECK(mixes[4] == "Output 9/10");
  CHECK(mixes[5] == "ADAT Out 1/2");
  CHECK(mixes[12] == "ADAT Out 15/16");
  CHECK(mixes[13] == "Loopback 1");

  auto global = [&](std::uint32_t id) {
    for (const auto& g : s->globals)
      if (g.id == id) return g;
    FAIL("no global ", id);
    return GlobalValue{};
  };
  CHECK(global(2).f == -18.5f);
  CHECK(globalValueText(global(0), mixes) == "mute");
  CHECK(globalValueText(global(5), mixes) == "A - B");
  CHECK(globalValueText(global(8), mixes) == "Loopback 1");
  CHECK(globalValueText({11, false, 15}, mixes) == "S/PDIF Out");
  CHECK(globalValueText({14, false, 3}, mixes) == "Analog + ADAT");

  CHECK_FALSE(parseStatus(std::span(body).first(100), *l));
}

TEST_CASE("quantum usb: channel pair names") {
  CHECK(pairName("Main Left", "Main Right") == "Main");
  CHECK(pairName("Output 9", "Output 10") == "Output 9/10");
  CHECK(pairName("ADAT Out 15", "ADAT Out 16") == "ADAT Out 15/16");
  CHECK(pairName("Loopback 2 Left", "Loopback 2 Right") == "Loopback 2");
  CHECK(pairName("Reamp 1", "Main Left") == "Reamp 1 + Main Left");
}

TEST_CASE("quantum usb: string descriptors to UTF-8") {
  CHECK(stringDescriptorText(hex("10035100750061006e00740075006d00")) == "Quantum");
  CHECK(stringDescriptorText(hex("0603e9006b00")) == "\xc3\xa9k");
  CHECK(stringDescriptorText(hex("0a02")).empty());
}

TEST_CASE("quantum usb: the configuration names the control interface, the clocks and the channels") {
  // A configuration cut down to what is read: audio control with two clock sources, a
  // selector, the jacks' input terminal and the USB stream's; the vendor interface with a bulk
  // pair in altsetting 1; an audio streaming interface's class descriptor that must not count.
  // wTotalLength is set after.
  std::vector<std::uint8_t> c;
  auto add = [&](std::string_view h) {
    auto b = hex(h);
    c.insert(c.end(), b.begin(), b.end());
  };
  add("09020000070100" "80fa");
  add("090400000001010020");
  add("08240a0703070019");
  add("08240a080007001a");
  add("09240b0b020708" "0000");
  add("1124020101020007080000000031000000");
  add("112402020101000702000000004f000000");
  add("0c2403030301000100000000");
  add("0904050000ff000000");
  add("0904050102ff000006");
  add("07050102000200");
  add("07058102000200");
  add("090401000001020000");
  add("0824020000000000");
  c[2] = static_cast<std::uint8_t>(c.size());
  c[3] = static_cast<std::uint8_t>(c.size() >> 8);

  auto parsed = parseConfiguration(c);
  REQUIRE(parsed);
  auto ctl = findControlInterface(*parsed);
  REQUIRE(ctl);
  CHECK(ctl->number == 5);
  CHECK(ctl->altSetting == 1);
  CHECK(ctl->bulkOut == 0x01);
  CHECK(ctl->bulkIn == 0x81);
  CHECK(ctl->bulkMaxPacket == 512);
  const auto& a = parsed->audio;
  CHECK(a.interfaceNumber == 0);
  REQUIRE(a.clocks.size() == 2);
  CHECK(a.clocks[0].id == 7);
  CHECK(a.clocks[0].internal);
  CHECK(a.clocks[0].nameIndex == 25);
  CHECK_FALSE(a.clocks[1].internal);
  CHECK(a.clockSelector == 11);
  CHECK(a.clockSelectorInputs == std::vector<std::uint8_t>{7, 8});
  auto cap = captureTerminal(a);
  REQUIRE(cap);
  CHECK(cap->channels == 8);
  CHECK(cap->firstChannelName == 49);
  auto play = playbackTerminal(a);
  REQUIRE(play);
  CHECK(play->channels == 2);
  CHECK(play->firstChannelName == 79);
  CHECK(a.terminals.size() == 3);

  c[9] = 3;  // a broken length
  CHECK_FALSE(parseConfiguration(c));
}

namespace {

// Answers like the device: the opening requests, then one queued answer per message sent.
struct FakeLink final : Link {
  std::vector<std::vector<std::uint8_t>> sent;
  std::deque<std::vector<std::uint8_t>> answers;
  bool echoSeq = true;  // give each answer the seq of the message it answers

  std::expected<std::vector<std::uint8_t>, std::string> vendorIn(std::uint8_t request, std::uint16_t,
                                                                std::uint16_t) override {
    if (request == 0) return hex("0100");
    if (request == 1) return hex("00080000");
    return std::unexpected("stall");
  }
  std::expected<void, std::string> send(std::span<const std::uint8_t> data) override {
    sent.emplace_back(data.begin(), data.end());
    return {};
  }
  std::expected<std::vector<std::uint8_t>, std::string> receive(std::size_t, std::chrono::milliseconds) override {
    if (answers.empty()) return std::unexpected("the device didn't answer");
    auto a = std::move(answers.front());
    answers.pop_front();
    if (echoSeq && a.size() >= 8)
      for (int i = 0; i < 4; ++i) a[4 + static_cast<std::size_t>(i)] = sent.back()[4 + static_cast<std::size_t>(i)];
    return a;
  }
};

}  // namespace

TEST_CASE("quantum usb client: opens, reads the status, and refuses writes unless allowed") {
  FakeLink link;
  Client client(link);
  REQUIRE(client.open());
  CHECK(client.version() == 1);
  CHECK(client.maxMessage() == 2048);

  const auto* l = findLayout(0x0210);
  REQUIRE(l != nullptr);
  Message reply = makeStatusRequest(0, l->size);
  reply.op = kReply;
  reply.fromDevice = true;
  link.answers.push_back(encode(reply));
  auto s = client.readStatus(*l);
  REQUIRE(s);
  CHECK(s->inputs.size() == 8);
  REQUIRE(link.sent.size() == 1);
  CHECK(decode(link.sent[0])->kind == kStatus);

  // A SetP never leaves while writes are off.
  auto refused = client.exchange(makeSetInt(0, kSectionGlobal, 0, 15, 60));
  CHECK_FALSE(refused);
  CHECK(link.sent.size() == 1);
  for (const auto& m : makeSetGains(0, std::vector<Gain>{{0, 0, 0, 0.0f}})) CHECK_FALSE(client.exchange(m));
  CHECK(link.sent.size() == 1);

  client.allowWrites(true);
  link.answers.push_back(hex("0800018100000000"));
  CHECK(client.exchange(makeSetInt(0, kSectionGlobal, 0, 15, 60)));
  CHECK(link.sent.size() == 2);
}

TEST_CASE("quantum usb client: an answer to an earlier message is skipped") {
  FakeLink link;
  link.echoSeq = false;
  Client client(link);
  REQUIRE(client.open());
  const auto* l = findLayout(0x0210);
  Message late = makeStatusRequest(0, l->size);
  late.op = kReply;
  late.fromDevice = true;
  late.seq = 0;  // nothing was sent with seq 0
  Message right = late;
  right.seq = 1;
  link.answers.push_back(encode(late));
  link.answers.push_back(encode(right));
  CHECK(client.readStatus(*l));
  CHECK(link.answers.empty());
}
