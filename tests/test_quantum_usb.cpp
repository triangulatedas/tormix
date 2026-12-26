#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <mutex>

#include "tormix/platform/bytes.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/quantum/pipewire_pairs.hpp"
#include "tormix/quantum/usb_backend.hpp"
#include "tormix/quantum/usb.hpp"
#include "tormix/quantum/usb_protocol.hpp"
#include "temp_dir.hpp"
#include "wait_event.hpp"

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
  CHECK(globalValueText(global(0), mixes, *l) == "mute");
  CHECK(globalValueText(global(5), mixes, *l) == "A - B");
  CHECK(globalValueText(global(8), mixes, *l) == "Loopback 1");
  CHECK(globalValueText({11, false, 15}, mixes, *l) == "S/PDIF Out");
  CHECK(globalValueText({14, false, 3}, mixes, *l) == "Analog + ADAT");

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
  add("090403000001010000");  // interface 3: MIDI's own audio control, after the real one
  add("092401000109000104");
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

TEST_CASE("quantum usb client: the sequence goes from 255 back to 1, as Universal Control's") {
  FakeLink link;
  Client client(link);
  REQUIRE(client.open());
  const auto* l = findLayout(0x0210);
  REQUIRE(l != nullptr);
  Message reply = makeStatusRequest(0, l->size);
  reply.op = kReply;
  reply.fromDevice = true;
  for (int i = 0; i < 300; ++i) {
    link.answers.push_back(encode(reply));
    REQUIRE(client.readStatus(*l));
  }
  REQUIRE(link.sent.size() == 300);
  CHECK(decode(link.sent[0])->seq == 1);
  CHECK(decode(link.sent[254])->seq == 255);
  CHECK(decode(link.sent[255])->seq == 1);
  CHECK(decode(link.sent[299])->seq == 45);
}

// ---- the backend ----

namespace {

// The HD 8's channel names, as its descriptors give them.
std::vector<std::string> hd8Capture() {
  std::vector<std::string> v = {"Instrument / Mic / Line 1", "Instrument / Mic / Line 2"};
  for (int i = 3; i <= 8; ++i) v.push_back(std::format("Mic / Line {}", i));
  for (const char* s : {"Loopback 1 Left", "Loopback 1 Right", "Loopback 2 Left", "Loopback 2 Right", "SPDIF In Left",
                        "SPDIF In Right"})
    v.emplace_back(s);
  for (int i = 1; i <= 16; ++i) v.push_back(std::format("ADAT In {}", i));
  return v;
}
std::vector<std::string> hd8Playback() {
  std::vector<std::string> v = {"Main Left", "Main Right"};
  for (int i = 3; i <= 10; ++i) v.push_back(std::format("Output {}", i));
  for (const char* s : {"Reamp 1", "Reamp 2", "SPDIF Out Left", "SPDIF Out Right"}) v.emplace_back(s);
  for (int i = 1; i <= 16; ++i) v.push_back(std::format("ADAT Out {}", i));
  return v;
}

void putFloat(std::vector<std::uint8_t>& b, std::size_t at, float v) {
  const auto u = std::bit_cast<std::uint32_t>(v);
  for (int i = 0; i < 4; ++i) b[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(u >> (8 * i));
}

// Where the HD 8's status (firmware 3.03, as captured) holds what the tests set: written out
// here, not taken from the backend's layout, so a wrong offset there shows.
namespace at {
constexpr std::size_t kOutputMeters = 144;  // a float per output channel
constexpr std::size_t kMute = 280;          // 0 off, 2 on
constexpr std::size_t kMain = 284;
constexpr std::size_t kDim = 288;
constexpr std::size_t kMuteButton = 292;
constexpr std::size_t kPhones1 = 296;
constexpr std::size_t kPhones2 = 300;
constexpr std::size_t kMainEncoder = 304;
constexpr std::size_t kSpeakerSwitching = 308;
constexpr std::size_t kSpeaker = 312;
constexpr std::size_t kLed = 316;
constexpr std::size_t kFirmware = 320;
constexpr std::size_t kSpdifSource = 344;
// Input `ch` (0 = In 1): its gain, trim, whether it has trim instead of gain, and its link.
constexpr std::size_t input(std::size_t ch) { return 348 + 19 * ch; }
constexpr std::size_t kGain = 0, kTrim = 4, kTrimInput = 8, kLinked = 13;
}  // namespace at

// The device's side: its status, which a test changes, and whether it is plugged in.
struct FakeQuantum {
  std::mutex m;
  std::vector<std::uint8_t> status = std::vector<std::uint8_t>(724, 0);
  bool plugged = true;
  int opened = 0;
  int writes = 0;  // messages other than GetP
  bool ignoreMixerMode = false;  // acks a mixer mode but doesn't take it
  std::map<int, std::string> names;  // the names written, by channel
  std::map<std::tuple<int, int, int>, float> gains;  // the matrix: (mix, source, side) -> dB
  int gainsWritten = 0;                              // gains in the mprm messages

  FakeQuantum() {
    putFloat(status, at::kMain, -16.85f);
    putFloat(status, at::kDim, -10.0f);
    status[at::kMuteButton] = 1;        // Dim
    putFloat(status, at::kPhones1, -27.85f);
    putFloat(status, at::kPhones2, -96.0f);
    status[at::kMainEncoder] = 5;       // All
    status[at::kSpeakerSwitching] = 26; // A - B
    status[at::kSpeaker] = 1;           // A
    status[at::kLed] = 60;
    for (std::size_t i = 0; i < 10; ++i) status[at::kFirmware + i] = static_cast<std::uint8_t>("v3.03.1122"[i]);
    status[at::kSpdifSource] = 15;      // S/PDIF Out
    putFloat(status, at::input(0) + at::kGain, 2.0f);
    putFloat(status, at::input(0) + at::kTrim, 6.0f);
    status[at::input(0) + at::kLinked] = 1;
    status[at::input(1) + at::kLinked] = 1;
    putFloat(status, 0, 0.5f);          // In 1's level, the first input meter
  }
  // The output meters a mixer mode shows: none in bypass (1), every mix in Analog + ADAT (3), all
  // but the ADAT Out mixes (5..12, meters 10..25) in Analog Out (5). Called with q->m held.
  void mixerMeters(int mode) {
    for (std::size_t j = 0; j < 32; ++j) {
      const bool adat = j >= 10 && j < 26;
      putFloat(status, at::kOutputMeters + 4 * j, mode == 1 || (mode == 5 && adat) ? 0.0f : 1e-8f);
    }
  }
};

struct FakeQuantumLink final : Link {
  std::shared_ptr<FakeQuantum> q;
  std::optional<std::vector<std::uint8_t>> answer;
  explicit FakeQuantumLink(std::shared_ptr<FakeQuantum> quantum) : q(std::move(quantum)) {}

  std::expected<std::vector<std::uint8_t>, std::string> vendorIn(std::uint8_t request, std::uint16_t, std::uint16_t) override {
    std::lock_guard lock(q->m);
    if (!q->plugged) return std::unexpected("No such device");
    return request == 0 ? hex("0100") : hex("00080000");
  }
  std::expected<void, std::string> send(std::span<const std::uint8_t> data) override {
    std::lock_guard lock(q->m);
    if (!q->plugged) return std::unexpected("No such device");
    auto m = decode(data);
    REQUIRE(m);
    if (m->op != kGet) {
      ++q->writes;
      // A global int setting lands in the status where the device reports it (the LED here).
      if (m->op == kSet && m->kind == kInt && m->section == kSectionGlobal && m->body.size() >= 12 && m->body[4] == 15)
        std::copy_n(m->body.begin() + 8, 4, q->status.begin() + at::kLed);
      if (m->op == kSet && m->kind == tormix::quantum::usb::kGains)
        if (auto g = tormix::quantum::usb::parseGains(*m))
          for (const auto& x : *g) {
            q->gains[{x.mix, x.source, x.side}] = x.db;
            ++q->gainsWritten;
          }
      if (m->op == kSet && m->kind == kName && m->body.size() >= 40)
        q->names[m->body[0]] = std::string(reinterpret_cast<const char*>(m->body.data() + 8));
      // The mixer mode isn't in the status; the output meters show it.
      if (m->op == kSet && m->kind == kInt && m->section == kSectionGlobal && m->body.size() >= 12 && m->body[4] == 14)
        if (!q->ignoreMixerMode) q->mixerMeters(m->body[8]);
      answer = encode(Message{.fromDevice = true, .seq = m->seq});  // the ack: the header alone
      return {};
    }
    Message reply = *m;
    reply.fromDevice = true;
    reply.op = kReply;
    if (m->kind == kStatus) reply.body = q->status;
    answer = encode(reply);
    return {};
  }
  std::expected<std::vector<std::uint8_t>, std::string> receive(std::size_t, std::chrono::milliseconds) override {
    std::lock_guard lock(q->m);
    if (!q->plugged || !answer) return std::unexpected("the device didn't answer");
    auto a = std::move(*answer);
    answer.reset();
    return a;
  }
};

Device fakeDevice(std::shared_ptr<FakeQuantum> q) {
  Device d;
  d.link = std::make_unique<FakeQuantumLink>(std::move(q));
  d.vendorId = kVendorFender;
  d.productId = 0x0210;
  d.product = "Quantum HD 8";
  d.serial = "QT1";
  d.captureChannels = hd8Capture();
  d.playbackChannels = hd8Playback();
  return d;
}

// The backend's intervals, short: the tests don't sit out its seconds. A wait for something
// that must not come lasts a few of them.
constexpr tormix::quantum::UsbTimings kFast{.poll = std::chrono::milliseconds(10),
                                            .retry = std::chrono::milliseconds(50),
                                            .audio = std::chrono::milliseconds(50),
                                            .mixerModeHold = std::chrono::milliseconds(100),
                                            .mixSave = std::chrono::milliseconds(50)};

tormix::quantum::UsbOpener opener(std::shared_ptr<FakeQuantum> q) {
  return [q]() -> std::expected<Device, std::string> {
    {
      std::lock_guard lock(q->m);
      if (!q->plugged) return std::unexpected("no Quantum is connected");
      ++q->opened;
    }
    return fakeDevice(q);
  };
}

// The HD 8 as the model tests start (TEST_CASE_FIXTURE): the fake device and its layout.
struct Hd8 {
  std::shared_ptr<FakeQuantum> q = std::make_shared<FakeQuantum>();
  Device d = fakeDevice(q);
  const StatusLayout* l = findLayout(0x0210);
  Hd8() { REQUIRE(l != nullptr); }
};

float value(const tormix::DeviceModel& m, std::string_view id) {
  const auto* p = m.find(id);
  REQUIRE_MESSAGE(p != nullptr, id);
  return std::get<float>(p->value);
}

}  // namespace

TEST_CASE_FIXTURE(Hd8, "quantum usb model: names from the device, settings from the status") {
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  const auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);

