#include <doctest/doctest.h>

#include <algorithm>
#include <span>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/midi/sysex.hpp"

using namespace tormix::midi;

TEST_CASE("midi message types and fields") {
  const auto on = Message::noteOn(1, 60, 100);
  CHECK(on.bytes == std::vector<std::uint8_t>{0x90, 60, 100});
  CHECK(on.type() == Type::NoteOn);
  CHECK(on.isNote());
  CHECK(on.channel() == 1);
  CHECK(on.note() == 60);
  CHECK(on.velocity() == 100);

  // Note On with velocity 0 is a Note Off.
  const Message zero{0x93, 64, 0};
  CHECK(zero.type() == Type::NoteOff);
  CHECK(zero.channel() == 4);

  CHECK(Message::noteOff(16, 1).bytes == std::vector<std::uint8_t>{0x8F, 1, 0});
  CHECK(Message::cc(2, 7, 200).bytes == std::vector<std::uint8_t>{0xB1, 7, 127});  // value clamped
  CHECK(Message::programChange(10, 5).bytes == std::vector<std::uint8_t>{0xC9, 5});

  CHECK(Message::pitchBend(1, 0).bytes == std::vector<std::uint8_t>{0xE0, 0x00, 0x40});
  CHECK(Message::pitchBend(1, -8192).pitchBend() == -8192);
  CHECK(Message::pitchBend(1, 8191).pitchBend() == 8191);
  CHECK(Message::pitchBend(1, 99999).pitchBend() == 8191);

  const Message clock{0xF8};
  CHECK(clock.type() == Type::Clock);
  CHECK(clock.isRealtime());
  CHECK(clock.channel() == 0);
  CHECK(Message{0xF0, 0x41, 0x10, 0xF7}.type() == Type::SysEx);
  CHECK(Message{0x40}.type() == Type::Invalid);
  CHECK(Message{}.type() == Type::Invalid);
}

TEST_CASE("midi message channel remap") {
  auto m = Message::cc(1, 64, 127);
  m.setChannel(12);
  CHECK(m.channel() == 12);
  CHECK(m.controller() == 64);
  Message clock{0xF8};
  clock.setChannel(5);  // system messages have no channel
  CHECK(clock.status() == 0xF8);
}

TEST_CASE("midi note and controller names") {
  CHECK(noteName(60) == "C4");
  CHECK(noteName(0) == "C-1");
  CHECK(noteName(61) == "C#4");
  CHECK(noteName(127) == "G9");
  CHECK(noteName(128) == "?");
  CHECK(controllerName(7) == "Volume");
  CHECK(controllerName(64) == "Sustain");
  CHECK(controllerName(3).empty());
}

TEST_CASE("midi message describe") {
  CHECK(Message::noteOn(1, 60, 100).describe() == "ch  1  Note On    C4   ( 60)  vel 100");
  CHECK(Message::cc(10, 64, 127).describe() == "ch 10  CC          64 = 127  Sustain");
  CHECK(Message::programChange(1, 0).describe() == "ch  1  Program    1 (sent as 0)");
  CHECK(Message{0xF0, 0x41, 0xF7}.describe() == "       SysEx      3 bytes: F0 41 F7");
}

TEST_CASE("midi port labels") {
  CHECK(PortRef{"Integra-7", 0}.label() == "Integra-7");
  CHECK(PortRef{"Keystation", 1}.label() == "Keystation #2");
  CHECK(PortRef{"A", 0} < PortRef{"A", 1});
}

TEST_CASE("stream decoder: clock inside a SysEx comes out on its own - a cut-off SysEx doesn't swallow notes") {
  StreamDecoder d;
  std::vector<Message> got;
  auto feed = [&](std::vector<std::uint8_t> b) { d.feed(b, 0, [&](Message&& m) { got.push_back(std::move(m)); }); };
  feed({0xF0, 0x41, 0x10, 0xF8, 0x00});  // a dump with a clock inside, split over packets
  feed({0x64, 0xF8, 0x12, 0xF7});
  REQUIRE(got.size() == 3);
  CHECK(got[0] == Message{0xF8});
  CHECK(got[1] == Message{0xF8});
  CHECK(got[2] == Message{0xF0, 0x41, 0x10, 0x00, 0x64, 0x12, 0xF7});
  got.clear();
  feed({0xF0, 0x41, 0x10});  // never ends (a device froze)
  feed({0x90, 60, 100});     // a note: plays, the SysEx is dropped
  feed({62, 90});            // running status, next packet
  REQUIRE(got.size() == 2);
  CHECK(got[0] == Message::noteOn(1, 60, 100));
  CHECK(got[1] == Message::noteOn(1, 62, 90));
  CHECK(d.droppedSysEx() == 1);
  got.clear();
  feed({0xF2, 0x10, 0x20, 0xC1, 5, 0xFE});  // song position, program change; sensing filtered
  REQUIRE(got.size() == 2);
  CHECK(got[0] == Message{0xF2, 0x10, 0x20});
  CHECK(got[1] == Message::programChange(2, 5));
}

