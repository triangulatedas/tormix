#include <doctest/doctest.h>

#include <algorithm>
#include <format>

#include "tormix/surface/mackie.hpp"
#include "tormix/surface/xtouch.hpp"
#include "tormix/surface/help.hpp"

using namespace tormix;
using namespace tormix::surface;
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

  // Bank right by 8: the next page, strips 9-10 (the rest of the unit empty).
  x.handle(Message::noteOn(1, note::BankRight, 127));
  CHECK(x.bankStart() == 8);
  CHECK(x.shownCount() == 2);
  CHECK(x.handle(Message::noteOn(1, note::Solo, 127))[0].strip == "9");
  CHECK(x.handle(Message::noteOn(1, note::Solo + 3, 127)).empty());  // nothing there
  x.handle(Message::noteOn(1, note::ChannelLeft, 127));
  CHECK(x.bankStart() == 7);
  // A position past the last strip does nothing.
  x.handle(Message::noteOn(1, note::BankLeft, 127));
  x.update(inputs(3));
  CHECK(x.handle(Message::noteOn(1, note::Mute + 5, 127)).empty());
}

TEST_CASE("xtouch: letting go of a fader is its strip's, also after the bank changed") {
  XTouch x;
  x.setTime(0.0);
  x.update(inputs(16));
  auto acts = x.handle(Message::noteOn(1, note::FaderTouch, 127));
  REQUIRE(acts.size() == 1);
  CHECK(acts[0].strip == "1");
  x.handle(Message::noteOn(1, note::BankRight, 127));
  REQUIRE(x.bankStart() == 8);
  acts = x.handle(Message::noteOff(1, note::FaderTouch));
  REQUIRE(acts.size() == 1);
  CHECK(acts[0].kind == SurfaceAction::Kind::FaderRelease);
  CHECK(acts[0].strip == "1");
}