  CHECK(m.info.id == "quantum-QT1");
  CHECK(m.info.name == "Quantum HD 8");
  CHECK(m.info.firmware == "v3.03.1122");
  CHECK(m.info.backend == "quantum");
  REQUIRE(m.inputs.size() == 36);
  CHECK(m.inputs[0].hardwareLabel == "Instrument / Mic / Line 1");
  CHECK(m.inputs[0].kind == tormix::ChannelKind::Analog);
  CHECK(m.inputs[8].hardwareLabel == "SPDIF In Left");
  CHECK(m.inputs[10].hardwareLabel == "ADAT In 1");
  CHECK(m.inputs[10].kind == tormix::ChannelKind::Digital);
  CHECK(m.inputs[26].hardwareLabel == "USB Main Left");
  CHECK(m.inputs[26].kind == tormix::ChannelKind::Playback);
  CHECK(m.inputs[0].stereoPartner == 2);
  CHECK_FALSE(m.inputs[2].stereoPartner);
  REQUIRE(m.mixes.size() == 15);
  CHECK(m.mixes[0].id == "main");
  CHECK(m.mixes[0].label == "Main");
  CHECK(m.mixes[14].id == "aux14");
  CHECK(m.mixes[14].label == "Loopback 2");

  CHECK(tormix::volumeToDb(value(m, "device.mainOutVolume")) == doctest::Approx(-16.85).epsilon(0.01));
  CHECK(tormix::formatValue(*m.find("device.dimLevel")) == "-10.0 dB");
  CHECK(tormix::formatValue(*m.find("device.muteButtonMode")) == "Dim");
  CHECK(tormix::formatValue(*m.find("device.mainOutVolumeLink")) == "All");
  CHECK(tormix::formatValue(*m.find("device.speakerSelectMode")) == "A - B");
  CHECK(value(m, "device.speakerA") == 1.0f);
  CHECK(value(m, "device.speakerB") == 0.0f);
  CHECK(value(m, "device.mute") == 0.0f);
  CHECK(tormix::formatValue(*m.find("device.phones1_src")) == "Main");
  CHECK(tormix::formatValue(*m.find("device.spdifSource")) == "S/PDIF Out");
  CHECK(tormix::formatValue(*m.find("device.ledBrightness")) == "60%");
  CHECK(tormix::formatValue(*m.find("device.phones2_volume")) == "-inf dB");
  CHECK(tormix::formatValue(*m.find("input.1.gain")) == "2.0 dB");
  CHECK(tormix::formatValue(*m.find("input.1.trim")) == "6.0 dB");
  CHECK(value(m, "input.1.link") == 1.0f);
  CHECK(m.find("input.9.gain") == nullptr);  // no preamp
  CHECK(tormix::formatValue(*m.find("device.mixerMode")) == "Mixer Bypass");  // from the meters: all 0
  // Links can be written, but for the inputs that are always a pair.
  auto fixedPair = [&](const std::string& pid) {
    for (std::size_t i = 0; i < l->inputs.size(); ++i)
      if (l->inputs[i].fixedPair && pid == std::format("input.{}.link", i + 1)) return true;
    return false;
  };
  for (const auto& [pid, p] : m.params)
    CHECK_MESSAGE(p.info.readOnly == (!tormix::quantum::usbWritable(pid) || fixedPair(pid)), pid);
  CHECK(m.find("input.27.link")->info.readOnly);
  CHECK(m.inputs[26].stereoPartner == 28);
  CHECK_FALSE(m.find("device.mainOutVolume")->info.readOnly);
  CHECK(m.find("device.mainOutVolumeLink.blocked")->info.readOnly);

  const auto meters = tormix::quantum::usbMeters(*l, *s);
  REQUIRE(meters.size() == 36 + 32);
  CHECK(meters[0].id == "input.1");
  CHECK(meters[0].level == 0.5f);
  CHECK(meters[36].id == "mix.main.l");
  CHECK(meters[37].id == "mix.main.r");
  CHECK(meters[38].id == "mix.aux1.l");     // Output 3/4
  CHECK(meters[36 + 2 * 5].id == "mix.aux5.l");  // ADAT Out 1/2
  CHECK(meters[36 + 2 * 14 + 1].id == "mix.aux14.r");  // Loopback 2
  CHECK(meters[66].id == "output.spdif.l");
  CHECK(meters[67].id == "output.spdif.r");
  for (std::size_t i = 0; i < meters.size(); ++i) CHECK_MESSAGE(!meters[i].id.starts_with("x.meter"), meters[i].id);
  // The pairs' mixes are the model's mixes.
  for (std::size_t k = 0; k < m.mixes.size(); ++k) CHECK(meters[36 + 2 * k].id == std::format("mix.{}.l", m.mixes[k].id));
}

TEST_CASE("quantum usb: the main encoder's values, as Universal Control sends them") {
  // Universal Control's menu picked from the top: HD 8 capture 09, HD 2 on 2026-12-22.
  auto label = [](std::uint16_t product, std::int32_t v) {
    return globalValueText({4, false, v}, {}, *findLayout(product));
  };
  const std::vector<std::pair<std::int32_t, std::string>> hd8 = {{0, "None"}, {5, "All"}, {1, "1-2"}, {2, "1-4"},
                                                                 {3, "1-6"},  {4, "1-8"}, {6, "All + ADAT"}};
  for (const auto& [v, name] : hd8) CHECK(label(0x0210, v) == name);
  const std::vector<std::pair<std::int32_t, std::string>> hd2 = {{0, "None"}, {5, "All"}, {1, "1-2"}, {6, "All + ADAT"}};
  for (const auto& [v, name] : hd2) CHECK(label(0x020c, v) == name);
  CHECK(label(0x020c, 3) == "3");  // not one of the HD 2's
}

