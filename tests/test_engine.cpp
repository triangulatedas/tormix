// The MIDI engine without ports: poll() is never called (setEnabled(false)), the screen keyboard
// is the input and a software instrument the output, so everything it routes arrives at the
// instrument callback.
#include <doctest/doctest.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "tormix/midi/engine.hpp"

using namespace tormix::midi;

namespace {

struct Sent {
  std::vector<std::pair<std::string, Message>> toInstrument;  // (instrument, message)
  std::vector<std::pair<std::string, Message>> tapped;        // (track, message)
  std::mutex mutex;

  std::vector<Message> of(Type type) {
    std::scoped_lock lock(mutex);
    std::vector<Message> out;
    for (const auto& [id, m] : toInstrument)
      if (m.type() == type) out.push_back(m);
    return out;
  }
  void clear() {
    std::scoped_lock lock(mutex);
    toInstrument.clear();
    tapped.clear();
  }
};

Rig synthRig() {
  Rig rig;
  rig.groups.push_back({std::string(kAllInputs), "All MIDI In", {}});
  Track t;
  t.id = "piano";
  t.out = Sink::toInstrument("synth");
  t.outChannel = 3;
  rig.tracks.push_back(t);
  return rig;
}

void attach(Engine& e, Sent& sent) {
  e.setInstrumentSend([&](const std::string& id, const Message& m) {
    std::scoped_lock lock(sent.mutex);
    sent.toInstrument.emplace_back(id, m);
  });
  e.setTrackTap([&](const std::string& track, const Message& m) {
    std::scoped_lock lock(sent.mutex);
    sent.tapped.emplace_back(track, m);
  });
}

}  // namespace

TEST_CASE("engine: the screen keyboard plays a software instrument's track, on its channel, tapped for the recorder") {
  Sent sent;
  Engine e;
  e.setEnabled(false);
  attach(e, sent);
  e.setRig(synthRig());
  CHECK(e.rig().tracks.size() == 1);
  // A new track's volume and pan go out on its channel.
  const auto cc = sent.of(Type::ControlChange);
  CHECK(std::ranges::count(cc, Message::cc(3, 7, 100)) == 1);
  CHECK(std::ranges::count(cc, Message::cc(3, 10, 64)) == 1);
  sent.clear();

  e.playFromScreen(Message::noteOn(1, 60, 100));
  REQUIRE(sent.toInstrument.size() == 1);
  CHECK(sent.toInstrument[0].first == "synth");
  CHECK(sent.toInstrument[0].second == Message::noteOn(3, 60, 100));
  REQUIRE(sent.tapped.size() == 1);
  CHECK(sent.tapped[0].first == "piano");
  const auto ons = e.takeNoteOns();
  REQUIRE(ons.size() == 1);
  CHECK(ons[0].from.name == kScreenKeyboard);
  CHECK(e.takeNoteOns().empty());
  CHECK(e.stats().received == 1);
  CHECK(e.stats().heldNotes == 1);
  CHECK(e.trackActivity("piano") == 1);

  e.playFromScreen(Message::noteOff(1, 60));
  CHECK(e.stats().heldNotes == 0);
  sent.clear();

  // playOnTrack: to the track's output on its channel, not tapped (playback isn't recorded again).
  e.playOnTrack("piano", Message::noteOn(1, 64, 90));
  REQUIRE(sent.toInstrument.size() == 1);
  CHECK(sent.toInstrument[0].second == Message::noteOn(3, 64, 90));
  CHECK(sent.tapped.empty());
  e.playOnTrack("nope", Message::noteOn(1, 64, 90));
  CHECK(sent.toInstrument.size() == 1);
}

TEST_CASE("engine: pausing lets go of what the tape plays") {
  Sent sent;
  Engine e;
  e.setEnabled(false);
  attach(e, sent);
  e.setRig(synthRig());
  e.playOnTrack("piano", Message::noteOn(1, 60, 90));
  e.playOnTrack("piano", Message::noteOn(1, 64, 90));
  e.playOnTrack("piano", Message::cc(1, 64, 127));
  e.playOnTrack("piano", Message::noteOff(1, 60));  // ended by itself
  sent.clear();
  e.setPaused(true);
  CHECK(sent.of(Type::NoteOff) == std::vector{Message::noteOff(3, 64)});
  CHECK(sent.of(Type::ControlChange) == std::vector{Message::cc(3, 64, 0)});
  e.setPaused(false);
  sent.clear();
  e.setPaused(true);  // nothing left to let go of
  CHECK(sent.of(Type::NoteOff).empty());
}

TEST_CASE("engine: paused, nothing routes and held notes are let go - resuming sends the setup again") {
  Sent sent;
  Engine e;
  e.setEnabled(false);
  attach(e, sent);
  e.setRig(synthRig());
  e.playFromScreen(Message::noteOn(1, 60, 100));
  CHECK(e.takeNoteOns().size() == 1);
  sent.clear();

  e.setPaused(true);
  CHECK(e.paused());
  CHECK(sent.of(Type::NoteOff) == std::vector{Message::noteOff(3, 60)});
  sent.clear();
  e.playFromScreen(Message::noteOn(1, 62, 100));
  CHECK(sent.toInstrument.empty());
  CHECK(e.takeNoteOns().empty());
  e.playOnTrack("piano", Message::noteOn(1, 62, 100));
  CHECK(sent.toInstrument.empty());

  e.setPaused(false);
  CHECK_FALSE(e.paused());
  const auto cc = sent.of(Type::ControlChange);
  CHECK(std::ranges::count(cc, Message::cc(3, 7, 100)) == 1);
  CHECK(std::ranges::count(cc, Message::cc(3, 10, 64)) == 1);
}