TEST_CASE("xtouch: a touched fader isn't moved by the app - release puts it back") {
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

TEST_CASE("xtouch: a fader moved without touch isn't fought - its position is sent once it is still") {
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
  CHECK(x.page() == SurfacePage::Inputs);
  // The view buttons switch the app's view; the faders follow the app.
  const auto shows = [&](int button) {
    const auto a = x.handle(Message::noteOn(1, button, 127));
    return a.size() == 1 && a[0].kind == SurfaceAction::Kind::Command ? a[0].command : Command::ToggleView;
  };
  CHECK(shows(note::MidiTracks) == Command::ShowMidi);
  CHECK(shows(note::Inputs) == Command::ShowMixer);
  CHECK(shows(note::Aux) == Command::ShowAux);
  CHECK(shows(note::AudioTracks) == Command::ShowRecorder);
  x.setAppPage(SurfacePage::MidiTracks);
  CHECK(x.page() == SurfacePage::MidiTracks);
  // A snapshot of another page shows nothing (no wrong strips while the app catches up).
  x.update(inputs(8));
  CHECK(x.shownCount() == 0);
  CHECK(x.handle(Message::pitchBend(1, 0)).empty());
  x.setAppPage(SurfacePage::Inputs);
  CHECK(x.page() == SurfacePage::Inputs);
  // Their lights: the app's view.
  auto s = inputs(8);
  s.view = SurfaceSnapshot::View::Aux;
  auto lit = x.update(s);
  CHECK(contains(lit, mackie::led(note::Aux, true)));
  CHECK(contains(lit, mackie::led(note::Inputs, false)));
  s.view = SurfaceSnapshot::View::Recorder;
  lit = x.update(s);
  CHECK(contains(lit, mackie::led(note::AudioTracks, true)));
  CHECK(contains(lit, mackie::led(note::Aux, false)));

  // FLIP: the mixer's faders only.
  CHECK(x.handle(Message::noteOn(1, note::Flip, 127)).empty());
  s.view = SurfaceSnapshot::View::Mixer;
  (void)x.update(s);
  auto flip = x.handle(Message::noteOn(1, note::Flip, 127));
  REQUIRE(flip.size() == 1);
  CHECK(flip[0].command == Command::ToggleMainAux);
  CHECK(x.handle(Message::noteOn(1, note::Stop, 127))[0].command == Command::TransportStop);
  x.handle(Message::noteOn(1, note::Shift, 127));
  CHECK(x.handle(Message::noteOn(1, note::Stop, 127))[0].command == Command::MidiPanic);  // Shift+STOP: panic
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

TEST_CASE("xtouch master section: performances, scenes, jog, save, display") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(4);
  s.performances = {"Ballad", "Jazz trio", "Rock"};
  s.currentPerformance = 1;
  s.view = SurfaceSnapshot::View::Midi;
  s.fLit = {true, true, true};
  s.fCurrent[1] = true;  // F2: the current performance, lit
  auto first = x.update(s);
  CHECK(contains(first, mackie::led(note::F1 + 1, true)));
  CHECK(contains(first, mackie::led(note::Save, false)));
  using A = SurfaceAction::Kind;

  // The MIDI view: F1-F8 are the performances, in setlist order.
  auto f3 = x.handle(Message::noteOn(1, note::F1 + 2, 127));
  REQUIRE(f3.size() == 1);
  CHECK(f3[0].kind == A::RecallPerformance);
  CHECK(f3[0].delta == 2);
  CHECK(x.handle(Message::noteOn(1, note::F1 + 5, 127)).empty());  // no performance 6

  // The mixer: the mixer's scenes.
  s.view = SurfaceSnapshot::View::Mixer;
  x.update(s);
  auto scene = x.handle(Message::noteOn(1, note::F1, 127));
  REQUIRE(scene.size() == 1);
  CHECK(scene[0].kind == A::RecallScene);
  CHECK(scene[0].delta == 0);

  // The recorder: F1-F8 do nothing (the sound slots are a KeyLab's select buttons).
  s.view = SurfaceSnapshot::View::Recorder;
  x.update(s);
  CHECK(x.handle(Message::noteOn(1, note::F1 + 3, 127)).empty());
  x.handle(Message::noteOn(1, note::Shift, 127));
  CHECK(x.handle(Message::noteOn(1, note::F1 + 3, 127)).empty());
  x.handle(Message::noteOff(1, note::Shift));
  x.handle(Message::noteOn(1, note::Select + 1, 127));  // a long press: no slot mode on the X-Touch
  x.setTime(60.0);
  x.update(s);
  CHECK_FALSE(x.selectsAreSlots());
  x.handle(Message::noteOff(1, note::Select + 1));
  s.view = SurfaceSnapshot::View::Midi;
  x.update(s);
  // In the MIDI view SHIFT + F loads nothing (it would replace the tracks by mistake).
  x.handle(Message::noteOn(1, note::Shift, 127));
  CHECK(x.handle(Message::noteOn(1, note::F1, 127)).empty());
  x.handle(Message::noteOff(1, note::Shift));

  // << and >> wind the tape; with Shift they step through the performances.
  CHECK(x.handle(Message::noteOn(1, note::Rewind, 127))[0].command == Command::TransportRewind);
  x.handle(Message::noteOn(1, note::Shift, 127));
  CHECK(x.handle(Message::noteOn(1, note::Rewind, 127))[0].delta == 0);
  CHECK(x.handle(Message::noteOn(1, note::Forward, 127))[0].delta == 2);
  x.handle(Message::noteOff(1, note::Shift));
  // They repeat while held: letting go says so. With OPTION: marker to marker.
  const auto letGo = x.handle(Message::noteOff(1, note::Rewind));
  REQUIRE(letGo.size() == 1);
  CHECK(letGo[0].kind == SurfaceAction::Kind::WindRelease);
  x.handle(Message::noteOn(1, note::Option, 127));
  CHECK(x.handle(Message::noteOn(1, note::Rewind, 127))[0].command == Command::TransportPrevMarker);
  CHECK(x.handle(Message::noteOn(1, note::Forward, 127))[0].command == Command::TransportNextMarker);
  x.handle(Message::noteOff(1, note::Option));
  x.handle(Message::noteOff(1, note::Forward));

  // Jog browses (display shows it), ENTER recalls, CANCEL forgets.
  x.handle(Message::cc(1, 60, 1));
  CHECK(contains(x.update(s), Message::cc(1, 74, mackie::segmentChar('3', true))));  // "03." while browsing
  auto enter = x.handle(Message::noteOn(1, note::Enter, 127));
  REQUIRE(enter.size() == 1);
  CHECK(enter[0].delta == 2);
  x.handle(Message::cc(1, 60, 65));
  x.handle(Message::noteOn(1, note::Cancel, 127));
  CHECK(x.handle(Message::noteOn(1, note::Enter, 127)).empty());

  // SAVE: lit when the view has changes to save; pressing it asks the app to save what the
  // view shows (the scene, the performance, the reel). WRITE is free.
  s.saveLit = true;
  CHECK(contains(x.update(s), mackie::led(note::Save, true)));
  auto save = x.handle(Message::noteOn(1, note::Save, 127));
  REQUIRE(save.size() == 1);
  CHECK(save[0].command == Command::Save);
  CHECK(x.handle(Message::noteOn(1, note::Write, 127)).empty());
  s.saveLit = false;
  CHECK(contains(x.update(s), mackie::led(note::Save, false)));

  // NAME/VALUE: the bottom line shows the strip's detail.
  s.strips[0].detail = "In 1";
  x.handle(Message::noteOn(1, note::NameValue, 127));
  CHECK(contains(x.update(s), mackie::scribble(0, true, "In 1")));
}

TEST_CASE("mackie: 7-segment characters") {
  CHECK(mackie::segmentChar('0') == 0x30);
  CHECK(mackie::segmentChar('A') == 0x01);
  CHECK(mackie::segmentChar('z') == 0x1A);
  CHECK(mackie::segmentChar(' ') == 0x20);
  CHECK(mackie::segmentChar('2', true) == 0x72);
  const auto tc = mackie::timecodeDisplay("JAZZ");
  REQUIRE(tc.size() == 10);
  CHECK(tc[0] == Message::cc(1, 73, 0x0A));  // J, leftmost
  CHECK(tc[9] == Message::cc(1, 64, 0x20));  // blank, rightmost

  // A '.' lights the dot of the character before it: "0.2.1" takes three digits.
  const auto v = mackie::timecodeDisplay("TOR  0.2.1");
  CHECK(v[0] == Message::cc(1, 73, mackie::segmentChar('T')));
  CHECK(v[5] == Message::cc(1, 68, mackie::segmentChar('0', true)));
  CHECK(v[6] == Message::cc(1, 67, mackie::segmentChar('2', true)));
  CHECK(v[7] == Message::cc(1, 66, mackie::segmentChar('1')));
  CHECK(v[8] == Message::cc(1, 65, 0x20));
}

TEST_CASE("xtouch: a greeting on the 7-segment display after connecting") {
  XTouch x;
  x.setGreeting("TOR  0.2.1");
  x.setTime(100.0);
  x.reset();
  SurfaceSnapshot s;
  s.performances = {"Jazz"};
  s.currentPerformance = 0;
  auto first = x.update(s);
  CHECK(contains(first, Message::cc(1, 73, mackie::segmentChar('T'))));
  CHECK(contains(first, Message::cc(1, 68, mackie::segmentChar('0', true))));
  CHECK(contains(first, Message::cc(1, 75, 0x20)));  // assignment display blank
  // Still greeting a moment later; then the performance (number and name).
  x.setTime(102.0);
  CHECK_FALSE(contains(x.update(s), Message::cc(1, 75, mackie::segmentChar('0'))));
  x.setTime(103.5);
  auto after = x.update(s);
  CHECK(contains(after, Message::cc(1, 75, mackie::segmentChar('0'))));  // "01"
  CHECK(contains(after, Message::cc(1, 74, mackie::segmentChar('1'))));
  CHECK(contains(after, Message::cc(1, 73, mackie::segmentChar('J'))));
}

TEST_CASE("surface models: a plain Mackie Control unit gets no X-Touch extras") {
  SurfaceSnapshot s;
  s.strips.push_back({.id = "1", .name = "Kick", .value = "0.0", .color = 0xFF0000, .fader = 0.5f});
  s.performances = {"Song"};
  s.currentPerformance = 0;
  auto has = [](const std::vector<midi::Message>& out, auto pred) { return std::ranges::any_of(out, pred); };
  auto colour = [](const midi::Message& m) { return m.bytes.size() > 6 && m.bytes[0] == 0xF0 && m.bytes[5] == 0x72; };
  auto segment = [](const midi::Message& m) { return m.bytes.size() == 3 && (m.bytes[0] & 0xF0) == 0xB0 && m.bytes[1] >= 0x40 && m.bytes[1] <= 0x4B; };
  auto text = [](const midi::Message& m) { return m.bytes.size() > 6 && m.bytes[0] == 0xF0 && m.bytes[5] == 0x12; };

  XTouch x;  // the X-Touch: everything
  auto out = x.update(s);
  CHECK(has(out, colour));
  CHECK(has(out, segment));
  CHECK(has(out, text));

  XTouch mcu;
  mcu.setModel(*surfaceModel("mackie"));
  out = mcu.update(s);
  CHECK_FALSE(has(out, colour));
  CHECK(has(out, segment));
  CHECK(has(out, text));

  XTouch keylab;
  keylab.setModel(*surfaceModel("keylab-mk2"));
  out = keylab.update(s);
  CHECK_FALSE(has(out, colour));
  CHECK_FALSE(has(out, segment));
  CHECK(surfaceModel("nothing") == nullptr);
}

TEST_CASE("surface models: the KeyLab mkII in Cubase mode") {
  SurfaceSnapshot s;
  s.strips.push_back({.id = "1", .name = "Kick", .value = "0.0", .color = 0xFF0000, .fader = 0.5f});
  s.performances = {"Song A", "Song B"};
  s.currentPerformance = 1;
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  auto out = k.update(s);
  CHECK(std::ranges::none_of(out, [](const midi::Message& m) { return (m.bytes[0] & 0xF0) == 0xE0; }));  // no motors
  CHECK(std::ranges::none_of(out, [](const midi::Message& m) { return m.bytes[0] == 0xB0 && m.bytes[1] >= 0x30 && m.bytes[1] <= 0x37; }));  // no rings
  auto note = [](int n) { return midi::Message{{0x90, static_cast<std::uint8_t>(n), 0x7F}}; };
  CHECK(k.handle(note(mackie::note::FaderTouch)).empty());  // its touch notes mean nothing
  auto save = k.handle(note(54));                           // Save, sent as F1
  REQUIRE(save.size() == 1);
  CHECK(save[0].kind == SurfaceAction::Kind::Command);
  auto metro = k.handle(note(55));  // Metro: the click, not "recall performance 2"
  REQUIRE(metro.size() == 1);
  CHECK(metro[0].command == Command::TransportClick);
  // Lights: performance 2 is current, but 55 is Metro (lit only with the click on); unsaved
  // changes light Save (54).
  CHECK(std::ranges::none_of(out, [](const midi::Message& m) { return m.bytes[0] == 0x90 && m.bytes[1] == 55 && m.bytes[2] != 0; }));
  s.performanceModified = true;
  s.saveLit = true;
  out = k.update(s);
  CHECK(std::ranges::any_of(out, [](const midi::Message& m) { return m.bytes[0] == 0x90 && m.bytes[1] == 54 && m.bytes[2] != 0; }));
  s.transport.click = true;
  out = k.update(s);
  CHECK(std::ranges::any_of(out, [](const midi::Message& m) { return m.bytes[0] == 0x90 && m.bytes[1] == 55 && m.bytes[2] != 0; }));
  auto next = k.handle(note(mackie::note::ChannelRight));
  REQUIRE(next.size() == 1);
  CHECK(next[0].command == Command::TrackNext);
  auto fader = k.handle(midi::Message{{0xE0, 0x00, 0x40}});
  REQUIRE(fader.size() == 1);
  CHECK(fader[0].kind == SurfaceAction::Kind::Fader);
}

TEST_CASE("keylab: the display says the recorder's jog mode when its push switches it, and while off the playhead") {
  SurfaceSnapshot s;
  s.performances = {"Song A"};
  s.currentPerformance = 0;
  s.transport.jogMovesTape = true;
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  auto lcd = [](const std::vector<midi::Message>& out) {
    std::string text;
    for (const auto& m : out)
      if (m.bytes.size() > 10 && m.bytes[0] == 0xF0 && m.bytes[3] == 0x6B && m.bytes[8] == 0x60)
        for (std::size_t i = 10; i + 1 < m.bytes.size(); ++i) text += m.bytes[i] >= 0x20 ? static_cast<char>(m.bytes[i]) : '|';
    return text;
  };
  k.reset();
  double t = XTouch::kGreetingSeconds + 1.0;
  k.setTime(t);
  (void)k.update(s);
  k.handle(Message::noteOn(1, 84, 127));  // the jog's push: zoom
  k.setTime(t += 0.5);
  CHECK(lcd(k.update(s)) == "Jog wheel||Zoom|");
  k.setTime(t += 2.0);
  CHECK(lcd(k.update(s)) == "Recorder    Zoom||No MIDI track|");
  k.handle(Message::noteOn(1, 84, 127));  // sound
  k.setTime(t += 0.5);
  CHECK(lcd(k.update(s)) == "Jog wheel||Track sound|");
  k.handle(Message::noteOn(1, 84, 127));  // the playhead
  k.setTime(t += 0.5);
  CHECK(lcd(k.update(s)) == "Jog wheel||Playhead|");
  k.setTime(t += 2.0);
  CHECK(lcd(k.update(s)) == "Recorder||No MIDI track|");  // on the playhead: no mode shown
  // The selected MIDI track and its sound, also with an audio track selected in the recorder.
  s.strips.push_back({.id = "in:q:3", .name = "Vocal", .selected = true, .detail = "In 3"});
  s.soundTrack = "Piano";
  s.soundText = "001 Full Grand";
  k.setTime(t += 0.5);
  CHECK(lcd(k.update(s)) == "Piano||001 Full Grand|");
  // Unchanged: not again at once, but after a while (the KeyLab writes over it itself: a pedal).
  k.setTime(t += 0.5);
  CHECK(lcd(k.update(s)).empty());
  k.setTime(t += XTouch::kLcdRefresh);
  CHECK(lcd(k.update(s)) == "Piano||001 Full Grand|");
}

TEST_CASE("surface models: the KeyLab's display shows what a hand moved, then the performance") {
  SurfaceSnapshot s;
  s.strips.push_back({.id = "1", .name = "Kick", .value = "-3.0", .fader = 0.5f, .knob = 0.5f, .knobText = "C"});
  s.performances = {"Song A"};
  s.currentPerformance = 0;
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  auto lcd = [](const std::vector<midi::Message>& out) {
    std::string text;
    for (const auto& m : out)
      if (m.bytes.size() > 10 && m.bytes[0] == 0xF0 && m.bytes[3] == 0x6B && m.bytes[8] == 0x60)  // the display, not a colour
        for (std::size_t i = 10; i + 1 < m.bytes.size(); ++i) text += m.bytes[i] >= 0x20 ? static_cast<char>(m.bytes[i]) : '|';
    return text;
  };
  k.setGreeting("TOR  0.2.3");
  k.reset();
  k.setTime(0);
  CHECK(lcd(k.update(s)) == "Tormix||TOR  0.2.3|");
  k.setTime(XTouch::kGreetingSeconds + 0.1);  // the greeting ends
  CHECK(lcd(k.update(s)) == "01 Song A||Mixer|");
  k.setTime(0.2 + XTouch::kGreetingSeconds);
  (void)k.handle(midi::Message{{0xB0, 0x10, 0x01}});  // encoder 1
  CHECK(lcd(k.update(s)) == "Kick||Pan C|");
  s.strips[0].knobText = "L10";
  CHECK(lcd(k.update(s)).empty());  // at most 10 a second: the display lags behind a flood
  k.setTime(0.2 + XTouch::kGreetingSeconds + XTouch::kLcdInterval);
  CHECK(lcd(k.update(s)) == "Kick||Pan L10|");
  k.setTime(10);
  CHECK(lcd(k.update(s)) == "01 Song A||Mixer|");
  CHECK(std::ranges::none_of(k.update(s), [](const midi::Message& m) { return m.bytes[0] == 0xF0; }));  // unchanged: nothing sent
}

TEST_CASE("surface models: the KeyLab switches encoder modes and browses sounds with the jog wheel") {
  SurfaceSnapshot s;
  s.page = SurfacePage::MidiTracks;
  s.soundTrack = "Piano";
  s.soundText = ">Grand";
  XTouch k;
  k.setAppPage(SurfacePage::MidiTracks);
  k.setModel(*surfaceModel("keylab-mk2"));
  auto note = [](int n) { return midi::Message{{0x90, static_cast<std::uint8_t>(n), 0x7F}}; };
  CHECK(k.encoderMode() == EncoderMode::Pan);
  CHECK(k.handle(note(mackie::note::Right)).empty());
  CHECK(k.encoderMode() == EncoderMode::Track);
  (void)k.handle(note(mackie::note::Left));
  (void)k.handle(note(mackie::note::Left));
  CHECK(k.encoderMode() == EncoderMode::Eq);  // wraps around
  (void)k.handle(note(mackie::note::Left));
  CHECK(k.encoderMode() == EncoderMode::Plugin);  // Sound skipped: the jog wheel does that
  (void)k.handle(note(mackie::note::Left));
  CHECK(k.encoderMode() == EncoderMode::Send);
  auto jog = k.handle(midi::Message{{0xB0, 0x3C, 0x01}});
  REQUIRE(jog.size() == 1);
  CHECK(jog[0].kind == SurfaceAction::Kind::SoundBrowse);
  CHECK(jog[0].delta == 1);
  auto push = k.handle(note(84));  // the jog's push (Marker)
  REQUIRE(push.size() == 1);
  CHECK(push[0].kind == SurfaceAction::Kind::SoundLoad);
  bool shown = false;
  for (const auto& m : k.update(s))
    if (m.bytes.size() >= 15 && m.bytes[0] == 0xF0 && std::string(m.bytes.begin() + 10, m.bytes.begin() + 15) == "Piano") shown = true;
  CHECK(shown);
}

TEST_CASE("surface models: the KeyLab's encoder 9 sets the aux mix's level") {
  SurfaceSnapshot s;
  s.auxName = "In-Ear";
  s.auxValue = "-6.0 dB";
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  auto up = k.handle(midi::Message{{0xB0, 24, 0x02}});
  REQUIRE(up.size() == 1);
  CHECK(up[0].kind == SurfaceAction::Kind::AuxLevel);
  CHECK(up[0].delta == 2);
  auto down = k.handle(midi::Message{{0xB0, 24, 0x41}});
  REQUIRE(down.size() == 1);
  CHECK(down[0].delta == -1);
  bool shown = false;
  for (const auto& m : k.update(s))
    if (m.bytes.size() >= 16 && m.bytes[0] == 0xF0 && std::string(m.bytes.begin() + 10, m.bytes.begin() + 16) == "In-Ear") shown = true;
  CHECK(shown);
  XTouch x;  // the X-Touch has no 9th encoder: CC 24 means nothing
  CHECK(x.handle(midi::Message{{0xB0, 24, 0x02}}).empty());
}

TEST_CASE("xtouch: the transport, REC on the strips, and the tape counter") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(8);
  x.update(s);
  auto cmd = [&](int n) { return x.handle(Message::noteOn(1, n, 127)); };
  // PLAY plays, and pauses when pressed again; STOP stops (stopped: back to the start).
  REQUIRE(cmd(note::Play).size() == 1);
  CHECK(cmd(note::Play)[0].command == Command::TransportPlay);
  CHECK(cmd(note::Record)[0].command == Command::TransportRecord);
  s.transport.playing = true;
  x.update(s);
  CHECK(cmd(note::Play)[0].command == Command::TransportPlay);  // pause
  // Shift+REC: ARMED.
  x.handle(Message::noteOn(1, note::Shift, 127));
  CHECK(cmd(note::Record)[0].command == Command::TransportArmed);
  x.handle(Message::noteOff(1, note::Shift));

  // A strip's REC button marks its track; its light shows the mark.
  auto rec = cmd(note::Rec + 2);
  REQUIRE(rec.size() == 1);
  CHECK(rec[0].kind == SurfaceAction::Kind::Record);
  CHECK(rec[0].strip == s.strips[2].id);
  s.strips[2].record = true;
  CHECK(contains(x.update(s), mackie::led(note::Rec + 2, true)));
  // PLAY lit while playing.
  CHECK_FALSE(contains(x.update(s), mackie::led(note::Play, true)));  // sent with the REC light already
  // REC blinks while ARMED: on in the first half second, off in the second.
  s.transport.armed = true;
  x.setTime(10.2);
  CHECK(contains(x.update(s), mackie::led(note::Record, true)));
  x.setTime(10.7);
  CHECK(contains(x.update(s), mackie::led(note::Record, false)));

  // The time display shows the tape's position: 1 minute 42.3 seconds.
  s.transport.showTime = true;
  s.transport.position = 102.3;
  const auto out = x.update(s);
  CHECK(contains(out, Message::cc(1, 68, mackie::segmentChar('1', true))));
  CHECK(contains(out, Message::cc(1, 67, mackie::segmentChar('4'))));
  CHECK(contains(out, Message::cc(1, 66, mackie::segmentChar('2', true))));
  CHECK(contains(out, Message::cc(1, 65, mackie::segmentChar('3'))));
}