TEST_CASE("quantum usb model: the HD 2, whose mix numbers have gaps") {
  auto q = std::make_shared<FakeQuantum>();
  Device d = fakeDevice(q);
  d.productId = 0x020c;
  d.product = "Quantum HD 2";
  d.captureChannels = {"Instrument / Mic / Line 1", "Instrument / Mic / Line 2", "Loopback 1 Left", "Loopback 1 Right",
                       "Loopback 2 Left", "Loopback 2 Right", "SPDIF In Left", "SPDIF In Right"};
  d.playbackChannels = {"Main Left", "Main Right", "Output 3", "Output 4", "Reamp 1", "Reamp 2", "SPDIF Out Left", "SPDIF Out Right"};
  for (int i = 1; i <= 16; ++i) {
    d.captureChannels.push_back(std::format("ADAT In {}", i));
    d.playbackChannels.push_back(std::format("ADAT Out {}", i));
  }
  const auto* l = findLayout(0x020c);
  REQUIRE(l != nullptr);
  q->status[at::kSpeakerSwitching] = 0;
  q->status[at::kMainEncoder] = 1;
  putFloat(q->status, 4 * 26, 0.003f);  // a tone on USB 1
  q->status[336] = 5;  // phones 1 source: ADAT Out 1/2
  // Mixer on: the mixes it has play (pairs 2-4 stay 0).
  for (std::size_t pair = 0; pair < 16; ++pair)
    for (std::size_t side = 0; side < 2; ++side)
      if (pair < 2 || pair > 4) putFloat(q->status, 144 + 8 * pair + 4 * side, 8.5e-11f);  // the noise floor
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);

  REQUIRE(m.inputs.size() == 24);
  CHECK(m.inputs[1].hardwareLabel == "Instrument / Mic / Line 2");
  CHECK(m.inputs[2].hardwareLabel == "SPDIF In Left");
  CHECK(m.inputs[4].hardwareLabel == "ADAT In 1");
  CHECK(m.inputs[19].hardwareLabel == "ADAT In 16");
  CHECK(m.inputs[20].hardwareLabel == "USB Main Left");
  CHECK(m.find("input.2.gain") != nullptr);
  CHECK(m.find("input.3.gain") == nullptr);
  REQUIRE(m.mixes.size() == 12);
  CHECK(m.mixes[1].label == "Output 3/4");
  CHECK(m.mixes[2].label == "ADAT Out 1/2");
  CHECK(m.mixes[11].label == "Loopback 2");
  CHECK(m.find("device.phones2_volume") == nullptr);
  CHECK(m.find("device.phones2_src") == nullptr);
  CHECK(tormix::formatValue(*m.find("device.mainOutVolumeLink")) == "1-2");
  CHECK(tormix::formatValue(*m.find("device.phones1_src")) == "ADAT Out 1/2");
  CHECK(tormix::formatValue(*m.find("device.mixerMode")) == "Analog + ADAT");

  // Choices go out as the device numbers them (recorded from Universal Control).
  auto sent = [&](std::string_view id, std::size_t choice) {
    const auto w = tormix::quantum::usbWrite(m, *l, id, tormix::enumValue(choice, m.find(id)->info.enumLabels.size()));
    REQUIRE_MESSAGE(w.has_value(), id);
    return parseSetting(w->front())->i;
  };
  CHECK(sent("device.phones1_src", 1) == 1);
  CHECK(sent("device.phones1_src", 2) == 5);
  CHECK(sent("device.phones1_src", 9) == 12);
  CHECK(sent("device.phones1_src", 11) == 14);
  CHECK(sent("device.spdifSource", 2) == 5);
  CHECK(sent("device.spdifSource", 12) == 15);  // S/PDIF Out
  CHECK(sent("device.mainOutVolumeLink", 2) == 5);
  CHECK(sent("device.mainOutVolumeLink", 3) == 6);

  // The matrix Universal Control sent when the mixer was turned on: 576 gains, four of them 0 dB.
  const auto gains = tormix::quantum::usbMixGains(m, *l, tormix::quantum::usbFullMix(m, *l, {}));
  CHECK(gains.size() == 576);
  std::set<int> mixes, sources;
  std::set<std::tuple<int, int, int>> open;
  for (const auto& g : gains) {
    mixes.insert(g.mix);
    sources.insert(g.source);
    if (g.db > -90.0f) open.insert({g.mix, g.source, g.side});
  }
  CHECK(mixes == std::set<int>{0, 1, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14});
  CHECK(sources.size() == 24);
  CHECK(*sources.rbegin() == 35);
  CHECK(open == std::set<std::tuple<int, int, int>>{{0, 10, 0}, {0, 11, 1}, {1, 12, 0}, {1, 13, 1}});

  REQUIRE(s->inputMeters.size() == 24);
  CHECK(s->inputMeters[20] == 0.003f);  // USB 1
  CHECK(s->inputMeters[19] == 0.0f);
  std::set<std::string> meters;
  for (const auto& x : tormix::quantum::usbMeters(*l, *s)) meters.insert(x.id);
  for (const auto& mix : m.mixes) CHECK(meters.contains(std::format("mix.{}.l", mix.id)));
  CHECK_FALSE(meters.contains("mix.aux255.l"));

  // ADAT 9-16 off above 48 kHz, all of ADAT above 96.
  auto why = [&](unsigned rate, std::string_view id) {
    const auto at = tormix::quantum::usbDeviceModel(d, *l, *s, AudioState{.rate = rate});
    return std::get<std::string>(at.find(id)->value);
  };
  CHECK(why(48000, "input.13.blocked").empty());
  CHECK_FALSE(why(96000, "input.13.blocked").empty());
  CHECK(why(96000, "input.5.blocked").empty());
  CHECK_FALSE(why(192000, "input.5.blocked").empty());
}

TEST_CASE_FIXTURE(Hd8, "quantum usb model: the main encoder is off while speaker switching is on") {
  auto blockedIn = [&](const std::vector<std::pair<std::string, tormix::ParamValue>>& values) {
    const auto it = std::ranges::find(values, std::string("device.mainOutVolumeLink.blocked"),
                                      &std::pair<std::string, tormix::ParamValue>::first);
    REQUIRE(it != values.end());
    return std::get<std::string>(it->second);
  };

  auto s = parseStatus(q->status, *l);  // speaker switching A - B
  REQUIRE(s);
  const auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);
  const auto* p = m.find("device.mainOutVolumeLink.blocked");
  REQUIRE(p != nullptr);
  CHECK(p->info.readOnly);
  CHECK(p->info.label.empty());  // not a row of its own in the settings
  CHECK(std::get<std::string>(p->value) == "Off while speaker switching is on");
  CHECK(tormix::formatValue(*m.find("device.mainOutVolumeLink")) == "All");  // its value is kept
  CHECK(m.find("device.speakerSelectMode.blocked") == nullptr);  // no rule for the others

  q->status[at::kSpeakerSwitching] = 30;  // A - A + B
  s = parseStatus(q->status, *l);
  REQUIRE(s);
  CHECK(blockedIn(tormix::quantum::usbValues(d, *l, *s, std::nullopt)) == "Off while speaker switching is on");

  q->status[at::kSpeakerSwitching] = 0;  // off
  s = parseStatus(q->status, *l);
  REQUIRE(s);
  CHECK(blockedIn(tormix::quantum::usbValues(d, *l, *s, std::nullopt)).empty());
}

TEST_CASE("quantum usb backend: connects, follows the front panel, refuses changes, reconnects") {
  using namespace tormix;
  auto q = std::make_shared<FakeQuantum>();
  auto b = quantum::createQuantumUsbBackend({}, opener(q), kFast);
  std::vector<BackendEvent> seen;
  CHECK(b->set("", "device.mute", 1.0f).error().code == Error::Code::NotConnected);
  REQUIRE(b->start());

  auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(connected->model.info.id == "quantum-QT1");
  CHECK(test::waitEvent<MetersEvent>(*b, seen));

  // Mute pressed on the device.
  {
    std::lock_guard lock(q->m);
    q->status[at::kMute] = 2;
  }
  auto changed = test::waitEvent<ValueChangedEvent>(*b, seen);
  REQUIRE(changed);
  CHECK(changed->deviceId == "quantum-QT1");
  CHECK(changed->paramId == "device.mute");
  CHECK(std::get<float>(changed->value) == 1.0f);

  auto refused = b->set("", "device.mainOutVolumeLink.blocked", std::string("no"));  // read-only
  REQUIRE_FALSE(refused);
  CHECK(refused.error().code == Error::Code::InvalidArgument);
  auto greyed = b->set("", "device.mainOutVolumeLink", 0.0f);  // off while speaker switching is on
  REQUIRE_FALSE(greyed);
  CHECK(greyed.error().message == "Off while speaker switching is on");
  CHECK(b->set("", "device.nothing", 0.0f).error().code == Error::Code::NotFound);
  CHECK(b->set("quantum-other", "device.mute", 0.0f).error().code == Error::Code::NotFound);

  // Unplugged, then back.
  {
    std::lock_guard lock(q->m);
    q->plugged = false;
  }
  CHECK(test::waitEvent<DisconnectedEvent>(*b, seen));
  CHECK(b->set("", "device.mute", 0.0f).error().code == Error::Code::NotConnected);
  {
    std::lock_guard lock(q->m);
    q->plugged = true;
  }
  CHECK(test::waitEvent<ConnectedEvent>(*b, seen));

  b->stop();
  std::lock_guard lock(q->m);
  CHECK(q->opened == 2);
  CHECK(q->writes == 0);  // nothing but reads went to the device
}

