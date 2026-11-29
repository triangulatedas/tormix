#include <doctest/doctest.h>

#include <algorithm>

#include "oqm/surface/mackie.hpp"
#include "oqm/surface/xtouch.hpp"

using namespace oqm;
using namespace oqm::surface;
namespace note = mackie::note;
using midi::Message;

namespace {

SurfaceSnapshot inputs(int n) {
  SurfaceSnapshot s;
  s.page = SurfacePage::Inputs;
  for (int i = 1; i <= n; ++i) {
    SurfaceStrip st;
    st.id = std::to_string(i);
    st.name = "Ch " + std::to_string(i);
    st.value = "0.0 dB";
    st.color = 0xFF0000;
    st.fader = 0.5f;
    s.strips.push_back(std::move(st));
  }
  s.master = 0.75f;
  return s;
}

bool contains(const std::vector<Message>& v, const Message& m) { return std::ranges::find(v, m) != v.end(); }

}  // namespace

TEST_CASE("mackie: decode what the unit sends (captured numbers)") {
  using K = mackie::Event::Kind;
  CHECK(mackie::decode(Message::noteOn(1, 16, 127)) == mackie::Event{K::Button, 16, true});
  CHECK(mackie::decode(Message::noteOff(1, 16)) == mackie::Event{K::Button, 16, false});
  CHECK(mackie::decode(Message::noteOn(1, 104, 127)) == mackie::Event{K::Touch, 0, true});
  CHECK(mackie::decode(Message::noteOn(1, 112, 127)) == mackie::Event{K::Touch, mackie::kMaster, true});
  const auto top = mackie::decode(Message::pitchBend(1, 8188));
  REQUIRE(top);
  CHECK(top->kind == K::Fader);
  CHECK(top->value == doctest::Approx(1.0f));
  CHECK(mackie::decode(Message::pitchBend(9, -8192))->index == mackie::kMaster);
  CHECK(mackie::decode(Message::cc(1, 16, 3))->delta == 3);    // encoder 1 right
  CHECK(mackie::decode(Message::cc(1, 23, 66))->delta == -2);  // encoder 8 left
  CHECK(mackie::decode(Message::cc(1, 60, 65))->kind == K::Jog);
}

TEST_CASE("mackie: feedback messages") {
  CHECK(mackie::fader(0, 0.0f) == Message::pitchBend(1, -8192));
  CHECK(mackie::fader(mackie::kMaster, 1.0f) == Message::pitchBend(9, 8188));
  CHECK(mackie::led(note::Mute + 2, true) == Message::noteOn(1, 18, 127));
  const auto s = mackie::scribble(1, true, "Piano");
  REQUIRE(s.bytes.size() == 15);
  CHECK(s.bytes[5] == 0x12);
  CHECK(s.bytes[6] == 56 + 7);  // bottom line, strip 2
  CHECK(s.bytes[7] == 'P');
  CHECK(s.bytes[13] == ' ');
  CHECK(mackie::nearestColor(0xFF2A94) == mackie::Color::Magenta);
  CHECK(mackie::nearestColor(0x3FA9F5) == mackie::Color::Cyan);
  CHECK(mackie::nearestColor(0x7AC943) == mackie::Color::Green);
  CHECK(mackie::nearestColor(0x400000) == mackie::Color::Red);  // dark red is still red
}

TEST_CASE("xtouch: first update sends everything, then only changes") {
  XTouch x;
  x.setAppPage(SurfacePage::Inputs);
  auto first = x.update(inputs(10));
  CHECK(contains(first, mackie::fader(0, 0.5f)));
  CHECK(contains(first, mackie::fader(mackie::kMaster, 0.75f)));
  CHECK(contains(first, mackie::scribble(0, false, "Ch 1")));
  CHECK(contains(first, mackie::led(note::Inputs, true)));
  CHECK(x.update(inputs(10)).empty());

  auto s = inputs(10);
  s.strips[1].mute = true;
  s.strips[2].fader = 0.25f;
  const auto changes = x.update(s);
  CHECK(changes.size() == 2);
  CHECK(contains(changes, mackie::led(note::Mute + 1, true)));
  CHECK(contains(changes, mackie::fader(2, 0.25f)));

  x.reset();  // unit reconnected
  CHECK(x.update(s).size() > 20);
}

TEST_CASE("xtouch: faders, buttons and banking act on the right strip") {
  XTouch x;
  x.update(inputs(10));
  using A = SurfaceAction::Kind;
  auto acts = x.handle(Message::pitchBend(3, 0));  // fader 3
  REQUIRE(acts.size() == 1);
  CHECK(acts[0].kind == A::Fader);
  CHECK(acts[0].strip == "3");
  CHECK(x.handle(Message::noteOn(1, note::Mute + 7, 127))[0].strip == "8");
  CHECK(x.handle(Message::noteOff(1, note::Mute + 7)).empty());  // release does nothing

  // Bank right by 8: only 10 strips, so it stops at 2 (strips 3..10 shown).
  x.handle(Message::noteOn(1, note::BankRight, 127));
  CHECK(x.bankStart() == 2);
  CHECK(x.shownCount() == 8);
  CHECK(x.handle(Message::noteOn(1, note::Solo, 127))[0].strip == "3");
  x.handle(Message::noteOn(1, note::ChannelLeft, 127));
  CHECK(x.bankStart() == 1);
  // A position past the last strip does nothing.
  x.handle(Message::noteOn(1, note::BankLeft, 127));
  x.update(inputs(3));
  CHECK(x.handle(Message::noteOn(1, note::Mute + 5, 127)).empty());
}