TEST_CASE("xtouch: punch in/out on DROP - the KeyLab's own Punch In and Punch Out") {
  XTouch x;
  x.setTime(0.0);
  x.update(inputs(8));
  auto drop = x.handle(Message::noteOn(1, note::Drop, 127));
  REQUIRE(drop.size() == 1);
  CHECK(drop[0].command == Command::TransportPunch);

  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  k.setTime(0.0);
  k.update(inputs(8));
  auto in = k.handle(Message::noteOn(1, 57, 127));  // Punch In (F4's note in Cubase mode)
  REQUIRE(in.size() == 1);
  CHECK(in[0].command == Command::TransportPunchIn);
  auto out = k.handle(Message::noteOn(1, 87, 127));  // Punch Out (Drop's note)
  REQUIRE(out.size() == 1);
  CHECK(out[0].command == Command::TransportPunchOut);
}

TEST_CASE("xtouch: the time display counts to the punch-in during a pre-roll") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(8);
  s.transport.showTime = true;
  s.transport.position = 40.0;
  s.transport.preRoll = 2.4;
  const auto out = x.update(s);
  CHECK(contains(out, Message::cc(1, 67, mackie::segmentChar('-'))));  // ends where the tape counter ends
  CHECK(contains(out, Message::cc(1, 66, mackie::segmentChar('2', true))));
  CHECK(contains(out, Message::cc(1, 65, mackie::segmentChar('4'))));
}