TEST_CASE_FIXTURE(Hd8, "quantum usb writes: each status setting as Universal Control sends it") {
  using tormix::enumValue;
  using tormix::quantum::usbWrite;
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);
  // The settings each change sends: section, ch, id, and the int or float value.
  auto sent = [&](std::string_view id, tormix::ParamValue v) {
    auto r = usbWrite(m, *l, id, v);
    REQUIRE_MESSAGE(r, id);
    std::vector<Setting> out;
    for (const auto& msg : *r) {
      CHECK(msg.op == kSet);
      CHECK(msg.target == kAppl);
      auto st = parseSetting(msg);
      REQUIRE(st);
      out.push_back(*st);
    }
    return out;
  };
  auto why = [&](std::string_view id, tormix::ParamValue v) {
    auto r = usbWrite(m, *l, id, v);
    return r ? std::string() : r.error();
  };
  auto set = [&](std::string_view id, float v) { m.find(id)->value = v; };

  // Mute and dim: one value, both bits.
  auto mute = sent("device.mute", 1.0f);
  REQUIRE(mute.size() == 1);
  CHECK((mute[0].section == 0 && mute[0].id == 0 && mute[0].kind == kInt && mute[0].i == 2));
  set("device.mute", 1.0f);
  CHECK(sent("device.dim", 1.0f)[0].i == 3);
  CHECK(sent("device.mute", 0.0f)[0].i == 0);  // dim still off in the model

  CHECK(sent("device.muteButtonMode", enumValue(0, 2))[0].i == 0);
  auto main = sent("device.mainOutVolume", 0.5f)[0];
  CHECK((main.id == 2 && main.kind == kFloat));
  CHECK(main.f == doctest::Approx(tormix::volumeToDb(0.5)));
  CHECK(sent("device.phones1_volume", 0.0f)[0].f == doctest::Approx(tormix::kFaderFloorDb));
  CHECK(sent("device.phones2_volume", 1.0f)[0].id == 9);
  CHECK(sent("device.dimLevel", 0.5f)[0].f == doctest::Approx(-15.0));
  CHECK(sent("device.ledBrightness", 0.4f)[0].i == 40);
  CHECK(sent("device.phones1_src", enumValue(13, 15))[0].i == 13);  // Loopback 1
  CHECK(sent("device.phones2_src", enumValue(1, 15))[0].id == 10);
  CHECK(sent("device.spdifSource", enumValue(15, 16))[0].i == 15);  // its own channels
  CHECK(sent("device.spdifSource", enumValue(0, 16))[0].i == 0);    // Main

  // The main encoder is greyed out while speaker switching is on (A - B here).
  CHECK(why("device.mainOutVolumeLink", enumValue(1, 7)) == "Off while speaker switching is on");
  // A - B: one speaker; A - A + B: A, and B with it or not.
  CHECK(sent("device.speakerB", 1.0f)[0].i == 2);
  CHECK(sent("device.speakerA", 0.0f)[0].i == 2);
  CHECK(sent("device.speakerA", 1.0f)[0].i == 1);
  auto mode = sent("device.speakerSelectMode", enumValue(2, 3));
  REQUIRE(mode.size() == 2);
  CHECK((mode[0].id == 5 && mode[0].i == 30 && mode[1].id == 6 && mode[1].i == 1));
  set("device.speakerSelectMode", enumValue(2, 3));
  CHECK(sent("device.speakerB", 1.0f)[0].i == 3);
  CHECK(sent("device.speakerB", 0.0f)[0].i == 1);
  CHECK(why("device.speakerA", 0.0f) == "A is always on in A - A + B");
  auto off = sent("device.speakerSelectMode", enumValue(0, 3));
  CHECK((off[0].i == 0 && off[1].i == 0));
  set("device.speakerSelectMode", enumValue(0, 3));
  CHECK(why("device.speakerB", 1.0f) == "Speaker switching is off");

  // The preamps: section 1, channels from 0.
  auto gain = sent("input.1.gain", 0.5f)[0];
  CHECK((gain.section == 1 && gain.ch == 0 && gain.id == 2 && gain.kind == kFloat));
  CHECK(gain.f == doctest::Approx(37.5));
  CHECK(sent("input.8.trim", 1.0f)[0].f == doctest::Approx(12.0));
  CHECK(sent("input.8.trim", 1.0f)[0].ch == 7);
  CHECK(sent("input.3.hpf", 1.0f)[0].id == 4);
  CHECK(sent("input.3.pad", 1.0f)[0].id == 5);
  auto phantom = sent("input.4.phantom", 1.0f)[0];
  CHECK((phantom.ch == 3 && phantom.id == 10 && phantom.i == 1));
  auto link = sent("input.4.link", 0.0f);
  REQUIRE(link.size() == 2);
  CHECK((link[0].ch == 2 && link[1].ch == 3 && link[0].id == 1 && link[0].i == 0));
  CHECK(sent("input.5.autogain", 1.0f)[0].id == 6);
  CHECK(why("input.5.autogain", 0.0f) == "Auto gain ends by itself");

  // Not written: unknown, read-only, not a number.
  CHECK_FALSE(why("input.9.gain", 0.5f).empty());
  CHECK_FALSE(why("device.mainOutVolumeLink.blocked", std::string("x")).empty());
  CHECK_FALSE(why("device.mute", std::string("on")).empty());
  CHECK(tormix::quantum::usbWritable("input.12.phantom"));
  CHECK_FALSE(tormix::quantum::usbWritable("input.1.blocked"));
}

TEST_CASE("quantum usb: the mixer mode, from the output meters") {
  FakeQuantum q;
  const auto* l = findLayout(0x0210);
  REQUIRE(l != nullptr);
  REQUIRE(l->mixerModes.size() == 3);
  auto read = [&] {
    auto s = parseStatus(q.status, *l);
    REQUIRE(s);
    return *s;
  };
  q.mixerMeters(1);
  CHECK(mixerModesFromMeters(*l, read()) == std::vector<std::size_t>{0});
  q.mixerMeters(3);
  CHECK(mixerModesFromMeters(*l, read()) == std::vector<std::size_t>{1});
  // The ADAT mixes silent: Analog Out, or Analog + ADAT with nothing sent to them.
  q.mixerMeters(5);
  CHECK(mixerModesFromMeters(*l, read()) == std::vector<std::size_t>{2, 1});

  // Bypass with music on USB 1/2: Main and Loopback 1 show it, the rest read exactly 0 (HD 2,
  // 2026-12-22). A mixer already known to be on still fits: its mixes can be off.
  for (const std::uint16_t product : std::array<std::uint16_t, 2>{0x0210, 0x020c}) {
    const auto* layout = findLayout(product);
    auto pairs = [&](std::initializer_list<std::size_t> on) {
      FakeQuantum f;
      for (auto pair : on)
        for (std::size_t side = 0; side < 2; ++side) putFloat(f.status, 144 + 8 * pair + 4 * side, 0.003f);
      return mixerModesFromMeters(*layout, *parseStatus(f.status, *layout));
    };
    CHECK(pairs({}) == std::vector<std::size_t>{0});
    CHECK(pairs({0, 13}) == std::vector<std::size_t>{0, 2, 1});
    CHECK(pairs({0, 1, 2, 3, 4, 13, 14, 15}) == std::vector<std::size_t>{2, 1});
    CHECK(pairs({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}) == std::vector<std::size_t>{1});
  }

  // In the model: an enum with the modes' labels, writable, sent as global 14; the most
  // specific mode where two fit.
  const auto d = fakeDevice(std::make_shared<FakeQuantum>());
  const auto m = tormix::quantum::usbDeviceModel(d, *l, read(), std::nullopt);
  const auto* p = m.find("device.mixerMode");
  REQUIRE(p != nullptr);
  CHECK(p->info.enumLabels == std::vector<std::string>{"Mixer Bypass", "Analog + ADAT", "Analog Out"});
  CHECK_FALSE(p->info.readOnly);
  CHECK(tormix::formatValue(*p) == "Analog Out");
  auto w = tormix::quantum::usbWrite(m, *l, "device.mixerMode", tormix::enumValue(2, 3));
  REQUIRE(w);
  REQUIRE(w->size() == 1);
  auto st = parseSetting(w->front());
  REQUIRE(st);
  CHECK((st->section == 0 && st->id == 14 && st->i == 5));
}