TEST_CASE("engine: MIDI learn keeps the next trigger instead of playing it - a learned trigger runs its command") {
  Sent sent;
  Engine e;
  e.setEnabled(false);
  attach(e, sent);
  e.setRig(synthRig());
  sent.clear();

  e.setLearning(true);
  CHECK(e.learning());
  e.playFromScreen(Message::noteOff(1, 40));  // can't be a trigger: plays on
  e.playFromScreen(Message::cc(1, 20, 127));
  CHECK_FALSE(e.learning());
  auto learned = e.takeLearned();
  REQUIRE(learned);
  CHECK(learned->kind == MidiTrigger::Kind::Control);
  CHECK(learned->number == 20);
  CHECK_FALSE(e.takeLearned());
  CHECK(sent.of(Type::ControlChange).empty());

  learned->command = "transport.play";
  auto rig = e.rig();
  rig.triggers.push_back(*learned);
  e.setRig(rig);
  sent.clear();
  e.playFromScreen(Message::cc(1, 20, 127));
  e.playFromScreen(Message::cc(1, 20, 127));  // still held: fires once
  e.playFromScreen(Message::cc(1, 20, 0));
  e.playFromScreen(Message::cc(1, 20, 127));
  CHECK(e.takeCommandRequests() == std::vector<std::string>{"transport.play", "transport.play"});
  CHECK(sent.toInstrument.empty());  // a trigger's messages never reach the tracks
}

TEST_CASE("engine: SysEx from any input is kept for takeSysex - the inspector keeps messages instead of playing them") {
  Sent sent;
  Engine e;
  e.setEnabled(false);
  attach(e, sent);
  e.setRig(synthRig());
  sent.clear();

  e.playFromScreen(Message{0xF0, 0x41, 0x10, 0xF7});
  const auto sx = e.takeSysex();
  REQUIRE(sx.size() == 1);
  CHECK(sx[0].msg == Message{0xF0, 0x41, 0x10, 0xF7});
  CHECK(e.takeSysex().empty());

  e.setInspecting(true);
  e.playFromScreen(Message::noteOn(1, 60, 100));
  CHECK(sent.toInstrument.empty());
  const auto seen = e.takeInspected();
  REQUIRE(seen.size() == 1);
  CHECK(seen[0].msg == Message::noteOn(1, 60, 100));
  CHECK(seen[0].played == Message::noteOn(1, 60, 100));
  e.setInspecting(false);
  e.playFromScreen(Message::noteOn(1, 60, 100));
  CHECK(sent.toInstrument.size() == 1);
}

TEST_CASE("engine: a rig change lets go of what the removed track held - destroying the engine lets go of the rest") {
  Sent sent;
  {
    Engine e;
    e.setEnabled(false);
    attach(e, sent);
    auto rig = synthRig();
    Track second;
    second.id = "strings";
    second.out = Sink::toInstrument("pad");
    rig.tracks.push_back(second);
    e.setRig(rig);
    e.playFromScreen(Message::noteOn(1, 60, 100));
    CHECK(e.stats().heldNotes == 2);
    sent.clear();

    rig.tracks.pop_back();
    e.setRig(rig);
    {
      std::scoped_lock lock(sent.mutex);
      REQUIRE(sent.toInstrument.size() == 1);
      CHECK(sent.toInstrument[0].first == "pad");
      CHECK(sent.toInstrument[0].second.type() == Type::NoteOff);
    }
    CHECK(e.stats().heldNotes == 1);
    sent.clear();
  }
  const auto offs = sent.of(Type::NoteOff);
  CHECK(offs == std::vector{Message::noteOff(3, 60)});
}

TEST_CASE("engine: what Tormix lets go of is tapped for the recorder too") {
  for (int which = 0; which < 3; ++which) {
    CAPTURE(which);
    Sent sent;
    Engine e;
    e.setEnabled(false);
    attach(e, sent);
    auto rig = synthRig();
    e.setRig(rig);
    e.playFromScreen(Message::noteOn(1, 60, 100));
    e.playFromScreen(Message::cc(1, 64, 127));
    sent.clear();
    if (which == 0) {
      rig.tracks[0].mute = true;
      e.setRig(rig);
    } else if (which == 1) {
      e.setPaused(true);
    } else {
      e.setInspecting(true);
    }
    CHECK(std::ranges::count(sent.tapped, std::pair{std::string("piano"), Message::noteOff(3, 60)}) == 1);
    CHECK(std::ranges::count(sent.tapped, std::pair{std::string("piano"), Message::cc(3, 64, 0)}) == 1);
  }
}