TEST_CASE("xtouch: in the recorder the jog wheel moves the playhead - Shift: fine") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(8);
  s.transport.jogMovesTape = true;
  x.update(s);
  auto a = x.handle(Message::cc(1, 60, 1));  // one click clockwise
  REQUIRE(a.size() == 1);
  CHECK(a[0].kind == SurfaceAction::Kind::Scrub);
  CHECK(a[0].delta == 1);
  CHECK(a[0].value == 0.0f);
  x.handle(Message::noteOn(1, note::Shift, 127));
  a = x.handle(Message::cc(1, 60, 65));  // one click back, with Shift
  REQUIRE(a.size() == 1);
  CHECK(a[0].delta == -1);
  CHECK(a[0].value == 1.0f);
  // Outside the recorder the jog browses performances, as before.
  x.handle(Message::noteOff(1, note::Shift));
  s.transport.jogMovesTape = false;
  x.update(s);
  CHECK(x.handle(Message::cc(1, 60, 1)).empty());
}

TEST_CASE("xtouch: in the recorder ZOOM puts the jog wheel on the zoom, and back") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(8);
  s.transport.jogMovesTape = true;
  x.update(s);
  auto a = x.handle(Message::noteOn(1, note::Zoom, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].kind == SurfaceAction::Kind::JogMode);
  CHECK(a[0].value == 1.0f);
  CHECK(contains(x.update(s), mackie::led(note::Zoom, true)));
  a = x.handle(Message::cc(1, 60, 2));
  REQUIRE(a.size() == 1);
  CHECK(a[0].kind == SurfaceAction::Kind::Zoom);
  CHECK(a[0].delta == 2);
  a = x.handle(Message::noteOn(1, note::Zoom, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].value == 0.0f);
  CHECK(x.handle(Message::cc(1, 60, 1))[0].kind == SurfaceAction::Kind::Scrub);
}