TEST_CASE("quantum usb backend: the mixer mode follows the meters, and is set") {
  using namespace tormix;
  using namespace std::chrono_literals;
  auto q = std::make_shared<FakeQuantum>();
  {
    std::lock_guard lock(q->m);
    q->mixerMeters(1);
  }
  auto b = quantum::createQuantumUsbBackend({}, opener(q), kFast);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(formatValue(*connected->model.find("device.mixerMode")) == "Mixer Bypass");
  auto modeChange = [&](std::chrono::milliseconds wait = 3s) {
    return test::waitEvent<ValueChangedEvent>(*b, seen, [](const ValueChangedEvent& e) { return e.paramId == "device.mixerMode"; },
                                              wait);
  };

  // Set: sent as global 14 and confirmed at once; the meters then agree (the fake lights them).
  REQUIRE(b->set("", "device.mixerMode", enumValue(1, 3)));
  auto mode = modeChange();
  REQUIRE(mode);
  CHECK(std::get<float>(mode->value) == enumValue(1, 3));

  // Changed elsewhere (another computer, before this one connected): the meters show it, and
  // once it has held the model follows.
  {
    std::lock_guard lock(q->m);
    q->mixerMeters(1);
  }
  mode = modeChange();
  REQUIRE(mode);
  CHECK(std::get<float>(mode->value) == enumValue(0, 3));

  // A mode the device didn't take: the value set comes back, then the meters put it right.
  {
    std::lock_guard lock(q->m);
    q->ignoreMixerMode = true;
  }
  REQUIRE(b->set("", "device.mixerMode", enumValue(2, 3)));
  mode = modeChange();
  REQUIRE(mode);
  CHECK(std::get<float>(mode->value) == enumValue(2, 3));
  mode = modeChange();
  REQUIRE(mode);
  CHECK(std::get<float>(mode->value) == enumValue(0, 3));

  // Meters that fit two modes keep the one the model has: Analog + ADAT stays when the ADAT
  // mixes go quiet.
  {
    std::lock_guard lock(q->m);
    q->ignoreMixerMode = false;
  }
  REQUIRE(b->set("", "device.mixerMode", enumValue(1, 3)));
  REQUIRE(modeChange());
  {
    std::lock_guard lock(q->m);
    q->mixerMeters(5);
  }
  CHECK_FALSE(modeChange(5 * kFast.mixerModeHold));
  b->stop();
}

TEST_CASE_FIXTURE(Hd8, "quantum usb names: Tormix's copy, written as St32, Universal Control's name for none") {
  CHECK(l->inputs[0].defaultName == "In  1");
  CHECK(l->inputs[9].defaultName == "S/PDIF  2");
  CHECK(l->inputs[25].defaultName == "ADAT  16");
  CHECK(l->inputs[35].defaultName == "USB  10");
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  std::vector<std::string> names(36);
  names[2] = "Synth L";
  const auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt, names);
  const auto* p = m.find("input.3.name");
  REQUIRE(p != nullptr);
  CHECK_FALSE(p->info.readOnly);
  CHECK(std::get<std::string>(p->value) == "Synth L");
  CHECK(m.inputs[2].userLabel == "Synth L");
  CHECK(std::get<std::string>(m.find("input.36.name")->value).empty());
  CHECK(m.inputs[0].userLabel.empty());

  auto sent = [&](std::string_view id, tormix::ParamValue v) {
    auto r = tormix::quantum::usbWrite(m, *l, id, v);
    REQUIRE_MESSAGE(r, id);
    REQUIRE(r->size() == 1);
    auto st = parseSetting(r->front());
    REQUIRE(st);
    return *st;
  };
  auto named = sent("input.11.name", std::string("Vocal mic"));
  CHECK((named.section == 1 && named.ch == 10 && named.id == 0 && named.kind == kName && named.name == "Vocal mic"));
  CHECK(sent("input.11.name", std::string()).name == "ADAT  1");  // none: Universal Control's
  // Cut to 31 bytes, not inside a UTF-8 character.
  CHECK(sent("input.1.name", std::string(30, 'x') + "\xc3\xa6").name == std::string(30, 'x'));
  CHECK_FALSE(tormix::quantum::usbWrite(m, *l, "input.1.name", 0.5f));
}

TEST_CASE("quantum usb backend: names are kept, and written at connect once there is a copy") {
  using namespace tormix;
  const auto dir = test::tempPath("quantum-names");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  auto q = std::make_shared<FakeQuantum>();
  {
    auto b = quantum::createQuantumUsbBackend({.stateDir = dir}, opener(q), kFast);
    std::vector<BackendEvent> seen;
    REQUIRE(b->start());
    REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
    {
      std::lock_guard lock(q->m);
      CHECK(q->writes == 0);  // no copy yet: nothing written at connect
    }
    REQUIRE(b->set("", "input.3.name", std::string("Synth L")));
    auto named = test::waitEvent<ValueChangedEvent>(*b, seen, [](const ValueChangedEvent& e) { return e.paramId == "input.3.name"; });
    REQUIRE(named);
    CHECK(std::get<std::string>(named->value) == "Synth L");
    b->stop();
  }
  {
    std::ifstream in(dir / "quantum-QT1.json");
    REQUIRE(in);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("\"3\": \"Synth L\"") != std::string::npos);
  }
  {
    std::lock_guard lock(q->m);
    q->writes = 0;
    q->names.clear();
  }
  // The next connect writes the whole copy, every input's name.
  auto b = quantum::createQuantumUsbBackend({.stateDir = dir}, opener(q), kFast);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(connected->model.inputs[2].userLabel == "Synth L");
  b->stop();
  std::lock_guard lock(q->m);
  CHECK(q->writes == 36);
  CHECK(q->names[2] == "Synth L");
  CHECK(q->names[0] == "In  1");
  std::filesystem::remove_all(dir);
}

TEST_CASE_FIXTURE(Hd8, "quantum usb mix: Universal Control's default, and the gains it makes") {
  using tormix::quantum::usb::kGainOff;
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  const auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);
  CHECK(m.caps.sends);
  auto mix = tormix::quantum::usbFullMix(m, *l);
  auto gain = [&](const tormix::quantum::UsbMix& x, int mixNo, int source, int side) {
    for (const auto& g : tormix::quantum::usbMixGains(m, *l, x))
      if (g.mix == mixNo && g.source == source && g.side == side) return g.db;
    FAIL("no such gain");
    return 0.0f;
  };
  REQUIRE(tormix::quantum::usbMixGains(m, *l, mix).size() == 15 * 36 * 2);
  // As capture 04: the computer's pairs into Main and Out 3/4.., pairs apart, singles centred.
  CHECK(gain(mix, 0, 10, 0) == 0.0f);       // USB 1 (input 27) -> Main L
  CHECK(gain(mix, 0, 10, 1) == kGainOff);
  CHECK(gain(mix, 0, 11, 1) == 0.0f);       // USB 2 -> Main R
  CHECK(gain(mix, 1, 12, 0) == 0.0f);       // USB 3 -> Out 3/4
  CHECK(gain(mix, 0, 12, 0) == -96.0f);     // .. and not Main
  CHECK(gain(mix, 4, 18, 0) == 0.0f);       // USB 9 -> Out 9/10
  CHECK(gain(mix, 0, 0, 0) == -96.0f);      // In 1 (linked) at the floor, hard left
  CHECK(gain(mix, 0, 0, 1) == kGainOff);
  CHECK(gain(mix, 0, 20, 0) == -99.0f);     // ADAT 1 (input 11), centred: -3 dB each side
  CHECK(gain(mix, 13, 20, 1) == -99.0f);
  CHECK(gain(mix, 0, 2, 0) == -99.0f);      // In 3: not linked here

  // A master is added to its mix; the user's Main at +0.117 dB is today's HD 8.
  mix["mix.main.level"] = 0.117f;
  CHECK(gain(mix, 0, 10, 0) == doctest::Approx(0.117f));
  CHECK(gain(mix, 0, 20, 0) == doctest::Approx(-98.883f));
  CHECK(gain(mix, 1, 12, 0) == 0.0f);
  // A pan: constant power, hard left is 0 dB and off.
  mix["mix.main.input.11.pan"] = 0.0f;
  mix["mix.main.input.11.level"] = 0.0f;
  CHECK(gain(mix, 0, 20, 0) == doctest::Approx(0.117f));
  CHECK(gain(mix, 0, 20, 1) == kGainOff);
  CHECK(gain(mix, 2, 20, 1) == kGainOff);  // the pan holds in every mix
  mix["mix.main.input.11.pan"] = 0.25f;
  CHECK(gain(mix, 0, 20, 0) > gain(mix, 0, 20, 1));
  CHECK(gain(mix, 0, 20, 0) < 0.117f);
  // Mute: the input off in every mix. Solo: every other input off, in Main only.
  mix["mix.main.input.27.mute"] = 1.0f;
  CHECK(gain(mix, 0, 10, 0) == kGainOff);
  CHECK(gain(mix, 3, 10, 0) == kGainOff);
  mix["mix.main.input.27.mute"] = 0.0f;
  mix["mix.main.input.11.solo"] = 1.0f;
  CHECK(gain(mix, 0, 10, 0) == kGainOff);
  CHECK(gain(mix, 1, 12, 0) == 0.0f);
  CHECK(gain(mix, 0, 20, 0) > kGainOff);
  // Never below off.
  mix["mix.aux1.level"] = -96.0f;
  CHECK(gain(mix, 1, 0, 0) == kGainOff);

  // Tormix's copy in place of the default; ids it doesn't know are left out.
  const auto copied = tormix::quantum::usbFullMix(m, *l, {{"mix.aux2.input.1.level", -10.0f}, {"mix.nothing", 1.0f}});
  CHECK(copied.at("mix.aux2.input.1.level") == doctest::Approx(-10.0f).epsilon(0.001));
  CHECK_FALSE(copied.contains("mix.nothing"));
  CHECK(tormix::quantum::usbMixParam("mix.aux14.input.36.level"));
  CHECK(tormix::quantum::usbMixParam("mix.main.input.3.solo"));
  CHECK_FALSE(tormix::quantum::usbMixParam("mix.aux1.input.3.pan"));
  CHECK_FALSE(tormix::quantum::usbMixParam("mix.main.x.level"));
  // In the model: levels on the fader's taper, writable.
  const auto* p = m.find("mix.main.input.27.level");
  REQUIRE(p != nullptr);
  CHECK_FALSE(p->info.readOnly);
  CHECK(p->info.curve == tormix::Curve::Fader);
  CHECK(tormix::faderToDb(std::get<float>(p->value)) == doctest::Approx(0.0).epsilon(0.001));
  CHECK(m.find("mix.aux14.level") != nullptr);
  CHECK(tormix::quantum::usbMixFromModel("mix.main.level", static_cast<float>(tormix::dbToFader(0.0))) == 0.0f);
  CHECK(tormix::quantum::usbMixFromModel("mix.main.level", static_cast<float>(tormix::dbToFader(-6.0))) == -6.0f);
}

