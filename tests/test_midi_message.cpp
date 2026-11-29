#include <doctest/doctest.h>

#include "tormix/midi/message.hpp"
#include "tormix/midi/ports.hpp"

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