TEST_CASE("keylab: in the recorder the jog moves the playhead - its push goes zoom, sound, playhead") {
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  k.setTime(0.0);
  auto s = inputs(8);
  s.transport.jogMovesTape = true;
  k.update(s);
  CHECK(k.handle(Message::cc(1, 60, 1))[0].kind == SurfaceAction::Kind::Scrub);
  auto a = k.handle(Message::noteOn(1, 84, 127));  // the jog's push (Marker)
  REQUIRE(a.size() == 1);
  CHECK(a[0].kind == SurfaceAction::Kind::JogMode);
  CHECK(k.handle(Message::cc(1, 60, 1))[0].kind == SurfaceAction::Kind::Zoom);
  a = k.handle(Message::noteOn(1, 84, 127));  // again: the selected track's sound
  REQUIRE(a.size() == 1);
  CHECK(a[0].value == 2.0f);
  a = k.handle(Message::cc(1, 60, 1));
  REQUIRE(a.size() == 1);
  CHECK(a[0].kind == SurfaceAction::Kind::SoundBrowse);
  CHECK(a[0].value == 1.0f);  // loaded as it turns: the push is taken
  CHECK(a[0].delta == 1);
  a = k.handle(Message::noteOn(1, 84, 127));  // and round to the playhead
  REQUIRE(a.size() == 1);
  CHECK(a[0].value == 0.0f);
  CHECK(k.handle(Message::cc(1, 60, 1))[0].kind == SurfaceAction::Kind::Scrub);
  // The knobs have their Sound mode in the recorder (the jog wheel is the tape's there).
  bool inst = false;
  for (int i = 0; i < 8 && !inst; ++i) {
    k.handle(Message::noteOn(1, note::Right, 127));
    const auto e = k.handle(Message::cc(1, 16, 1));
    inst = !e.empty() && e[0].mode == EncoderMode::Inst;
  }
  CHECK(inst);
  // Outside the recorder: the sounds, as before.
  s.transport.jogMovesTape = false;
  k.update(s);
  CHECK(k.handle(Message::cc(1, 60, 1))[0].kind == SurfaceAction::Kind::SoundBrowse);
  CHECK(k.handle(Message::noteOn(1, 84, 127))[0].kind == SurfaceAction::Kind::SoundLoad);
}