TEST_CASE("quantum usb backend: the mix is written whole once, then by change, and at every connect") {
  using namespace tormix;
  using namespace std::chrono_literals;
  const auto dir = test::tempPath("quantum-mix");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  auto q = std::make_shared<FakeQuantum>();
  {
    std::lock_guard lock(q->m);
    q->mixerMeters(3);  // the mixer on
  }
  auto changed = [](IMixerBackend& b, std::vector<BackendEvent>& seen, std::string id) {
    return test::waitEvent<ValueChangedEvent>(b, seen, [id](const ValueChangedEvent& e) { return e.paramId == id; }, 3s);
  };
  auto written = [&] {
    std::lock_guard lock(q->m);
    return std::exchange(q->gainsWritten, 0);
  };
  auto at = [&](int mix, int source, int side) {
    std::lock_guard lock(q->m);
    return q->gains.at({mix, source, side});
  };
  {
    auto b = quantum::createQuantumUsbBackend({.stateDir = dir}, opener(q), kFast);
    std::vector<BackendEvent> seen;
    REQUIRE(b->start());
    REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
    CHECK(written() == 0);  // no copy: nothing written at connect

    // The first change writes the whole matrix; the next only what it changed.
    REQUIRE(b->set("", "mix.main.input.11.level", static_cast<float>(dbToFader(-10.0))));
    REQUIRE(changed(*b, seen, "mix.main.input.11.level"));
    CHECK(written() == 1080);
    CHECK(at(0, 20, 0) == doctest::Approx(-13.0f).epsilon(0.001));
    REQUIRE(b->set("", "mix.main.input.11.pan", 0.0f));
    REQUIRE(changed(*b, seen, "mix.main.input.11.pan"));
    CHECK(written() == 30);  // ADAT 1 in 15 mixes, both sides
    CHECK(at(0, 20, 1) == quantum::usb::kGainOff);
    // A linked pair's other channel follows: 2 inputs x 2 sides.
    REQUIRE(b->set("", "mix.aux1.input.1.level", static_cast<float>(dbToFader(0.0))));
    REQUIRE(changed(*b, seen, "mix.aux1.input.2.level"));
    CHECK(written() == 2);  // hard-panned: the far sides stay off
    CHECK(at(1, 1, 1) == doctest::Approx(0.0f).epsilon(0.001));

    // Bypassed: nothing sent, but kept; turning the mixer on sends the whole matrix.
    REQUIRE(b->set("", "device.mixerMode", enumValue(0, 3)));
    REQUIRE(changed(*b, seen, "device.mixerMode"));
    REQUIRE(b->set("", "mix.main.level", static_cast<float>(dbToFader(-6.0))));
    REQUIRE(changed(*b, seen, "mix.main.level"));
    CHECK(written() == 0);
    REQUIRE(b->set("", "device.mixerMode", enumValue(1, 3)));
    REQUIRE(changed(*b, seen, "device.mixerMode"));
    CHECK(written() == 1080);
    CHECK(at(0, 10, 0) == doctest::Approx(-6.0f).epsilon(0.001));
    b->stop();
  }
  {
    std::lock_guard lock(q->m);
    q->gains.clear();
  }
  // The copy is written whole at the next connect, and the model is it.
  auto b = quantum::createQuantumUsbBackend({.stateDir = dir}, opener(q), kFast);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(written() == 1080);
  CHECK(at(0, 20, 0) == doctest::Approx(-10.0f - 6.0f).epsilon(0.001));
  CHECK(faderToDb(std::get<float>(connected->model.find("mix.main.input.11.level")->value)) ==
        doctest::Approx(-10.0).epsilon(0.001));
  CHECK(std::get<float>(connected->model.find("mix.main.input.11.pan")->value) == 0.0f);
  b->stop();
  std::filesystem::remove_all(dir);
}

TEST_CASE("quantum usb backend: a mixer that comes up off is turned on again, unless Tormix turned it off") {
  using namespace tormix;
  using namespace std::chrono_literals;
  const auto dir = test::tempPath("quantum-mixer-mode");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  auto q = std::make_shared<FakeQuantum>();
  auto meters = [&](int mode) {
    std::lock_guard lock(q->m);
    q->mixerMeters(mode);
    q->gains.clear();
    q->gainsWritten = 0;
    q->writes = 0;
  };
  auto isMode = [](const ValueChangedEvent& e) { return e.paramId == "device.mixerMode"; };
  // One run of Tormix: the mode at connect; then a mode set in it, or one the meters go to.
  auto run = [&](std::optional<std::size_t> set, std::optional<int> elsewhere = {}) {
    auto b = quantum::createQuantumUsbBackend({.stateDir = dir}, opener(q), kFast);
    std::vector<BackendEvent> seen;
    REQUIRE(b->start());
    auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
    REQUIRE(connected);
    if (set) {
      REQUIRE(b->set("", "device.mixerMode", enumValue(*set, 3)));
      REQUIRE(test::waitEvent<ValueChangedEvent>(*b, seen, isMode, 3s));
    }
    if (elsewhere) {
      meters(*elsewhere);
      REQUIRE(test::waitEvent<ValueChangedEvent>(*b, seen, isMode, 3s));
    }
    b->stop();
    return formatValue(*connected->model.find("device.mixerMode"));
  };
  auto count = [&](int FakeQuantum::* n) {
    std::lock_guard lock(q->m);
    return (*q).*n;
  };

  // Never chosen in Tormix: left as it is.
  meters(1);
  CHECK(run({}) == "Mixer Bypass");
  CHECK(count(&FakeQuantum::writes) == 0);

  // Chosen, then off at the next connect: on again in the same mode, with the whole matrix.
  run(2);
  meters(1);
  CHECK(run({}) == "Analog Out");
  CHECK(count(&FakeQuantum::gainsWritten) == 1080);
  {
    const auto s = parseStatus(q->status, *findLayout(0x0210));
    REQUIRE(s);
    CHECK(mixerModesFromMeters(*findLayout(0x0210), *s).front() == 2);
  }

  // Going off by itself while connected doesn't replace the choice.
  run({}, 1);
  CHECK(run({}) == "Analog Out");

  // Another mode that is on is left alone.
  meters(3);
  CHECK(run({}) == "Analog + ADAT");

  // Turned off in Tormix: stays off.
  run(0);
  meters(1);
  CHECK(run({}) == "Mixer Bypass");
  CHECK(count(&FakeQuantum::writes) == 0);
  std::filesystem::remove_all(dir);
}

TEST_CASE("quantum usb backend: writes the LED brightness, and the status confirms it") {
  using namespace tormix;
  auto q = std::make_shared<FakeQuantum>();
  auto b = quantum::createQuantumUsbBackend({}, opener(q), kFast);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));

  CHECK(b->set("", "device.ledBrightness", std::string("bright")).error().code == Error::Code::InvalidArgument);
  CHECK(b->set("", "device.mainOutVolumeLink", 0.0f).error().code == Error::Code::InvalidArgument);  // greyed out
  REQUIRE(b->set("", "device.ledBrightness", 0.4f));
  auto led = test::waitEvent<ValueChangedEvent>(*b, seen, [](const ValueChangedEvent& e) { return e.paramId == "device.ledBrightness"; });
  REQUIRE(led);
  CHECK(std::get<float>(led->value) == doctest::Approx(0.4f));
  {
    std::lock_guard lock(q->m);
    CHECK(q->status[at::kLed] == 40);
    CHECK(q->writes == 1);
  }

  // The same value again: written, and confirmed although nothing changed.
  REQUIRE(b->set("", "device.ledBrightness", 0.4f));
  CHECK(test::waitEvent<ValueChangedEvent>(*b, seen, [](const ValueChangedEvent& e) { return e.paramId == "device.ledBrightness"; }));

  b->stop();
  std::lock_guard lock(q->m);
  CHECK(q->writes == 2);
}