TEST_CASE("sysex split: realtime bytes inside a message are left out") {
  const std::vector<std::uint8_t> bytes{0xF0, 0x41, 0xF8, 0x10, 0xF7};
  const auto m = sysex::split(bytes);
  REQUIRE(m);
  REQUIRE(m->size() == 1);
  CHECK((*m)[0] == Message{0xF0, 0x41, 0x10, 0xF7});
}

TEST_CASE("stream decoder: every realtime byte inside a SysEx comes out on its own or is filtered - the SysEx stays whole") {
  const std::vector<std::uint8_t> dump{0xF0, 0x41, 0xFA, 0x10, 0xFE, 0x42, 0xFB, 0xF9, 0x12, 0xFC, 0xFD, 0x00, 0xFF, 0x7F, 0xF8, 0xF7};
  const Message whole{0xF0, 0x41, 0x10, 0x42, 0x12, 0x00, 0x7F, 0xF7};
  SUBCASE("default filter: clock, start/continue/stop and reset pass, active sensing and the undefined F9/FD don't") {
    StreamDecoder d;
    std::vector<Message> got;
    d.feed(dump, 7, [&](Message&& m) { got.push_back(std::move(m)); });
    REQUIRE(got.size() == 6);
    CHECK(got[0] == Message{0xFA});
    CHECK(got[1] == Message{0xFB});
    CHECK(got[2] == Message{0xFC});
    CHECK(got[3] == Message{0xFF});
    CHECK(got[4] == Message{0xF8});
    CHECK(got[5] == whole);
    CHECK(got[5].time == 7);
    CHECK(d.droppedSysEx() == 0);
  }
  SUBCASE("byte by byte, clock filtered out and active sensing let through") {
    StreamDecoder d(StreamFilter{.sysex = true, .clock = false, .activeSensing = true});
    std::vector<Message> got;
    for (const auto b : dump) d.feed(std::span(&b, 1), 0, [&](Message&& m) { got.push_back(std::move(m)); });
    REQUIRE(got.size() == 3);
    CHECK(got[0] == Message{0xFE});
    CHECK(got[1] == Message{0xFF});
    CHECK(got[2] == whole);
  }
  SUBCASE("SysEx filtered: only the realtime bytes come out") {
    StreamDecoder d(StreamFilter{.sysex = false, .clock = true, .activeSensing = false});
    std::vector<Message> got;
    d.feed(dump, 0, [&](Message&& m) { got.push_back(std::move(m)); });
    CHECK(got.size() == 5);
    CHECK(std::ranges::none_of(got, [](const Message& m) { return m.type() == Type::SysEx; }));
  }
}

TEST_CASE("stream decoder: realtime bytes inside a channel message and between running-status ones change nothing") {
  StreamDecoder d;
  std::vector<Message> got;
  auto feed = [&](std::vector<std::uint8_t> b) { d.feed(b, 0, [&](Message&& m) { got.push_back(std::move(m)); }); };
  feed({0x90, 0xF8, 60, 0xF8, 100, 0xF8, 62, 0xFA});
  feed({90, 0xB0, 0xF8, 64, 0xFC, 127, 0xF8});
  REQUIRE(got.size() == 10);
  CHECK(got[0] == Message{0xF8});
  CHECK(got[1] == Message{0xF8});
  CHECK(got[2] == Message::noteOn(1, 60, 100));
  CHECK(got[3] == Message{0xF8});
  CHECK(got[4] == Message{0xFA});
  CHECK(got[5] == Message::noteOn(1, 62, 90));  // running status across the realtime byte and the packets
  CHECK(got[6] == Message{0xF8});
  CHECK(got[7] == Message{0xFC});
  CHECK(got[8] == Message::cc(1, 64, 127));
  CHECK(got[9] == Message{0xF8});
  got.clear();
  feed({64, 0});  // the controller's running status survived the realtime bytes too
  REQUIRE(got.size() == 1);
  CHECK(got[0] == Message::cc(1, 64, 0));
}

TEST_CASE("sysex split: realtime bytes between and inside several messages are left out") {
  const std::vector<std::uint8_t> bytes{0xF8, 0xF0, 0x41, 0xFE, 0x10, 0xF7, 0xFA, 0xF8, 0xF0, 0xFC, 0x43, 0xFF, 0xF7, 0xF8};
  const auto m = sysex::split(bytes);
  REQUIRE(m);
  REQUIRE(m->size() == 2);
  CHECK((*m)[0] == Message{0xF0, 0x41, 0x10, 0xF7});
  CHECK((*m)[1] == Message{0xF0, 0x43, 0xF7});
  CHECK(sysex::join(*m) == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0xF7, 0xF0, 0x43, 0xF7});
  // A status byte that isn't realtime still breaks one.
  CHECK_FALSE(sysex::split(std::vector<std::uint8_t>{0xF0, 0x41, 0xF2, 0xF7}));
}