TEST_CASE("keylab: the recorder's jog mode sticks through track changes, banking and page changes") {
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  k.setTime(0.0);
  auto s = inputs(8);
  s.page = SurfacePage::MidiTracks;
  s.transport.jogMovesTape = true;
  k.update(s);
  k.handle(Message::noteOn(1, 84, 127));
  k.handle(Message::noteOn(1, 84, 127));  // sound
  auto turn = [&] { const auto a = k.handle(Message::cc(1, 60, 1)); return a.empty() ? SurfaceAction::Kind::Command : a[0].kind; };
  CHECK(turn() == SurfaceAction::Kind::SoundBrowse);
  k.handle(Message::noteOn(1, note::Select + 1, 127));  // another track
  k.setTime(0.1);
  k.handle(Message::noteOn(1, note::Select + 1, 0));
  k.update(s);
  CHECK(turn() == SurfaceAction::Kind::SoundBrowse);
  k.handle(Message::noteOn(1, 49, 127));  // Next
  k.update(s);
  CHECK(turn() == SurfaceAction::Kind::SoundBrowse);
  s.strips[0].selected = true;  // the selection moved
  k.setTime(5.0);
  k.update(s);
  CHECK(turn() == SurfaceAction::Kind::SoundBrowse);
}

TEST_CASE("xtouch: MARKER sets the left marker, Shift+MARKER the right - CYCLE loops") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(8);
  x.update(s);
  auto a = x.handle(Message::noteOn(1, note::Marker, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].command == Command::TransportMarkerLeft);
  x.handle(Message::noteOn(1, note::Shift, 127));
  a = x.handle(Message::noteOn(1, note::Marker, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].command == Command::TransportMarkerRight);
  x.handle(Message::noteOff(1, note::Shift));
  a = x.handle(Message::noteOn(1, note::Cycle, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].command == Command::TransportLoop);
  s.transport.loop = true;
  CHECK(contains(x.update(s), mackie::led(note::Cycle, true)));
  // CLICK: the metronome on/off, lit while on.
  a = x.handle(Message::noteOn(1, note::Click, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].command == Command::TransportClick);
  s.transport.click = true;
  CHECK(contains(x.update(s), mackie::led(note::Click, true)));
  // SMPTE/BEATS: free or bars; the lights by the display say which; in bars the counter is
  // bars.beats.16ths.ticks.
  a = x.handle(Message::noteOn(1, note::SmpteBeats, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].command == Command::TransportTimeBase);
  s.transport.showTime = true;
  auto shown = x.update(s);
  CHECK(contains(shown, mackie::led(note::LedSmpte, true)));
  s.transport.bars = true;
  s.transport.bar = 12, s.transport.beat = 3, s.transport.sixteenth = 2, s.transport.tick = 60;
  shown = x.update(s);
  CHECK(contains(shown, mackie::led(note::LedBeats, true)));
  CHECK(contains(shown, mackie::led(note::LedSmpte, false)));
  XTouch fresh;  // everything sent (a unit only gets the digits that change)
  fresh.setTime(100.0);  // past the greeting
  const auto all = fresh.update(s);
  for (const auto& m : mackie::timecodeDisplay(" 12.03.02.060")) CHECK(contains(all, m));
  a = x.handle(Message::noteOn(1, note::Undo, 127));
  REQUIRE(a.size() == 1);
  CHECK(a[0].command == Command::TransportUndo);
}