TEST_CASE_FIXTURE(Hd8, "quantum usb model: clock, rate, and the channels off above 96 kHz") {
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  AudioState a{.clocks = {"Internal", "S/PDIF", "ADAT", "Wordclock"},
               .clock = 0,
               .clockValid = {true, false, true, std::nullopt},
               .rate = 48000};
  auto m = tormix::quantum::usbDeviceModel(d, *l, *s, a);
  CHECK(tormix::formatValue(*m.find("device.clockSource")) == "Internal");
  CHECK(m.find("device.clockSource")->info.group == "Device");
  CHECK(value(m, "device.clock.locked") == 1.0f);
  CHECK(tormix::formatValue(*m.find("device.sampleRate")) == "48 kHz");
  auto blocked = [&](int n) { return std::get<std::string>(m.find(std::format("input.{}.blocked", n))->value); };
  // ADAT 9-16 are inputs 19-26; only they carry the rule.
  CHECK(m.find("input.18.blocked") == nullptr);
  CHECK(m.find("input.27.blocked") == nullptr);
  CHECK(blocked(19).empty());
  CHECK(blocked(26).empty());

  a.rate = 192000;
  a.clock = 1;  // S/PDIF, no signal
  m = tormix::quantum::usbDeviceModel(d, *l, *s, a);
  CHECK(tormix::formatValue(*m.find("device.sampleRate")) == "192 kHz");
  CHECK(tormix::formatValue(*m.find("device.clockSource")) == "S/PDIF");
  CHECK(value(m, "device.clock.locked") == 0.0f);
  CHECK(blocked(19) == "ADAT In 9 is off above 96 kHz");
  CHECK(blocked(26) == "ADAT In 16 is off above 96 kHz");

  a.clock = 3;  // Wordclock: no validity shown, so no lock parameter
  m = tormix::quantum::usbDeviceModel(d, *l, *s, a);
  CHECK(m.find("device.clock.locked") == nullptr);

  CHECK(tormix::quantum::rateText(44100) == "44.1 kHz");
  CHECK(tormix::quantum::rateText(0).starts_with("not known"));
  // Without an audio side: none of these.
  m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);
  CHECK(m.find("device.sampleRate") == nullptr);
  CHECK(m.find("input.19.blocked") == nullptr);
}

TEST_CASE_FIXTURE(Hd8, "quantum usb model: the phones' and S/PDIF's ADAT Out 9-16 choices off above 96 kHz") {
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  AudioState a{.clocks = {"Internal"}, .clock = 0, .clockValid = {true}, .rate = 48000};
  auto m = tormix::quantum::usbDeviceModel(d, *l, *s, a);
  const auto* phones = m.find("device.phones1_src");
  REQUIRE(phones != nullptr);
  CHECK(phones->info.enumBlocked.empty());
  const auto labels = phones->info.enumLabels;
  const auto at = [&](std::string_view name) {
    return static_cast<std::size_t>(std::ranges::find(labels, name) - labels.begin());
  };
  REQUIRE(at("ADAT Out 9/10") < labels.size());
  REQUIRE(at("ADAT Out 15/16") < labels.size());

  a.rate = 192000;
  m = tormix::quantum::usbDeviceModel(d, *l, *s, a);
  for (const auto* id : {"device.phones1_src", "device.phones2_src", "device.spdifSource"}) {
    const auto& info = m.find(id)->info;
    INFO(id);
    REQUIRE(info.enumBlocked.size() == info.enumLabels.size());
    CHECK(info.enumBlocked[at("ADAT Out 9/10")] == "ADAT Out 9/10 is off above 96 kHz");
    CHECK(info.enumBlocked[at("ADAT Out 15/16")] == "ADAT Out 15/16 is off above 96 kHz");
    CHECK(info.enumBlocked[at("ADAT Out 7/8")].empty());
    CHECK(info.enumBlocked[0].empty());  // Main
  }
  CHECK(m.find("device.spdifSource")->info.enumBlocked.back().empty());  // S/PDIF Out
  // Refused when chosen, with the reason.
  const auto why = tormix::quantum::usbWrite(m, *l, "device.phones1_src", tormix::enumValue(at("ADAT Out 9/10"), labels.size()));
  REQUIRE_FALSE(why);
  CHECK(why.error() == "ADAT Out 9/10 is off above 96 kHz");
  CHECK(tormix::quantum::usbWrite(m, *l, "device.phones1_src", tormix::enumValue(at("ADAT Out 7/8"), labels.size())));

  // The rate goes back down while connected: the value changes, and a model that follows the
  // values (a session) frees the choices again.
  a.rate = 48000;
  for (const auto& [id, v] : tormix::quantum::usbValues(d, *l, *s, a))
    if (auto* p = m.find(id)) {
      p->value = v;
      m.refreshBlockedChoices(id);
    }
  CHECK(m.find("device.phones1_src")->info.enumBlocked.empty());
}

TEST_CASE_FIXTURE(Hd8, "quantum usb model: gain or trim per input, from the status") {
  for (std::size_t ch = 0; ch < 6; ++ch) q->status[at::input(ch) + at::kTrimInput] = 1;  // as the HD 8 reports In 1-6
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  CHECK(s->inputs[0].trimInput);
  CHECK_FALSE(s->inputs[6].trimInput);
  const auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);
  auto value = [&](const char* id) {
    const auto* p = m.find(id);
    REQUIRE_MESSAGE(p != nullptr, id);
    return std::get<float>(p->value);
  };
  CHECK(value("input.1.x.preampactive") == 0.0f);  // Trim
  CHECK(value("input.6.x.preampactive") == 0.0f);
  CHECK(value("input.7.x.preampactive") == 1.0f);  // Gain
  CHECK(value("input.8.x.preampactive") == 1.0f);
  CHECK(m.find("input.9.x.preampactive") == nullptr);  // S/PDIF: no preamp
  CHECK(m.find("input.1.x.preampactive")->info.readOnly);
  CHECK(m.find("input.1.x.preampactive")->info.transient);  // not in an export
}

TEST_CASE("quantum usb model: the mixes the mixer mode doesn't feed") {
  const auto* l = findLayout(0x0210);
  REQUIRE(l != nullptr);
  auto why = [&](std::optional<std::size_t> mode, std::string_view id) {
    for (const auto& [pid, text] : tormix::quantum::usbMixBlocked(*l, mode))
      if (pid == id) return text;
    FAIL("no " << id);
    return std::string{};
  };
  // Modes by index: 0 Mixer Bypass, 1 Analog + ADAT, 2 Analog Out.
  REQUIRE(l->mixerModes.size() == 3);
  CHECK(tormix::quantum::usbMixBlocked(*l, 1).size() == l->mixes.size());
  for (std::size_t k = 0; k < l->mixes.size(); ++k) {
    const auto id = k == 0 ? std::string("mix.main.blocked") : std::format("mix.aux{}.blocked", k);
    CHECK(why(1, id).empty());
    CHECK(why(0, id).empty());  // bypass: the app says the mixer is off, for every strip
    CHECK(why(std::nullopt, id).empty());
  }
  // Analog Out: the ADAT Out mixes (5..12) only.
  CHECK(why(2, "mix.aux5.blocked") ==
        "The mixer doesn't feed it in Analog Out: Mixer mode Analog + ADAT does (its sends are kept)");
  CHECK_FALSE(why(2, "mix.aux12.blocked").empty());
  CHECK(why(2, "mix.aux4.blocked").empty());
  CHECK(why(2, "mix.aux13.blocked").empty());
  CHECK(why(2, "mix.main.blocked").empty());
}

namespace {
struct FakeAudio final : AudioSide {
  std::shared_ptr<std::atomic<unsigned>> rate;
  explicit FakeAudio(std::shared_ptr<std::atomic<unsigned>> r) : rate(std::move(r)) {}
  std::expected<AudioState, std::string> read() override {
    return AudioState{.clocks = {"Internal", "ADAT"}, .clock = 0, .clockValid = {true, true}, .rate = rate->load()};
  }
};
}  // namespace

TEST_CASE("quantum usb backend: the rate follows the audio side, and stays when audio stops") {
  using namespace tormix;
  auto q = std::make_shared<FakeQuantum>();
  auto rate = std::make_shared<std::atomic<unsigned>>(96000);
  auto b = quantum::createQuantumUsbBackend({}, [q, rate]() -> std::expected<Device, std::string> {
    auto d = fakeDevice(q);
    d.audio = std::make_unique<FakeAudio>(rate);
    return d;
  }, kFast);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(std::get<std::string>(connected->model.find("device.sampleRate")->value) == "96 kHz");

  rate->store(192000);
  auto isRate = [](const ValueChangedEvent& e) { return e.paramId == "device.sampleRate"; };
  auto changed = test::waitEvent<ValueChangedEvent>(*b, seen, isRate);
  REQUIRE(changed);
  CHECK(std::get<std::string>(changed->value) == "192 kHz");
  auto adat9 = test::waitEvent<ValueChangedEvent>(*b, seen, [](const ValueChangedEvent& e) { return e.paramId == "input.19.blocked"; });
  REQUIRE(adat9);
  CHECK(std::get<std::string>(adat9->value) == "ADAT In 9 is off above 96 kHz");

  rate->store(0);  // audio stopped: the device keeps 192 kHz
  CHECK_FALSE(test::waitEvent<ValueChangedEvent>(*b, seen, isRate, 5 * kFast.audio));
  b->stop();
}