TEST_CASE("xtouch: a touched fader isn't moved by the app; release puts it back") {
  XTouch x;
  x.setTime(0.0);
  x.update(inputs(8));
  auto acts = x.handle(Message::noteOn(1, note::FaderTouch, 127));
  REQUIRE(acts.size() == 1);
  CHECK(acts[0].kind == SurfaceAction::Kind::FaderTouch);
  auto s = inputs(8);
  s.strips[0].fader = 0.9f;
  CHECK(x.update(s).empty());  // hand on fader 1: no motor
  x.handle(Message::noteOff(1, note::FaderTouch));
  CHECK(x.update(s).empty());  // just released: wait a moment (touch can flicker off mid-move)
  x.setTime(1.0);
  CHECK(contains(x.update(s), mackie::fader(0, 0.9f)));
}

TEST_CASE("xtouch: a fader moved without touch isn't fought; its position is sent once it is still") {
  XTouch x;
  x.setTime(0.0);
  x.update(inputs(8));
  // Fader 5 moves; no touch message ever comes (its sensor doesn't see the hand). Sending
  // anything while it moves makes the motor drag, so nothing goes out.
  auto s = inputs(8);
  int pb = 0;
  for (int step = 0; step < 5; ++step) {
    x.setTime(0.02 * step);
    pb = -800 * step;
    REQUIRE(x.handle(Message::pitchBend(5, pb)).size() == 1);
    s.strips[4].fader = static_cast<float>(pb + 8192) / 16380.0f + 0.002f;  // the app rounds a little
    CHECK(x.update(s).empty());
  }
  // Still for a moment: the unit is told exactly where the hand left it, once.
  x.setTime(1.0);
  CHECK(x.update(s) == std::vector{Message::pitchBend(5, pb)});
  CHECK(x.update(s).empty());
  // The app moves it later (desktop fader): now the motor follows.
  s.strips[4].fader = 0.8f;
  CHECK(contains(x.update(s), mackie::fader(4, 0.8f)));
}

TEST_CASE("xtouch: when a touch ends, the unit is told where the hand left the fader") {
  XTouch x;
  x.setTime(0.0);
  x.update(inputs(8));
  x.handle(Message::noteOn(1, note::FaderTouch, 127));
  x.handle(Message::pitchBend(1, -2000));
  CHECK(x.update(inputs(8)).empty());  // touched: nothing while it moves
  x.handle(Message::noteOff(1, note::FaderTouch));
  // Without this the unit's motor would drive it back to the last position it was sent.
  CHECK(x.update(inputs(8)) == std::vector{Message::pitchBend(1, -2000)});
}

TEST_CASE("xtouch: pages, follow the app, commands") {
  XTouch x;
  x.setAppPage(SurfacePage::Inputs);
  CHECK(x.followsApp());
  x.handle(Message::noteOn(1, note::MidiTracks, 127));
  CHECK(x.page() == SurfacePage::MidiTracks);
  CHECK_FALSE(x.followsApp());
  // A snapshot of another page shows nothing (no wrong strips while the app catches up).
  x.update(inputs(8));
  CHECK(x.shownCount() == 0);
  CHECK(x.handle(Message::pitchBend(1, 0)).empty());
  x.handle(Message::noteOn(1, note::GlobalView, 127));
  CHECK(x.page() == SurfacePage::Inputs);

  auto flip = x.handle(Message::noteOn(1, note::Flip, 127));
  REQUIRE(flip.size() == 1);
  CHECK(flip[0].command == Command::ToggleMainAux);
  CHECK(x.handle(Message::noteOn(1, note::Stop, 127))[0].command == Command::MidiPanic);
}

TEST_CASE("xtouch: encoder modes, rings, turns and pushes") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(8);
  s.strips[0].knob = 0.5f;
  s.strips[0].knobCentred = true;
  s.strips[0].knobText = "C";
  auto first = x.update(s);
  CHECK(contains(first, mackie::led(note::AssignPan, true)));   // pan is the default mode
  CHECK(contains(first, mackie::ring(0, 0.5f, true)));
  CHECK(contains(first, mackie::ringOff(1)));                    // strip 2 has nothing in this mode
  CHECK(contains(first, mackie::scribble(0, true, "C")));       // bottom line: the encoder's value
  CHECK(contains(first, mackie::scribble(1, true, "0.0 dB")));  // no knob: the level

  auto turn = x.handle(Message::cc(1, 16, 66));  // encoder 1, two steps left
  REQUIRE(turn.size() == 1);
  CHECK(turn[0].kind == SurfaceAction::Kind::Encoder);
  CHECK(turn[0].strip == "1");
  CHECK(turn[0].delta == -2);
  CHECK(turn[0].mode == EncoderMode::Pan);

  x.handle(Message::noteOn(1, note::AssignInst, 127));
  CHECK(x.encoderMode() == EncoderMode::Inst);
  const auto leds = x.update(s);
  CHECK(contains(leds, mackie::led(note::AssignInst, true)));
  CHECK(contains(leds, mackie::led(note::AssignPan, false)));
  auto push = x.handle(Message::noteOn(1, note::EncoderPush + 2, 127));
  REQUIRE(push.size() == 1);
  CHECK(push[0].kind == SurfaceAction::Kind::EncoderPush);
  CHECK(push[0].strip == "3");
  CHECK(push[0].mode == EncoderMode::Inst);

  // Moving a fader shows its level on the bottom line for a moment.
  x.handle(Message::pitchBend(1, 0));
  CHECK(contains(x.update(s), mackie::scribble(0, true, "0.0 dB")));
  x.setTime(2.0);
  CHECK(contains(x.update(s), mackie::scribble(0, true, "C")));
}