TEST_CASE("keylab: a long press on a select button makes them slots") {
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  k.setTime(0.0);
  auto s = inputs(4);
  s.view = SurfaceSnapshot::View::Recorder;
  s.strips[1].selected = true;
  s.strips[2].record = true;
  s.strips[3].mute = true;
  s.slotLit[2] = true;  // slot 3 holds a sound
  s.slotLit[6] = s.slotCurrent[6] = true;  // slot 7 holds the sound playing now
  auto out = k.update(s);
  const auto color = [](int button, std::uint32_t rgb) {
    return midi::Message{{0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x02, 0x00, 0x16, static_cast<std::uint8_t>(button),
                          static_cast<std::uint8_t>(((rgb >> 16) & 0xFF) >> 1), static_cast<std::uint8_t>(((rgb >> 8) & 0xFF) >> 1),
                          static_cast<std::uint8_t>((rgb & 0xFF) >> 1), 0xF7}};
  };
  // Tracks: blue, the selected one white (one colour message per update: the unit lags).
  for (int i = 0; i < 10; ++i) {
    k.setTime(0.1 * (i + 1));
    const auto more = k.update(s);
    out.insert(out.end(), more.begin(), more.end());
  }
  CHECK(contains(out, color(0x23, XTouch::kSelectedColor)));  // the selected track: blue
  CHECK(contains(out, color(0x24, XTouch::kRecordColor)));    // armed to record: red
  CHECK(contains(out, color(0x25, XTouch::kMutedColor)));     // muted: yellow
  CHECK(contains(out, color(0x22, XTouch::kTrackColor)));     // the others green
  using A = SurfaceAction::Kind;
  auto press = [](int n) { return midi::Message{{0x90, static_cast<std::uint8_t>(n), 0x7F}}; };
  auto release = [](int n) { return midi::Message{{0x90, static_cast<std::uint8_t>(n), 0x00}}; };

  // A short press selects the track, as always.
  auto sel = k.handle(press(note::Select));
  REQUIRE(sel.size() == 1);
  CHECK(sel[0].kind == A::Select);
  k.handle(release(note::Select));
  CHECK_FALSE(k.selectsAreSlots());

  // Held a second: slots. Letting go of it does nothing more.
  k.setTime(2.0);
  k.handle(press(note::Select + 4));
  k.setTime(3.1);
  k.update(s);
  CHECK(k.selectsAreSlots());
  CHECK(k.handle(release(note::Select + 4)).empty());

  // Slots: a short press recalls when let go; Save, then one, stores.
  CHECK(k.handle(press(note::Select + 2)).empty());
  auto slot = k.handle(release(note::Select + 2));
  REQUIRE(slot.size() == 1);
  CHECK(slot[0].kind == A::RecallSlot);
  CHECK(slot[0].delta == 2);
  CHECK(k.handle(press(54)).empty());  // Save (54 on the KeyLab): waits for a slot, saves nothing
  k.handle(press(note::Select + 5));
  auto store = k.handle(release(note::Select + 5));
  REQUIRE(store.size() == 1);
  CHECK(store[0].kind == A::StoreSlot);
  CHECK(store[0].delta == 5);
  // Orange now: slot 3 bright.
  out.clear();
  for (int i = 0; i < 10; ++i) {
    k.setTime(4.0 + 0.1 * i);
    const auto more = k.update(s);
    out.insert(out.end(), more.begin(), more.end());
  }
  CHECK(contains(out, color(0x24, XTouch::kSlotColor)));      // holds sounds: yellow
  CHECK(contains(out, color(0x28, XTouch::kSelectedColor)));  // the one playing: blue
  CHECK(contains(out, color(0x23, 0)));                       // empty: off  // (0x22 went with the update that switched)
  // The mixer: channel select only, and a long press switches nothing.
  s.view = SurfaceSnapshot::View::Mixer;
  k.update(s);
  CHECK_FALSE(k.selectsAreSlots());
  REQUIRE(k.handle(press(note::Select)).size() == 1);
  k.setTime(10.0);
  k.update(s);
  CHECK_FALSE(k.selectsAreSlots());
  CHECK(k.handle(release(note::Select)).empty());
  // The MIDI view has its own mode (tracks so far); slot mode there is sound slots too.
  s.view = SurfaceSnapshot::View::Midi;
  k.update(s);
  CHECK_FALSE(k.selectsAreSlots());
  k.setTime(11.0);
  k.handle(press(note::Select + 1));
  k.setTime(12.1);
  k.update(s);
  CHECK(k.selectsAreSlots());
  k.handle(release(note::Select + 1));
  k.handle(press(note::Select + 3));
  auto midiSlot = k.handle(release(note::Select + 3));
  REQUIRE(midiSlot.size() == 1);
  CHECK(midiSlot[0].kind == A::RecallSlot);
  CHECK(midiSlot[0].delta == 3);
  // Back in the recorder: still slots, as it was left.
  s.view = SurfaceSnapshot::View::Recorder;
  k.update(s);
  CHECK(k.selectsAreSlots());
  // A strip's light (record off) makes the unit reset its select buttons: all coloured again.
  k.setTime(20.0);
  k.handle(press(note::Select + 7));
  k.setTime(21.5);
  k.update(s);  // tracks again
  CHECK_FALSE(k.selectsAreSlots());
  k.handle(release(note::Select + 7));
  for (int i = 0; i < 12; ++i) {
    k.setTime(22.0 + 0.1 * i);
    k.update(s);
  }
  s.strips[2].record = false;
  out.clear();
  for (int i = 0; i < 12; ++i) {
    k.setTime(24.0 + 0.1 * i);
    const auto more = k.update(s);
    out.insert(out.end(), more.begin(), more.end());
  }
  CHECK(contains(out, color(0x22, XTouch::kTrackColor)));  // not only the one that changed
  CHECK(contains(out, color(0x24, XTouch::kTrackColor)));
  // Held again: slots.
  k.setTime(40.0);
  k.handle(press(note::Select + 7));
  k.setTime(41.5);
  k.update(s);
  CHECK(k.selectsAreSlots());
}

TEST_CASE("xtouch: banks are pages of 8") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(10);
  x.update(s);
  x.handle(Message::noteOn(1, note::BankRight, 127));
  x.update(s);
  CHECK(x.bankStart() == 8);  // 9-10, not 3-10
  x.handle(Message::noteOn(1, note::BankRight, 127));
  x.update(s);
  CHECK(x.bankStart() == 8);  // no further
  x.handle(Message::noteOn(1, note::BankLeft, 127));
  x.update(s);
  CHECK(x.bankStart() == 0);
}

TEST_CASE("xtouch: the bank follows a newly selected strip") {
  XTouch x;
  x.setTime(0.0);
  auto s = inputs(20);
  x.update(s);
  CHECK(x.bankStart() == 0);
  s.strips[11].selected = true;  // chosen in the app, or with Channel >
  x.update(s);
  CHECK(x.bankStart() == 8);
  // Banking by hand stays where it was put while the selection doesn't change.
  x.handle(Message::noteOn(1, note::BankLeft, 127));
  x.update(s);
  CHECK(x.bankStart() == 0);
  s.strips[11].selected = false;
  s.strips[19].selected = true;
  x.update(s);
  CHECK(x.bankStart() == 16);  // its page: 17-20
}

TEST_CASE("help: every command says what it does") {
  for (const auto& c : kCommands) {
    CAPTURE(c.id);
    CHECK_FALSE(c.description.empty());
    CHECK(commandInfo(c.command) == &c);
    CHECK(commandInfo(c.id) == &c);
  }
}