TEST_CASE("quantum pairs: channels grouped by their names") {
  using tormix::quantum::channelGroups;
  const auto out = channelGroups(hd8Playback());
  REQUIRE(out.size() == 15);
  CHECK(out[0].name == "Main");
  CHECK(out[0].channels == std::vector<int>{0, 1});
  CHECK(out[4].name == "Output 9/10");
  CHECK(out[5].name == "Reamp 1/2");
  CHECK(out[6].name == "SPDIF Out");
  CHECK(out[14].name == "ADAT Out 15/16");
  CHECK(out[14].channels == std::vector<int>{28, 29});
  const auto in = channelGroups(hd8Capture());
  REQUIRE(in.size() == 15);
  CHECK(in[0].name == "Instrument / Mic / Line 1/2");
  CHECK(in[4].name == "Loopback 1");

  // Names that don't pair stay alone; an odd one out at the end too.
  const auto odd = channelGroups({"Main Left", "Main Right", "Talkback", "Output 3", "Output 4", "Click"});
  REQUIRE(odd.size() == 4);
  CHECK(odd[1].name == "Talkback");
  CHECK(odd[1].channels == std::vector<int>{2});
  CHECK(odd[2].name == "Output 3/4");
  CHECK(odd[3].name == "Click");
}

TEST_CASE("quantum pairs: the PipeWire config") {
  auto q = std::make_shared<FakeQuantum>();
  auto d = fakeDevice(q);
  CHECK_FALSE(tormix::quantum::pipewirePairsConfig(d));  // no sound card id
  d.audioId = "usb-Fender_Quantum_HD_8_QT1-00";
  d.product = "Quantum \"HD\" 8";
  auto c = tormix::quantum::pipewirePairsConfig(d);
  REQUIRE(c);
  auto count = [&](std::string_view what) {
    std::size_t n = 0;
    for (auto at = c->find(what); at != std::string::npos; at = c->find(what, at + 1)) ++n;
    return n;
  };
  CHECK(count("libpipewire-module-loopback") == 30);
  CHECK(count("target.object = \"alsa_output.usb-Fender_Quantum_HD_8_QT1-00.pro-output-0\"") == 15);
  CHECK(count("target.object = \"alsa_input.usb-Fender_Quantum_HD_8_QT1-00.pro-input-0\"") == 15);
  CHECK(count("media.class = \"Audio/Sink\"") == 15);
  CHECK(count("media.class = \"Audio/Source\"") == 15);
  CHECK(c->contains("audio.position = [ AUX28 AUX29 ]"));
  CHECK(c->contains("node.name = \"tormix.quantum.QT1.out.1\""));
  CHECK(c->contains("node.description = \"Quantum \\\"HD\\\" 8 Main\""));  // quotes escaped
  CHECK(count("node.passive = true") == 30);
}

TEST_CASE_FIXTURE(Hd8, "quantum usb model: an export holds the settings, names and mix, not the moment's state") {
  auto s = parseStatus(q->status, *l);
  REQUIRE(s);
  const auto m = tormix::quantum::usbDeviceModel(d, *l, *s, std::nullopt);
  const auto settings = tormix::captureSettings(m);
  for (const auto* id : {"device.mute", "device.dim", "device.mainOutVolume", "device.phones1_volume",
                         "device.phones2_volume", "input.1.autogain", "device.sampleRate", "input.27.link"})
    CHECK_MESSAGE(!settings.values.contains(id), id);
  for (const auto* id : {"device.dimLevel", "device.speakerSelectMode", "device.ledBrightness", "device.mixerMode",
                         "input.1.gain", "input.1.trim", "input.1.phantom", "input.1.link", "input.1.name",
                         "mix.main.level", "mix.main.input.27.level", "mix.aux1.input.29.level", "mix.main.input.1.pan"})
    CHECK_MESSAGE(settings.values.contains(id), id);
  CHECK(tormix::planImport(m, settings).changes.empty());
}

namespace {

// The HD 8's card as snd-usb-audio shows it (`amixer -c Q8 controls`): the clock selector and
// a validity per clock. Volumes have no dB here; writes aren't used.
struct FakeCardControls final : tormix::mixer::AlsaControls {
  std::map<std::string, std::vector<long>, std::less<>> values{{"Quantum HD 8 Clock Source", {2}},
                                                              {"Internal Validity", {1}},
                                                              {"S/PDIF Validity", {0}},
                                                              {"ADAT Validity", {1}},
                                                              {"Some Playback Switch", {1}}};
  std::vector<std::string> names() override {
    std::vector<std::string> out;
    for (const auto& [name, v] : values) out.push_back(name);
    return out;
  }
  std::expected<std::vector<long>, std::string> read(std::string_view name) override {
    const auto it = values.find(name);
    if (it == values.end()) return std::unexpected(std::format("no control \"{}\"", name));
    return it->second;
  }
  std::expected<void, std::string> write(std::string_view, long) override { return std::unexpected("read only"); }
  std::vector<std::string> items(std::string_view name) override {
    if (name == "Quantum HD 8 Clock Source") return {"Internal", "S/PDIF", "ADAT", "Wordclock"};
    return {};
  }
  std::optional<double> toDb(std::string_view, long) override { return std::nullopt; }
  std::optional<long> fromDb(std::string_view, double) override { return std::nullopt; }
};

}  // namespace

TEST_CASE("quantum usb: the clock from the sound card's controls") {
  FakeCardControls card;
  const auto st = readClock(card);
  CHECK(st.clocks == std::vector<std::string>{"Internal", "S/PDIF", "ADAT", "Wordclock"});
  CHECK(st.clock == 2);
  REQUIRE(st.clockValid.size() == 4);
  CHECK(st.clockValid[0] == true);
  CHECK(st.clockValid[1] == false);
  CHECK(st.clockValid[2] == true);
  CHECK_FALSE(st.clockValid[3].has_value());  // no Wordclock Validity
  CHECK(st.rate == 0);                         // not from the controls

  FakeCardControls none;
  none.values.erase("Quantum HD 8 Clock Source");
  const auto without = readClock(none);
  CHECK(without.clocks.empty());
  CHECK(without.clock == -1);
}

TEST_CASE("quantum usb backend: an unlinked pair's channels are on their own") {
  using namespace tormix;
  auto q = std::make_shared<FakeQuantum>();
  {
    std::lock_guard lock(q->m);
    q->mixerMeters(3);  // the mixer on
  }
  auto b = quantum::createQuantumUsbBackend({}, opener(q), kFast);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
  {
    std::lock_guard lock(q->m);  // unlinked on the device
    q->status[at::input(0) + at::kLinked] = 0;
    q->status[at::input(1) + at::kLinked] = 0;
  }
  REQUIRE(test::waitEvent<ValueChangedEvent>(*b, seen, [](const auto& e) { return e.paramId == "input.2.link"; }));
  REQUIRE(b->set("", "mix.main.input.1.level", 0.4f));
  REQUIRE(b->set("", "mix.main.input.3.level", 0.4f));
  bool partnerMoved = false;
  REQUIRE(test::waitEvent<ValueChangedEvent>(*b, seen, [&](const auto& e) {
    partnerMoved = partnerMoved || e.paramId == "mix.main.input.2.level";
    return e.paramId == "mix.main.input.3.level";
  }));
  CHECK_FALSE(partnerMoved);
  b->stop();
}

TEST_CASE("quantum usb backend: a sound card that comes later brings the clock and the rate") {
  using namespace tormix;
  struct Card final : quantum::usb::AudioSide {
    std::expected<AudioState, std::string> read() override { return AudioState{.rate = 48000}; }
  };
  auto q = std::make_shared<FakeQuantum>();
  auto there = std::make_shared<std::atomic<bool>>(false);
  auto open = [first = opener(q), there]() {
    auto d = first();
    if (!d) return d;
    d->audio = *there ? std::make_unique<Card>() : nullptr;
    d->findAudio = [there]() -> std::unique_ptr<quantum::usb::AudioSide> {
      return *there ? std::make_unique<Card>() : nullptr;
    };
    return d;
  };
  auto timings = kFast;
  timings.audio = std::chrono::milliseconds(5);
  auto b = quantum::createQuantumUsbBackend({}, open, timings);
  std::vector<BackendEvent> seen;
  REQUIRE(b->start());
  auto connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(connected->model.find("device.sampleRate") == nullptr);
  *there = true;
  connected = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(connected);
  CHECK(connected->model.find("device.sampleRate") != nullptr);
  b->stop();
}