TEST_CASE("help: a surface's button says what it would do, without doing it") {
  XTouch x;
  auto s = inputs(10);
  s.strips[0].name = "Vocal";
  (void)x.update(s);
  auto press = [](int n) { return Message::noteOn(1, n, 127); };
  // RECORD: record; with Shift: ARMED.
  auto h = explainSurface(x, press(note::Record));
  REQUIRE(h);
  CHECK(h->control == "RECORD");
  CHECK(h->command == Command::TransportRecord);
  CHECK(h->title == commandInfo(Command::TransportRecord)->label);
  CHECK(h->text == commandInfo(Command::TransportRecord)->description);
  CHECK(h->other == std::format("With Shift: {}", commandInfo(Command::TransportArmed)->label));
  CHECK(h->otherCommand == Command::TransportArmed);
  // Holding Shift: that meaning first.
  (void)x.handle(press(note::Shift));
  h = explainSurface(x, press(note::Record));
  REQUIRE(h);
  CHECK(h->command == Command::TransportArmed);
  CHECK(h->other.starts_with("Without Shift:"));
  (void)x.handle(Message::noteOn(1, note::Shift, 0));
  // Letting go explains nothing; the surface itself did nothing (no bank move, no mode).
  CHECK_FALSE(explainSurface(x, Message::noteOn(1, note::Record, 0)));
  const int bank = x.bankStart();
  h = explainSurface(x, press(note::BankRight));
  REQUIRE(h);
  CHECK(h->title == "Faders: 8 strips right");
  CHECK(x.bankStart() == bank);
  h = explainSurface(x, press(note::AssignTrack));
  REQUIRE(h);
  CHECK(h->title == "Encoders: Track");
  CHECK(x.encoderMode() == EncoderMode::Pan);
  // Strip controls name their channel.
  h = explainSurface(x, press(note::Mute));
  REQUIRE(h);
  CHECK(h->control == "MUTE 1");
  CHECK(h->title == "Mute: Vocal");
  h = explainSurface(x, mackie::fader(0, 0.3f));
  REQUIRE(h);
  CHECK(h->control == "Fader 1");
  CHECK(h->title == "Level: Vocal");
  // F1 in the MIDI view: the performance there, and the other views below.
  s.view = SurfaceSnapshot::View::Midi;
  s.performances = {"Opening", "Ballad"};
  (void)x.update(s);
  h = explainSurface(x, press(note::F1 + 1));
  REQUIRE(h);
  CHECK(h->title == "Performance 2: Ballad");
  // Every view's meaning, the open one first.
  REQUIRE(h->views.size() == 3);
  CHECK(h->views[0].current);
  CHECK(h->views[0].view == "MIDI");
  CHECK(h->views[0].title == h->title);
  CHECK(h->views[1].view == "Mixer");
  CHECK(h->views[1].title == "Scene 2");
  CHECK(h->views[2].view == "Recorder");
  CHECK(h->views[2].title == "Nothing");
  // The same everywhere: no views. The jog wheel and ZOOM differ in the recorder.
  h = explainSurface(x, press(note::Record));
  REQUIRE(h);
  CHECK(h->views.empty());
  h = explainSurface(x, press(note::Zoom));
  REQUIRE(h);
  REQUIRE(h->views.size() == 3);
  CHECK(h->views[2].title == "Jog wheel: playhead, zoom or sound");
  h = explainSurface(x, Message::cc(1, 60, 1));
  REQUIRE(h);
  REQUIRE(h->views.size() == 3);
  CHECK(h->views[0].title == "Browse the setlist");
  CHECK(h->views[2].title == "Playhead");
  // Every button explains something, or says it is free.
  for (int n = 0; n < 102; ++n) {
    CAPTURE(n);
    const auto e = explainSurface(x, press(n));
    REQUIRE(e);
    CHECK_FALSE(e->title.empty());
  }
}

TEST_CASE("help: the KeyLab's buttons by their own labels - a free one says so") {
  XTouch x;
  x.setModel(*surfaceModel("keylab-mk2"));
  (void)x.update(inputs(4));
  auto h = explainSurface(x, Message::noteOn(1, 55, 127));
  REQUIRE(h);
  CHECK(h->control == "Metro");
  CHECK(h->command == Command::TransportClick);
  h = explainSurface(x, Message::noteOn(1, 56, 127));
  REQUIRE(h);
  CHECK(h->control == "Undo");
  CHECK(h->free);
  // Its 9th encoder: the aux mix's level.
  h = explainSurface(x, Message::cc(1, 24, 1));
  REQUIRE(h);
  CHECK(h->title.starts_with("Aux level"));
}

TEST_CASE("help: the recorder's strips - no solo, an audio track's fader and pan") {
  XTouch x;
  x.setAppPage(SurfacePage::MidiTracks);
  SurfaceSnapshot s;
  s.page = SurfacePage::MidiTracks;
  s.view = SurfaceSnapshot::View::Recorder;
  s.transport.jogMovesTape = true;
  s.strips.push_back({.id = "piano", .name = "Piano", .fader = 0.5f});
  s.strips.push_back({.id = "vox", .name = "Vocal", .fader = 0.5f, .audio = true});
  (void)x.update(s);
  auto h = explainSurface(x, Message::noteOn(1, note::Solo, 127));
  REQUIRE(h);
  CHECK(h->title == "Solo: not in the recorder");
  h = explainSurface(x, Message::pitchBend(1, 0));  // fader 1: a MIDI track, CC 7
  REQUIRE(h);
  CHECK(h->text.contains("CC 7"));
  h = explainSurface(x, Message::pitchBend(2, 0));  // fader 2: the audio track's playback
  REQUIRE(h);
  CHECK(h->title == "Volume: Vocal");
  CHECK(h->text.contains("playback volume"));
  (void)x.handle(Message::noteOn(1, note::AssignTrack, 127));  // encoders: Track (transpose)
  h = explainSurface(x, Message::cc(1, 17, 1));     // encoder 2 on the audio track
  REQUIRE(h);
  CHECK(h->text.contains("only pan"));
  // FLIP: nothing outside the mixer.
  h = explainSurface(x, Message::noteOn(1, note::Flip, 127));
  REQUIRE(h);
  CHECK_FALSE(h->command);
}

TEST_CASE("help: the KeyLab's select buttons and Save in slot mode") {
  XTouch k;
  k.setModel(*surfaceModel("keylab-mk2"));
  k.setAppPage(SurfacePage::MidiTracks);
  k.setTime(0.0);
  SurfaceSnapshot s;
  s.page = SurfacePage::MidiTracks;
  s.view = SurfaceSnapshot::View::Midi;
  s.strips.push_back({.id = "piano", .name = "Piano", .fader = 0.5f});
  (void)k.update(s);
  auto press = [](int n) { return midi::Message{{0x90, static_cast<std::uint8_t>(n), 0x7F}}; };
  auto release = [](int n) { return midi::Message{{0x90, static_cast<std::uint8_t>(n), 0x00}}; };
  auto h = explainSurface(k, press(note::Select));
  REQUIRE(h);
  CHECK(h->text.contains("Held a second"));
  CHECK(explainSurface(k, press(54))->title != "Store a sound in a slot");  // Save: the performance
  k.handle(press(note::Select));  // held a second: slots
  k.setTime(1.5);
  (void)k.update(s);
  k.handle(release(note::Select));
  REQUIRE(k.selectsAreSlots());
  h = explainSurface(k, press(54));
  REQUIRE(h);
  CHECK(h->title == "Store a sound in a slot");
  h = explainSurface(k, press(note::Select + 3));
  REQUIRE(h);
  CHECK(h->title == "Sound slot 4");
}
