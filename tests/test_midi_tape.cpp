#include <doctest/doctest.h>
#include <fstream>

#include <algorithm>
#include <cstddef>
#include <functional>

#include <nlohmann/json.hpp>
#include "tormix/midi/tape.hpp"
#include "tormix/platform/files.hpp"
#include "temp_dir.hpp"

using namespace tormix::midi;

namespace {
std::vector<TapeOut> playUntil(Tape& tape, double from, double to) {
  std::vector<TapeOut> out;
  for (double t = from; t <= to + 1e-9; t += 0.001) tape.advance(t, out);
  return out;
}
int noteOns(const std::vector<TapeOut>& v) {
  return static_cast<int>(std::ranges::count_if(v, [](const TapeOut& o) { return o.msg.isNoteOn(); }));
}
}  // namespace

TEST_CASE("tape: record a track, play it back where it points") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.ensure("pad");  // not marked: doesn't record
  std::vector<TapeOut> out;
  tape.record(100.0, out);
  CHECK(tape.recording());
  CHECK(tape.playing());
  tape.input("piano", Message::noteOn(1, 60, 100), 101.0);
  tape.input("pad", Message::noteOn(1, 48, 80), 101.0);
  tape.input("piano", Message::programChange(1, 5), 101.5);  // part of the performance: recorded
  tape.input("piano", Message::noteOff(1, 60), 102.0);
  tape.pause(103.0, out);
  CHECK_FALSE(tape.recording());
  REQUIRE(tape.track("piano")->events.size() == 3);
  CHECK(tape.track("piano")->events[0] == TapeEvent{1.0, Message::noteOn(1, 60, 100)});
  CHECK(tape.track("piano")->events[1].msg == Message::programChange(1, 5));
  CHECK(tape.track("piano")->events[2].time == doctest::Approx(2.0));
  CHECK(tape.track("pad")->events.empty());
  CHECK(tape.position(200.0) == doctest::Approx(3.0));

  // Back to the start and play: the note comes at 1 s.
  tape.locate(0, 200.0, out);
  tape.play(200.0);
  auto played = playUntil(tape, 200.0, 200.9);
  CHECK(played.empty());
  played = playUntil(tape, 200.9, 201.1);
  REQUIRE(played.size() == 1);
  CHECK(played[0] == TapeOut{"piano", Message::noteOn(1, 60, 100)});
  // Pausing while it sounds lets it go.
  out.clear();
  tape.pause(201.5, out);
  REQUIRE(out.size() == 1);
  CHECK(out[0] == TapeOut{"piano", Message::noteOff(1, 60)});
}

TEST_CASE("tape: recording replaces from in to out, like tape - undo brings it back") {
  Tape tape;
  auto& t = tape.ensure("piano");
  t.events = {{1.0, Message::noteOn(1, 60, 100)}, {1.5, Message::noteOff(1, 60)},  // before
              {3.0, Message::noteOn(1, 62, 100)}, {6.0, Message::noteOff(1, 62)},  // held across the punch-in
              {5.0, Message::noteOn(1, 64, 100)}, {5.5, Message::noteOff(1, 64)},  // inside: replaced
              {9.0, Message::noteOn(1, 65, 100)}, {9.5, Message::noteOff(1, 65)}};  // after: stays
  std::ranges::sort(t.events, {}, &TapeEvent::time);
  t.record = true;
  std::vector<TapeOut> out;
  tape.locate(4.0, 0.0, out);
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 67, 90), 1.0);  // at 5.0
  tape.input("piano", Message::noteOff(1, 67), 1.5);
  tape.pause(3.0, out);  // out at 7.0
  const auto& e = tape.track("piano")->events;
  const std::vector<TapeEvent> want{{1.0, Message::noteOn(1, 60, 100)}, {1.5, Message::noteOff(1, 60)},
                                    {3.0, Message::noteOn(1, 62, 100)}, {4.0, Message::noteOff(1, 62)},  // ended at the punch-in
                                    {5.0, Message::noteOn(1, 67, 90)},  {5.5, Message::noteOff(1, 67)},
                                    {9.0, Message::noteOn(1, 65, 100)}, {9.5, Message::noteOff(1, 65)}};
  CHECK(e == want);
  REQUIRE(tape.canUndo());
  tape.undo(4.0, out);
  CHECK(tape.track("piano")->events.size() == 8);
  CHECK(tape.track("piano")->events[3].msg == Message::noteOn(1, 64, 100));  // the replaced note is back
  CHECK_FALSE(tape.canUndo());
  CHECK(tape.canRedo());
}

TEST_CASE("tape: a note still held when recording stops ends there") {
  Tape tape;
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 0.5);
  tape.input("piano", Message::cc(1, 64, 127), 0.6);
  tape.record(2.0, out);  // punch out; the tape plays on
  CHECK(tape.playing());
  CHECK_FALSE(tape.recording());
  const auto& e = tape.track("piano")->events;
  REQUIRE(e.size() == 4);
  CHECK(e[2] == TapeEvent{2.0, Message::noteOff(1, 60)});
  CHECK(e[3] == TapeEvent{2.0, Message::cc(1, 64, 0)});
}

TEST_CASE("tape: ARMED catches what was played, from after the last silence, on every track") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.ensure("bass");  // not marked, but it plays in the caught seconds
  tape.ensure("pad");   // not marked, silent: stays out
  tape.setArmed(true, 0.0);
  // A phrase at 10 s, a silence, then the magic at 20-24 s on piano and bass.
  tape.input("piano", Message::noteOn(1, 50, 80), 10.0);
  tape.input("piano", Message::noteOff(1, 50), 10.5);
  tape.input("piano", Message::noteOn(1, 60, 100), 20.0);
  tape.input("bass", Message::noteOn(2, 36, 100), 20.2);
  tape.input("piano", Message::noteOff(1, 60), 21.0);
  tape.input("bass", Message::noteOff(2, 36), 21.5);
  tape.input("piano", Message::noteOn(1, 64, 100), 22.0);
  tape.input("piano", Message::noteOff(1, 64), 24.0);
  // REC at 25 s with the tape at its start, then STOP right away: keep the moment.
  std::vector<TapeOut> out;
  tape.record(25.0, out);
  // The tape moved on to make room: 5 s caught, in whole bars (3 bars of 2 s at 120 BPM 4/4).
  CHECK(tape.position(25.0) == doctest::Approx(6.0));
  tape.pause(25.0, out);
  const auto& piano = tape.track("piano")->events;
  REQUIRE(piano.size() == 4);  // from 20 s: the 10 s phrase was before the silence
  CHECK(piano[0].time == doctest::Approx(1.0));
  CHECK(piano[0].msg == Message::noteOn(1, 60, 100));
  CHECK(piano[3].time == doctest::Approx(5.0));
  const auto& bass = tape.track("bass")->events;
  REQUIRE(bass.size() == 2);
  CHECK(bass[0].time == doctest::Approx(1.2));
  CHECK(tape.track("pad")->events.empty());
}

TEST_CASE("tape: a hidden track that gets a recording shows again") {
  Tape tape;
  auto& t = tape.ensure("piano");
  t.record = true;
  t.hidden = true;
  tape.ensure("pad").hidden = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 0.5);
  tape.pause(1.0, out);
  CHECK_FALSE(tape.track("piano")->hidden);
  CHECK(tape.track("pad")->hidden);
}

TEST_CASE("tape: ARMED with nothing played and nothing marked records nothing") {
  Tape tape;
  tape.ensure("piano");
  tape.setArmed(true, 0.0);
  std::vector<TapeOut> out;
  tape.record(30.0, out);
  CHECK(tape.recording());  // it runs, for a track marked while it does
  tape.pause(31.0, out);
  CHECK(tape.track("piano")->takes.empty());
  CHECK_FALSE(tape.canUndo());
}

TEST_CASE("tape: playback skips muted tracks and the tracks being recorded") {
  Tape tape;
  for (const char* id : {"a", "b", "c"}) {
    auto& t = tape.ensure(id);
    t.events = {{0.5, Message::noteOn(1, 60, 100)}, {0.8, Message::noteOff(1, 60)}};
  }
  tape.track("b")->mute = true;
  tape.track("c")->record = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);  // records c, plays a
  const auto played = playUntil(tape, 0.0, 1.0);
  CHECK(noteOns(played) == 1);
  CHECK(played[0].track == "a");
}

namespace {
// Records `notes` (start, end, pitch) on "piano" from tape time `at`.
void recordNotes(Tape& tape, double at, std::initializer_list<std::tuple<double, double, int>> notes, double until) {
  std::vector<TapeOut> out;
  tape.locate(at, 1000.0, out);
  tape.track("piano")->record = true;
  tape.record(1000.0, out);
  for (const auto& [a, b, p] : notes) {
    tape.input("piano", Message::noteOn(1, p, 100), 1000.0 + a - at);
    tape.input("piano", Message::noteOff(1, p), 1000.0 + b - at);
  }
  tape.pause(1000.0 + until - at, out);
}
std::vector<int> pitchesPlayed(const Tape& tape) {
  std::vector<int> v;
  for (const auto& e : tape.track("piano")->events)
    if (e.msg.isNoteOn()) v.push_back(e.msg.note());
  return v;
}
}  // namespace

TEST_CASE("takes: the newest plays on top - deleting it brings back what was underneath") {
  Tape tape;
  tape.ensure("piano");
  recordNotes(tape, 0.0, {{1.0, 1.5, 60}, {5.0, 5.5, 62}, {9.0, 9.5, 64}}, 10.0);
  recordNotes(tape, 4.0, {{5.0, 5.2, 72}}, 7.0);
  const auto* t = tape.track("piano");
  REQUIRE(t->takes.size() == 2);
  CHECK(t->takes[1].begin == doctest::Approx(4.0));
  CHECK(t->takes[1].end == doctest::Approx(7.0));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 72, 64});  // 62 is under the new take
  CHECK(tape.lastTake() == std::pair<std::string, int>{"piano", t->takes[1].id});
  REQUIRE(tape.deleteTake("piano", t->takes[1].id));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 62, 64});
  // Undo and redo, many levels.
  std::vector<TapeOut> out;
  REQUIRE(tape.undo(2000.0, out));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 72, 64});
  REQUIRE(tape.undo(2000.0, out));
  CHECK(tape.track("piano")->takes.size() == 1);
  REQUIRE(tape.redo(2000.0, out));
  REQUIRE(tape.redo(2000.0, out));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 62, 64});
  CHECK_FALSE(tape.canRedo());
}

TEST_CASE("takes: move, trim (nothing lost), cut a held note into two") {
  Tape tape;
  tape.ensure("piano");
  recordNotes(tape, 0.0, {{1.0, 3.0, 60}, {4.0, 4.5, 62}}, 5.0);
  const int id = tape.track("piano")->takes[0].id;
  // Trim the end before the second note: it's gone from playback, not from the take.
  REQUIRE(tape.trimTake("piano", id, 0.0, 3.5));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60});
  REQUIRE(tape.trimTake("piano", id, 0.0, 5.0));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 62});
  // Move it 2 s later.
  REQUIRE(tape.moveTake("piano", id, 2.0));
  CHECK(tape.track("piano")->events.front().time == doctest::Approx(3.0));
  // Cut at 4.0, in the middle of the held 60 (now 3.0-5.0): two notes, two takes.
  REQUIRE(tape.cutTake("piano", id, 4.0));
  const auto* t = tape.track("piano");
  REQUIRE(t->takes.size() == 2);
  CHECK(t->takes[0].end == doctest::Approx(4.0));
  CHECK(t->takes[1].begin == doctest::Approx(4.0));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 60, 62});
  const auto& e = t->events;
  CHECK(std::ranges::count(e, TapeEvent{4.0, Message::noteOff(1, 60)}) == 1);
  // Delete the left part: the right still plays the rest of the note from the cut.
  REQUIRE(tape.deleteTake("piano", t->takes[0].id));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 62});
  CHECK(tape.track("piano")->events.front().time == doctest::Approx(4.0));
}

TEST_CASE("takes: ARMED goes back in time - its pre-recording can be deleted on its own") {
  Tape tape;
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  tape.locate(30.0, 0.0, out);
  tape.setArmed(true, 0.0);
  tape.input("piano", Message::noteOn(1, 60, 100), 10.0);
  tape.input("piano", Message::noteOff(1, 60), 11.0);
  tape.record(14.0, out);  // caught 4 s: the take starts at 26 s, the tape stays at 30 s
  CHECK(tape.position(14.0) == doctest::Approx(30.0));
  tape.input("piano", Message::noteOn(1, 64, 100), 15.0);
  tape.input("piano", Message::noteOff(1, 64), 15.5);
  tape.pause(16.0, out);
  const auto& k = tape.track("piano")->takes.back();
  CHECK(k.begin == doctest::Approx(26.0));
  CHECK(k.pre == doctest::Approx(30.0));
  CHECK(k.end == doctest::Approx(32.0));
  CHECK(pitchesPlayed(tape) == std::vector<int>{60, 64});
  REQUIRE(tape.deletePre("piano", k.id));
  CHECK(pitchesPlayed(tape) == std::vector<int>{64});
}

TEST_CASE("takes: ARMED near the start moves the whole reel later, keeping everything in time") {
  Tape tape;
  tape.ensure("piano");
  recordNotes(tape, 0.0, {{1.0, 1.5, 60}}, 2.0);  // an earlier take at 1 s
  tape.track("piano")->record = true;
  std::vector<TapeOut> out;
  tape.locate(1.0, 0.0, out);
  tape.setArmed(true, 0.0);
  tape.input("piano", Message::noteOn(1, 72, 100), 10.0);
  tape.input("piano", Message::noteOff(1, 72), 10.5);
  tape.record(13.0, out);  // caught 3 s at 1 s on the tape: 2 s short, so everything moves 2 s
  CHECK(tape.position(13.0) == doctest::Approx(3.0));
  tape.pause(13.0, out);
  const auto* t = tape.track("piano");
  CHECK(t->takes[0].begin == doctest::Approx(2.0));  // the old take moved too
  CHECK(t->events.front().time == doctest::Approx(0.0));  // the caught note at the very start
  // Undo puts the reel back as it was.
  REQUIRE(tape.undo(20.0, out));
  CHECK(tape.track("piano")->takes.size() == 1);
  CHECK(tape.track("piano")->takes[0].begin == doctest::Approx(0.0));
}

TEST_CASE("takes: cut at the playhead cuts every take under it") {
  Tape tape;
  tape.ensure("piano");
  tape.ensure("bass");
  recordNotes(tape, 0.0, {{1.0, 4.0, 60}}, 5.0);
  auto& b = *tape.track("bass");
  b.takes.push_back({99, 0.0, 5.0, 0.0, {{2.0, Message::noteOn(1, 36, 100)}, {2.5, Message::noteOff(1, 36)}}});
  flatten(b);
  REQUIRE(tape.cutAll(2.2));
  CHECK(tape.track("piano")->takes.size() == 2);
  CHECK(tape.track("bass")->takes.size() == 2);
  CHECK_FALSE(tape.cutAll(10.0));
}

TEST_CASE("takes: a recording from before takes loads as one take") {
  Tape tape;
  std::vector<TapeTrack> tracks{{.id = "piano", .events = {{1.0, Message::noteOn(1, 60, 100)}, {2.0, Message::noteOff(1, 60)}}}};
  tape.setTracks(tracks);
  const auto* t = tape.track("piano");
  REQUIRE(t->takes.size() == 1);
  CHECK(t->takes[0].begin == doctest::Approx(1.0));
  CHECK(t->events.size() == 2);
}

TEST_CASE("pre-roll: plays the seconds before, records from the playhead") {
  Tape tape;
  tape.ensure("piano").record = true;
  auto& pad = tape.ensure("pad");
  pad.takes.push_back({50, 0.0, 20.0, 0.0, {{8.0, Message::noteOn(1, 48, 80)}, {9.0, Message::noteOff(1, 48)}}});
  flatten(pad);
  tape.setPreRoll(3.0);
  std::vector<TapeOut> out;
  tape.locate(10.0, 0.0, out);
  tape.record(100.0, out);
  CHECK(tape.preRollLeft(100.0) == doctest::Approx(3.0));
  CHECK(tape.preRollLeft(102.5) == doctest::Approx(0.5));
  CHECK(tape.position(100.0) == doctest::Approx(7.0));  // the pre-roll: 3 s before
  // The pad plays during the pre-roll.
  const auto played = playUntil(tape, 100.0, 102.9);
  REQUIRE(noteOns(played) == 1);
  CHECK(played[0].track == "pad");
  tape.input("piano", Message::noteOn(1, 60, 100), 104.0);  // at 11 s
  tape.input("piano", Message::noteOff(1, 60), 104.5);
  tape.pause(106.0, out);
  const auto& k = tape.track("piano")->takes.back();
  CHECK(k.begin == doctest::Approx(10.0));  // nothing played in the pre-roll: it starts at the playhead
  CHECK(k.pre == doctest::Approx(10.0));
  CHECK(tape.preRollLeft(106.0) == 0.0);
}

TEST_CASE("pre-roll: a pickup played in it is the take's pre-recording") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.setPreRoll(2.0);
  std::vector<TapeOut> out;
  tape.locate(5.0, 0.0, out);
  tape.record(100.0, out);
  tape.input("piano", Message::noteOn(1, 55, 90), 101.5);  // at 4.5 s, half a second before
  tape.input("piano", Message::noteOff(1, 55), 101.9);
  tape.input("piano", Message::noteOn(1, 60, 100), 102.0);  // the downbeat, at 5 s
  tape.input("piano", Message::noteOff(1, 60), 102.5);
  tape.pause(103.0, out);
  const auto& k = tape.track("piano")->takes.back();
  CHECK(k.begin == doctest::Approx(4.5));
  CHECK(k.pre == doctest::Approx(5.0));
  CHECK(pitchesPlayed(tape) == std::vector<int>{55, 60});
}

TEST_CASE("pre-roll: from 0:00 nothing moves unless a pickup lands before it") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.setPreRoll(2.0);
  std::vector<TapeOut> out;
  tape.record(100.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 102.0);  // at 0:00 exactly
  tape.input("piano", Message::noteOff(1, 60), 102.5);
  tape.pause(103.0, out);
  CHECK(tape.track("piano")->events.front().time == doctest::Approx(0.0));
  // Again, with a pickup half a second before 0:00: the reel moves a whole bar (2 s at
  // 120 BPM 4/4), so the downbeat stays on the grid: the pickup at 1.5 s, the downbeat on bar 2.
  Tape t2;
  t2.ensure("piano").record = true;
  t2.setPreRoll(2.0);
  t2.record(100.0, out);
  t2.input("piano", Message::noteOn(1, 55, 90), 101.5);
  t2.input("piano", Message::noteOff(1, 55), 101.8);
  t2.input("piano", Message::noteOn(1, 60, 100), 102.0);
  t2.input("piano", Message::noteOff(1, 60), 102.5);
  t2.pause(103.0, out);
  const auto& e = t2.track("piano")->events;
  CHECK(e.front().time == doctest::Approx(1.5));
  CHECK(e[2].time == doctest::Approx(2.0));
  CHECK(t2.tempo().barBeat(e[2].time) == std::pair{2, 1});
}

TEST_CASE("tape: tidy drops note-offs that end nothing") {
  std::vector<TapeEvent> e{{1.0, Message::noteOff(1, 60)}, {2.0, Message::noteOn(1, 60, 100)}, {3.0, Message::noteOff(1, 60)},
                           {4.0, Message::cc(1, 64, 0)}};
  tidyEvents(e);
  REQUIRE(e.size() == 2);
  CHECK(e[0].time == 2.0);
}

#include <filesystem>

#include "tormix/midi/reel.hpp"
#include "tormix/midi/dawproject.hpp"

TEST_CASE("reel: a MIDI file at a millisecond a tick, and back") {
  const std::vector<TapeEvent> events{{0.0, Message::noteOn(1, 60, 100)}, {0.5, Message::cc(1, 64, 127)},
                                      {1.234, Message::noteOff(1, 60)},  {1.3, Message::pitchBend(2, -100)},
                                      {200.0, Message::cc(1, 64, 0)}};
  const auto bytes = writeSmf(events, "Piano");
  CHECK(std::string(bytes.begin(), bytes.begin() + 4) == "MThd");
  CHECK(bytes[12] == 0x01);  // 500 ticks per beat
  CHECK(bytes[13] == 0xF4);
  const auto back = readSmf(bytes);
  REQUIRE(back);
  REQUIRE(back->size() == events.size());
  for (std::size_t i = 0; i < events.size(); ++i) {
    CHECK((*back)[i].time == doctest::Approx(events[i].time).epsilon(1e-9));
    CHECK((*back)[i].msg == events[i].msg);
  }
  CHECK_FALSE(readSmf(std::vector<std::uint8_t>{'R', 'I', 'F', 'F'}));
}

TEST_CASE("reel: a MIDI file from elsewhere: running status, another tempo, format 1") {
  // Format 1, 96 ticks per beat; track 1: tempo 60 BPM; track 2: notes with running status.
  const std::vector<std::uint8_t> f{
      'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 2, 0, 96,
      'M', 'T', 'r', 'k', 0, 0, 0, 11, 0x00, 0xFF, 0x51, 0x03, 0x0F, 0x42, 0x40, 0x00, 0xFF, 0x2F, 0x00,
      'M', 'T', 'r', 'k', 0, 0, 0, 13, 0x00, 0x90, 60, 100, 0x60, 60, 0, 0x60, 0x90, 62, 90, 0x00, 0xFF, 0x2F, 0x00};
  const auto e = readSmf(f);
  REQUIRE(e);
  REQUIRE(e->size() == 3);
  CHECK((*e)[1].time == doctest::Approx(1.0));  // 96 ticks at 60 BPM
  CHECK((*e)[1].msg.isNoteOff());              // Note On with velocity 0
  CHECK((*e)[2].time == doctest::Approx(2.0));
  CHECK((*e)[2].msg == Message::noteOn(1, 62, 90));
}

TEST_CASE("reel: saved and loaded, files named after the tracks") {
  const auto dir = tormix::test::tempPath("tormix-test-reel");
  std::filesystem::remove_all(dir);
  std::vector<TapeTrack> tracks;
  tracks.push_back({.id = "t1", .record = true, .events = {{1.0, Message::noteOn(1, 60, 100)}, {2.0, Message::noteOff(1, 60)}}});
  tracks.push_back({.id = "t2", .hidden = true});
  tracks.push_back({.id = "in:q:3", .audio = true, .name = "Bass DI", .source = "In 3", .record = true});
  auto names = [](const std::string& id) { return id == "t1" ? std::string("Piano/Left") : std::string("Pad"); };
  REQUIRE(saveReel(dir, tracks, names));
  CHECK(std::filesystem::exists(dir / "Piano-Left.mid"));
  CHECK_FALSE(std::filesystem::exists(dir / "Pad.mid"));  // nothing recorded: no file
  const auto reel = loadReel(dir);
  REQUIRE(reel);
  REQUIRE(reel->tracks.size() == 3);
  CHECK(reel->tracks[0].events.size() == 2);
  CHECK(reel->tracks[0].record);
  CHECK(reel->tracks[0].name == "Piano/Left");  // the reel names its MIDI tracks, also when the rig no longer has them
  CHECK(reel->tracks[1].hidden);
  CHECK(reel->tracks[2].audio);
  CHECK(reel->tracks[2].name == "Bass DI");
  // Takes: a file each, plus what plays; loaded back as takes.
  tracks[0].takes = {{3, 0.5, 2.5, 0.5, tracks[0].events}, {4, 1.5, 3.0, 2.0, {{1.6, Message::noteOn(1, 64, 90)}, {2.0, Message::noteOff(1, 64)}}}};
  flatten(tracks[0]);
  REQUIRE(saveReel(dir, tracks, names));
  CHECK(std::filesystem::exists(dir / "Piano-Left take 3.mid"));
  CHECK(std::filesystem::exists(dir / "Piano-Left take 4.mid"));
  const auto again = loadReel(dir);
  REQUIRE(again);
  REQUIRE(again->tracks[0].takes.size() == 2);
  CHECK(again->tracks[0].takes[1].pre == doctest::Approx(2.0));
  CHECK(again->tracks[0].events == tracks[0].events);
  // A reel from before MIDI tracks had a name in reel.json: the name its file was given.
  {
    const auto text = tormix::platform::readFile(dir / "reel.json");
    REQUIRE(text);
    auto j = nlohmann::json::parse(*text);
    j["tracks"][0].erase("name");
    REQUIRE(tormix::platform::writeFileAtomic(dir / "reel.json", j.dump()));
    const auto old = loadReel(dir);
    REQUIRE(old);
    CHECK(old->tracks[0].name == "Piano-Left");
  }
  tracks[0].takes.clear();
  // A track emptied (undo) loses its file on the next save.
  tracks[0].events.clear();
  REQUIRE(saveReel(dir, tracks, names));
  CHECK_FALSE(std::filesystem::exists(dir / "Piano-Left.mid"));
  CHECK(listReels(dir.parent_path()).size() >= 1);
  std::filesystem::remove_all(dir);
}

#if !defined(_WIN32)
TEST_CASE("reel: the list skips a folder it may not look into - no exception") {
  const auto root = tormix::test::tempPath("tormix-test-reels");
  std::filesystem::remove_all(root);
  std::vector<TapeTrack> tracks;
  tracks.push_back({.id = "t1", .events = {{1.0, Message::noteOn(1, 60, 100)}, {2.0, Message::noteOff(1, 60)}}});
  REQUIRE(saveReel(root / "Song", tracks, [](const std::string&) { return std::string("Piano"); }));
  // Another user's folder next to it (as in /tmp): its contents can't be looked at.
  const auto closed = root / "closed";
  std::filesystem::create_directories(closed);
  std::filesystem::permissions(closed, std::filesystem::perms::none);
  std::vector<std::filesystem::path> reels;
  CHECK_NOTHROW(reels = listReels(root));
  REQUIRE(reels.size() == 1);
  CHECK(reels[0].filename() == "Song");
  std::filesystem::permissions(closed, std::filesystem::perms::owner_all);
  std::filesystem::remove_all(root);
}
#endif

TEST_CASE("reel: a take's first note at its very start survives saving (ARMED, pre-roll) - a missing take file costs that take") {
  const auto dir = tormix::test::tempPath("tormix-test-reel-grid");
  std::filesystem::remove_all(dir);
  std::vector<TapeTrack> tracks(1);
  tracks[0].id = "t1";
  for (const double start : {1.0004, 2.0006, 3.0005}) {  // rounds down, up, half
    tracks[0].takes = {{1, start, start + 1.0, start, {{start, Message::noteOn(1, 60, 100)}, {start + 0.5, Message::noteOff(1, 60)}}}};
    flatten(tracks[0]);
    REQUIRE(tracks[0].events.size() == 2);
    REQUIRE(saveReel(dir, tracks, [](const std::string&) { return std::string("Piano"); }));
    const auto reel = loadReel(dir);
    REQUIRE(reel);
    CHECK(reel->problems.empty());
    CHECK(reel->tracks[0].events.size() == 2);
  }
  std::filesystem::remove(dir / "Piano take 1.mid");
  const auto broken = loadReel(dir);
  REQUIRE(broken);
  CHECK(broken->problems.size() == 1);
  // A reel.json with a field of the wrong type is reported, not a crash.
  { std::ofstream(dir / "reel.json") << R"({"tracks":[{"id":"t1","takes":[{"id":"x"}]}]})"; }
  CHECK_FALSE(loadReel(dir));
  std::filesystem::remove_all(dir);
}

TEST_CASE("loop: play goes round between the markers") {
  Tape tape;
  auto& t = tape.ensure("piano");
  t.events = {{1.5, Message::noteOn(1, 60, 100)}, {1.8, Message::noteOff(1, 60)}, {5.0, Message::noteOn(1, 62, 100)}, {5.1, Message::noteOff(1, 62)}};
  tape.setLeft(1.0);
  tape.setRight(3.0);
  tape.setLoop(true);
  CHECK(tape.looping());
  std::vector<TapeOut> out;
  tape.locate(1.0, 0.0, out);
  tape.play(0.0);
  out = playUntil(tape, 0.0, 5.0);  // 5 s of playing: 2.5 times round the 2 s loop
  CHECK(noteOns(out) == 3);         // the note at 1.5 s each time round, never the one at 5 s
  CHECK(tape.position(5.0) == doctest::Approx(2.0).epsilon(0.01));
  // Started after the right marker: plays on, no loop.
  tape.locate(4.0, 10.0, out);
  out = playUntil(tape, 10.0, 11.5);
  CHECK(noteOns(out) == 1);
}

TEST_CASE("loop: markers swap when set the wrong way round - loop off without a range") {
  Tape tape;
  tape.setRight(2.0);
  tape.setLeft(5.0);
  CHECK(tape.markers().left == doctest::Approx(2.0));
  CHECK(tape.markers().right == doctest::Approx(5.0));
  Tape empty;
  empty.setLoop(true);
  CHECK_FALSE(empty.looping());
}

TEST_CASE("tape: a track marked while recording joins the take from there, unmarked leaves it") {
  Tape tape;
  tape.ensure("piano");  // not marked when Record is pressed
  tape.ensure("bass");
  {
    std::vector<TapeOut> o;
    tape.record(0.0, o);  // nothing marked: it records all the same
    CHECK(tape.recording());
    tape.pause(0.0, o);
    CHECK_FALSE(tape.canUndo());  // nothing recorded, nothing to undo
  }
  tape.ensure("bass").record = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  REQUIRE(tape.recording());
  tape.input("piano", Message::noteOn(1, 60, 100), 1.0);  // not marked yet: not recorded
  tape.input("piano", Message::noteOff(1, 60), 1.5);
  tape.setRecord("piano", true, 2.0);
  tape.input("piano", Message::noteOn(1, 62, 100), 3.0);
  tape.input("piano", Message::noteOff(1, 62), 3.5);
  tape.input("bass", Message::noteOn(2, 36, 100), 3.0);
  tape.input("bass", Message::noteOff(2, 36), 3.2);
  tape.setRecord("bass", false, 4.0);  // unmarked: its take ends here
  tape.input("bass", Message::noteOn(2, 38, 100), 5.0);
  tape.input("bass", Message::noteOff(2, 38), 5.2);
  tape.pause(6.0, out);
  const auto* p = tape.track("piano");
  REQUIRE(p->takes.size() == 1);
  CHECK(p->takes[0].begin == doctest::Approx(2.0));
  CHECK(p->takes[0].end == doctest::Approx(6.0));
  REQUIRE(p->events.size() == 2);
  CHECK(p->events[0].msg.note() == 62);
  CHECK(p->record);
  const auto* b = tape.track("bass");
  REQUIRE(b->takes.size() == 1);
  CHECK(b->takes[0].begin == doctest::Approx(0.0));
  CHECK(b->takes[0].end == doctest::Approx(4.0));
  REQUIRE(b->events.size() == 2);  // the note after 4 s isn't in it
  CHECK(b->events[0].msg.note() == 36);
  CHECK_FALSE(b->record);
}

TEST_CASE("clips: recordings over each other make one clip, a lane each - apart, a clip each") {
  Tape tape;
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  auto take = [&](double at, double len, int note) {
    tape.locate(at, 100.0 + at, out);
    tape.record(100.0 + at, out);
    tape.input("piano", Message::noteOn(1, note, 100), 100.2 + at);
    tape.input("piano", Message::noteOff(1, note), 100.4 + at);
    tape.pause(100.0 + at + len, out);
  };
  take(0.0, 4.0, 60);
  take(1.0, 2.0, 62);   // over the first: its take 2
  take(10.0, 2.0, 64);  // apart: a clip of its own
  take(2.0, 1.0, 65);   // over the first again: take 3
  const auto& k = tape.track("piano")->takes;
  REQUIRE(k.size() == 4);
  CHECK(k[0].clip == k[1].clip);
  CHECK(k[0].lane == 1);
  CHECK(k[1].lane == 2);
  CHECK(k[2].clip != k[0].clip);
  CHECK(k[2].lane == 1);
  CHECK(k[3].clip == k[0].clip);
  CHECK(k[3].lane == 3);
}

TEST_CASE("clips: a loop's passes are one clip, a take lane each") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.setLeft(0.0);
  tape.setRight(2.0);
  tape.setLoop(true);
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  playUntil(tape, 0.0, 6.5);  // three passes and a bit
  tape.pause(6.5, out);
  // Only passes with notes make takes on a MIDI track: play in each.
  Tape t2;
  t2.ensure("piano").record = true;
  t2.setLeft(0.0);
  t2.setRight(2.0);
  t2.setLoop(true);
  t2.record(0.0, out);
  for (int pass = 0; pass < 3; ++pass) {
    playUntil(t2, pass * 2.0, pass * 2.0 + 0.5);
    t2.input("piano", Message::noteOn(1, 60 + pass, 100), pass * 2.0 + 0.5);
    t2.input("piano", Message::noteOff(1, 60 + pass), pass * 2.0 + 0.7);
    playUntil(t2, pass * 2.0 + 0.5, pass * 2.0 + 2.1);
  }
  t2.pause(6.2, out);
  const auto& k = t2.track("piano")->takes;
  REQUIRE(k.size() == 3);
  for (int i = 0; i < 3; ++i) {
    CHECK(k[i].clip == k[0].clip);
    CHECK(k[i].lane == i + 1);
  }
}

TEST_CASE("clips: overdub silences what's under it only where it has notes - replace, all its span") {
  for (const bool overdub : {false, true}) {
    CAPTURE(overdub);
    Tape tape;
    tape.ensure("piano").record = true;
    std::vector<TapeOut> out;
    tape.record(0.0, out);  // the first take: notes at 1 s and 3 s
    tape.input("piano", Message::noteOn(1, 60, 100), 1.0);
    tape.input("piano", Message::noteOff(1, 60), 1.5);
    tape.input("piano", Message::noteOn(1, 62, 100), 3.0);
    tape.input("piano", Message::noteOff(1, 62), 3.5);
    tape.pause(4.0, out);
    tape.setOverdub(overdub);
    tape.locate(0.0, 10.0, out);
    tape.record(10.0, out);  // over all of it, playing only at 3 s
    tape.input("piano", Message::noteOn(1, 64, 100), 13.0);
    tape.input("piano", Message::noteOff(1, 64), 13.5);
    tape.pause(14.0, out);
    std::vector<int> notes;
    for (const auto& e : tape.track("piano")->events)
      if (e.msg.isNoteOn()) notes.push_back(e.msg.note());
    if (overdub) CHECK(notes == std::vector<int>{60, 64});  // the first take's note at 1 s stays
    else CHECK(notes == std::vector<int>{64});
    CHECK(tape.track("piano")->takes[1].overdub == overdub);
  }
}

TEST_CASE("clips: a whole clip, or one take, moves - in time, to another lane, to another track") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.ensure("bass");
  auto& vox = tape.ensure("vox");
  vox.audio = true;
  std::vector<TapeOut> out;
  auto take = [&](double at, int note) {
    tape.locate(at, 100.0 + at, out);
    tape.record(100.0 + at, out);
    tape.input("piano", Message::noteOn(1, note, 100), 100.5 + at);
    tape.input("piano", Message::cc(1, 1, 90), 100.6 + at);  // control data, in the take
    tape.input("piano", Message::noteOff(1, note), 100.8 + at);
    tape.pause(101.0 + at, out);
  };
  take(0.0, 60);
  take(0.0, 62);  // the same clip, lane 2
  take(4.0, 64);  // a clip of its own
  const auto* p = tape.track("piano");
  REQUIRE(p->takes.size() == 3);
  const int clip = p->takes[0].clip, second = p->takes[1].id, lone = p->takes[2].id;
  // One take to lane 1 of its clip: it swaps with the take there.
  CHECK(tape.moveTakeTo("piano", second, "piano", 1, 0.0));
  CHECK(p->takes[0].lane == 2);
  CHECK(p->takes[1].lane == 1);
  // One take to another track, a second later: its control data goes with it.
  CHECK(tape.moveTakeTo("piano", lone, "bass", 0, 1.0));
  REQUIRE(tape.track("bass")->takes.size() == 1);
  CHECK(tape.track("bass")->takes[0].begin == doctest::Approx(5.0));
  CHECK(tape.track("bass")->takes[0].lane == 1);
  REQUIRE(tape.track("bass")->events.size() == 3);
  CHECK(tape.track("bass")->events[1].msg == Message::cc(1, 1, 90));
  // The whole clip to bass: both takes, lanes kept, a clip of its own there.
  CHECK(tape.moveClip("piano", clip, "bass", 0.0));
  CHECK(tape.track("piano")->takes.empty());
  CHECK(tape.track("piano")->events.empty());
  REQUIRE(tape.track("bass")->takes.size() == 3);
  CHECK(tape.track("bass")->takes[1].clip == tape.track("bass")->takes[2].clip);
  CHECK(tape.track("bass")->takes[1].clip != tape.track("bass")->takes[0].clip);
  // MIDI to audio: no. Undo: back as it was.
  CHECK_FALSE(tape.moveClip("bass", tape.track("bass")->takes[0].clip, "vox", 0.0));
  tape.undo(200.0, out);
  tape.undo(200.0, out);
  tape.undo(200.0, out);
  CHECK(tape.track("piano")->takes.size() == 3);
  CHECK(tape.track("bass")->takes.empty());
}

TEST_CASE("clips: takes from before clips are grouped when the reel opens") {
  Tape tape;
  TapeTrack t{.id = "piano"};
  t.takes.push_back({1, 0.0, 4.0, 0.0, {}});
  t.takes.push_back({2, 1.0, 3.0, 1.0, {}});
  t.takes.push_back({3, 8.0, 9.0, 8.0, {}});
  tape.setTracks({t});
  const auto& k = tape.track("piano")->takes;
  CHECK(k[0].clip == k[1].clip);
  CHECK(k[1].lane == 2);
  CHECK(k[2].clip != k[0].clip);
  CHECK(k[2].lane == 1);
}

namespace {
// A clip on "piano" with two takes over 0..4 s: take 1 plays 60 at 1 s and 62 at 3 s (a
// pedal pressed at 0.8, let go at 3.8), take 2 plays 64 at 1 s and 65 at 3 s.
Tape twoTakes() {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.ensure("bass");
  tape.ensure("organ");
  std::vector<TapeOut> out;
  auto take = [&](double wall, std::array<int, 2> notes, bool pedal) {
    tape.locate(0.0, wall, out);
    tape.record(wall, out);
    if (pedal) tape.input("piano", Message::cc(1, 64, 127), wall + 0.8);
    tape.input("piano", Message::noteOn(1, notes[0], 100), wall + 1.0);
    tape.input("piano", Message::noteOff(1, notes[0]), wall + 2.5);  // past 2 s
    tape.input("piano", Message::noteOn(1, notes[1], 100), wall + 3.0);
    tape.input("piano", Message::noteOff(1, notes[1]), wall + 3.5);
    if (pedal) tape.input("piano", Message::cc(1, 64, 0), wall + 3.8);
    tape.pause(wall + 4.0, out);
  };
  take(100.0, {60, 62}, true);
  take(200.0, {64, 65}, false);
  return tape;
}
std::vector<int> notesOf(const std::vector<TapeEvent>& events) {
  std::vector<int> n;
  for (const auto& e : events)
    if (e.msg.isNoteOn()) n.push_back(e.msg.note());
  return n;
}
}  // namespace

TEST_CASE("segments: copy keeps the notes that start in them, with their ends - paste is new takes") {
  Tape tape = twoTakes();
  const std::vector<TapeSegment> segs{{"piano", 1, 0.5, 2.0}, {"piano", 2, 2.0, 4.0}};
  const auto c = tape.copySegments(segs, {"piano"});
  REQUIRE(c.pieces.size() == 2);
  CHECK(c.tracks() == 1);
  CHECK(c.pieces[0].from == doctest::Approx(0.0));  // from the first segment's start
  CHECK(c.pieces[0].lane == 1);
  // 60 with its Note Off at 2.5 (after the segment), the pedal press and its release at the end.
  CHECK(notesOf(c.pieces[0].events) == std::vector<int>{60});
  CHECK(c.pieces[0].events.back().msg == Message::cc(1, 64, 0));
  CHECK(c.pieces[0].events.size() == 4);
  CHECK(notesOf(c.pieces[1].events) == std::vector<int>{65});
  CHECK(c.pieces[1].from == doctest::Approx(1.5));
  // Pasted on bass at 10 s: new takes, lanes kept, one clip, nothing merged.
  CHECK(tape.paste(c, {"bass"}, 10.0));
  const auto* b = tape.track("bass");
  REQUIRE(b->takes.size() == 2);
  CHECK(b->takes[0].begin == doctest::Approx(10.0));
  CHECK(b->takes[0].end == doctest::Approx(12.0));  // its note ends at 12.0
  CHECK(b->takes[1].begin == doctest::Approx(11.5));
  CHECK(b->takes[0].lane == 1);
  CHECK(b->takes[1].lane == 2);
  CHECK(b->takes[0].clip == b->takes[1].clip);
  CHECK(notesOf(b->events) == std::vector<int>{60, 65});
  CHECK(tape.track("piano")->takes.size() == 2);  // the copy left it as it was
  std::vector<TapeOut> out;
  tape.undo(300.0, out);
  CHECK(tape.track("bass")->takes.empty());
}

TEST_CASE("segments: copied from two tracks, pasted onto as many, going down") {
  Tape tape = twoTakes();
  std::vector<TapeOut> out;
  tape.ensure("bass").record = true;
  tape.track("piano")->record = false;
  tape.locate(0.0, 300.0, out);
  tape.record(300.0, out);
  tape.input("bass", Message::noteOn(2, 36, 100), 301.0);
  tape.input("bass", Message::noteOff(2, 36), 301.2);
  tape.pause(302.0, out);
  // Bass comes before piano in the view.
  const auto c = tape.copySegments({{"piano", 1, 0.0, 2.0}, {"bass", 1, 0.0, 2.0}}, {"bass", "piano"});
  REQUIRE(c.pieces.size() == 2);
  CHECK(c.tracks() == 2);
  CHECK(c.pieces[0].track == 1);  // piano: the second copied track
  CHECK(c.pieces[1].track == 0);
  CHECK(tape.paste(c, {"organ"}, 20.0));  // only one target: the rest is left out
  CHECK(notesOf(tape.track("organ")->events) == std::vector<int>{36});
  CHECK(tape.paste(c, {"organ", "bass"}, 40.0));
  CHECK(notesOf(tape.track("bass")->events) == std::vector<int>{36, 60});
}

TEST_CASE("segments: delete takes out what's in them, the rest of the take stays") {
  Tape tape = twoTakes();
  CHECK(tape.deleteSegments({{"piano", 2, 2.0, 4.0}}));
  const auto& k = tape.track("piano")->takes;
  CHECK(notesOf(k[1].events) == std::vector<int>{64});
  CHECK(k[1].begin == doctest::Approx(0.0));
  CHECK(k[1].end == doctest::Approx(4.0));
  CHECK(notesOf(k[0].events) == std::vector<int>{60, 62});
  CHECK_FALSE(tape.deleteSegments({{"piano", 2, 2.0, 4.0}}));  // nothing left there
  // The pedal pressed in a segment goes with its release; a note started before stays whole.
  CHECK(tape.deleteSegments({{"piano", 1, 0.5, 2.0}}));
  CHECK(notesOf(k[0].events) == std::vector<int>{62});
  for (const auto& e : k[0].events) CHECK_FALSE(e.msg.type() == Type::ControlChange);
}

TEST_CASE("segments: Combine makes the clip's segments its one take, the comp - the rest goes") {
  Tape tape = twoTakes();
  const int clip = tape.track("piano")->takes[0].clip;
  CHECK(tape.combine("piano", clip, {{"piano", 1, 0.0, 2.0}, {"piano", 2, 2.0, 4.0}}));
  const auto* p = tape.track("piano");
  REQUIRE(p->takes.size() == 1);
  CHECK(p->takes[0].lane == 1);
  CHECK(p->takes[0].clip == clip);
  CHECK(p->takes[0].begin == doctest::Approx(0.0));
  CHECK(p->takes[0].end == doctest::Approx(4.0));
  CHECK(notesOf(p->takes[0].events) == std::vector<int>{60, 65});
  CHECK(notesOf(p->events) == std::vector<int>{60, 65});
  CHECK_FALSE(tape.combine("piano", clip, {{"piano", 3, 0.0, 4.0}}));  // no take there
  std::vector<TapeOut> out;
  tape.undo(300.0, out);
  CHECK(tape.track("piano")->takes.size() == 2);
}

TEST_CASE("segments: Set as comp keeps that take on lane 1, the clip's others go") {
  Tape tape = twoTakes();
  const auto& k = tape.track("piano")->takes;
  const int first = k[0].id, second = k[1].id;
  CHECK(tape.setComp("piano", second));
  REQUIRE(k.size() == 1);
  CHECK(k[0].id == second);
  CHECK(k[0].lane == 1);
  CHECK(notesOf(tape.track("piano")->events) == std::vector<int>{64, 65});
  CHECK_FALSE(tape.setComp("piano", second));  // already the clip
  CHECK_FALSE(tape.setComp("piano", first));
}

TEST_CASE("loop: recording in a loop makes a take each time round") {
  Tape tape;
  tape.ensure("piano").record = true;
  tape.setLeft(0.0);
  tape.setRight(2.0);
  tape.setLoop(true);
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  playUntil(tape, 0.0, 0.4);
  tape.input("piano", Message::noteOn(1, 60, 100), 0.5);
  tape.input("piano", Message::noteOff(1, 60), 0.7);
  playUntil(tape, 0.4, 2.4);  // round once
  tape.input("piano", Message::noteOn(1, 64, 100), 2.5);  // at 0.5 on the tape again
  tape.input("piano", Message::noteOff(1, 64), 2.7);
  playUntil(tape, 2.4, 3.0);
  tape.pause(3.0, out);
  const auto* p = tape.track("piano");
  REQUIRE(p->takes.size() == 2);
  CHECK(p->takes[0].begin == doctest::Approx(0.0));
  CHECK(p->takes[0].end == doctest::Approx(2.0));
  CHECK(p->takes[1].begin == doctest::Approx(0.0));
  CHECK(p->takes[1].events[0].time == doctest::Approx(0.5).epsilon(0.01));
  // The newest plays on top: E where it covers, C after its end.
  REQUIRE(p->events.size() >= 2);
  CHECK(p->events[0].msg.note() == 64);
  CHECK(tape.canUndo());
}

TEST_CASE("reel: markers and loop are saved with the reel") {
  const auto dir = tormix::test::tempPath("tormix-test-reel-markers");
  std::filesystem::remove_all(dir);
  std::vector<TapeTrack> tracks{{.id = "t1", .events = {{1.0, Message::noteOn(1, 60, 100)}, {2.0, Message::noteOff(1, 60)}}}};
  REQUIRE(saveReel(dir, tracks, {}, TapeMarkers{1.5, 4.0, true}));
  const auto reel = loadReel(dir);
  REQUIRE(reel);
  CHECK(reel->markers == TapeMarkers{1.5, 4.0, true});
  std::filesystem::remove_all(dir);
}

namespace {
// Stands in for the audio recorder: says what it would have written.
struct FakeAudio : TapeAudio {
  std::vector<std::string> started;
  double at = -1;
  int n = 0;
  std::optional<double> caught;
  std::vector<std::pair<double, double>> sound;  // what armedSound() says
  void start(const std::vector<std::string>& tracks, double a, std::optional<double> from) override {
    started = tracks;
    at = a;
    caught = from;
  }
  std::vector<std::pair<double, double>> armedSound(const std::vector<std::string>&, double since) override {
    std::vector<std::pair<double, double>> out;
    for (const auto& [a, b] : sound)
      if (b >= since) out.emplace_back(std::max(a, since), b);
    return out;
  }
  std::vector<Written> stop() override {
    std::vector<Written> out;
    for (const auto& t : started) out.push_back({t, t + "-" + std::to_string(++n) + ".wav", at});
    started.clear();
    return out;
  }
};
}  // namespace

TEST_CASE("loop: recording from the left marker with a pre-roll - every pass a take, audio too") {
  Tape tape;
  FakeAudio audio;
  tape.setAudio(&audio);
  tape.ensure("piano").record = true;
  auto& vox = tape.ensure("in:q:1");
  vox.audio = true;
  vox.record = true;
  tape.setLeft(2.0);
  tape.setRight(6.0);
  tape.setLoop(true);
  tape.setPreRoll(2.0);
  std::vector<TapeOut> out;
  tape.locate(2.0, 0.0, out);
  tape.record(0.0, out);  // the pre-roll from 0:00, then the first pass at 0:02
  double wall = 0;
  for (int pass = 0; pass < 3; ++pass) {
    const double at = 2.0 + 4.0 * pass + 1.0;  // a second into each pass (the first after the pre-roll)
    playUntil(tape, wall, at);
    tape.input("piano", Message::noteOn(1, 60 + pass, 100), at);
    tape.input("piano", Message::noteOff(1, 60 + pass), at + 0.5);
    wall = at;
  }
  playUntil(tape, wall, 16.0);  // halfway into the fourth pass
  tape.pause(16.0, out);
  const auto* p = tape.track("piano");
  REQUIRE(p->takes.size() == 3);  // the fourth pass played nothing
  for (int i = 0; i < 3; ++i) {
    INFO("take " << i + 1);
    REQUIRE(!p->takes[i].events.empty());
    CHECK(p->takes[i].events[0].msg.note() == 60 + i);
    CHECK(p->takes[i].events[0].time == doctest::Approx(3.0).epsilon(0.01));
  }
  const auto* v = tape.track("in:q:1");
  REQUIRE(v->takes.size() == 4);  // audio: every pass, the stopped one too
  for (const auto& k : v->takes) CHECK(!k.file.empty());
  CHECK(v->takes[0].begin == doctest::Approx(2.0));
  CHECK(v->takes[0].end == doctest::Approx(6.0));
}


TEST_CASE("audio: an audio track records a take with its file - newer takes cover older ones") {
  Tape tape;
  FakeAudio audio;
  tape.setAudio(&audio);
  auto& vox = tape.ensure("in:q:1");
  vox.audio = true;
  vox.record = true;
  std::vector<TapeOut> out;
  tape.locate(1.0, 0.0, out);
  tape.record(0.0, out);
  CHECK(audio.started == std::vector<std::string>{"in:q:1"});
  CHECK(audio.at == doctest::Approx(1.0));
  playUntil(tape, 0.0, 3.0);
  tape.pause(3.0, out);
  const auto* t = tape.track("in:q:1");
  REQUIRE(t->takes.size() == 1);
  CHECK(t->takes[0].file == "in:q:1-1.wav");
  CHECK(t->takes[0].begin == doctest::Approx(1.0));
  CHECK(t->takes[0].end == doctest::Approx(4.0).epsilon(0.01));
  CHECK(tape.length() >= 3.9);
  // A second take over the middle: the first plays around it.
  tape.locate(2.0, 10.0, out);
  tape.record(10.0, out);
  playUntil(tape, 10.0, 11.0);
  tape.pause(11.0, out);
  const auto pieces = audioPieces(*tape.track("in:q:1"));
  REQUIRE(pieces.size() == 3);
  CHECK(pieces[0].file == "in:q:1-1.wav");
  CHECK(pieces[0].to == doctest::Approx(2.0));
  CHECK(pieces[1].file == "in:q:1-2.wav");
  CHECK(pieces[1].fileStart == doctest::Approx(2.0));
  CHECK(pieces[2].file == "in:q:1-1.wav");
  CHECK(pieces[2].fileStart == doctest::Approx(1.0));  // the same file, further in
  // Undo takes it away again.
  tape.undo(12.0, out);
  CHECK(audioPieces(*tape.track("in:q:1")).size() == 1);
  // A take cut in two still plays as one piece (no fade at the cut).
  const int id = tape.track("in:q:1")->takes[0].id;
  REQUIRE(tape.cutTake("in:q:1", id, 2.5));
  CHECK(tape.track("in:q:1")->takes.size() == 2);
  const auto cut = audioPieces(*tape.track("in:q:1"));
  REQUIRE(cut.size() == 1);
  CHECK(cut[0].from == doctest::Approx(1.0));
  CHECK(cut[0].to == doctest::Approx(4.0).epsilon(0.01));
}

TEST_CASE("audio: a pre-roll pickup before 0:00 moves the reel, and the audio recorded with it") {
  Tape tape;
  FakeAudio audio;
  tape.setAudio(&audio);
  tape.ensure("piano").record = true;
  auto& vox = tape.ensure("in:q:1");
  vox.audio = true;
  vox.record = true;
  tape.setMarkers({.left = 4.0, .right = 8.0});
  tape.setPreRoll(2.0);
  std::vector<TapeOut> out;
  tape.record(100.0, out);
  CHECK(audio.at == doctest::Approx(-2.0));  // the file starts with the pre-roll
  tape.input("piano", Message::noteOn(1, 55, 90), 101.5);  // half a second before 0:00
  tape.input("piano", Message::noteOff(1, 55), 101.8);
  tape.pause(103.0, out);
  // The reel moves a whole bar (2 s): the pickup lands at 1.5 s.
  CHECK(tape.track("piano")->events.front().time == doctest::Approx(1.5));
  // What was heard at 101.5 is 1.5 s into the file, and now at 1.5 s: the file starts at 0:00.
  REQUIRE(tape.track("in:q:1")->takes.size() == 1);
  CHECK(tape.track("in:q:1")->takes[0].fileStart == doctest::Approx(0.0));
  CHECK(tape.markers().left == doctest::Approx(6.0));
}

TEST_CASE("audio: stopped during the count-in, an audio track gets no take") {
  Tape tape;
  FakeAudio audio;
  tape.setAudio(&audio);
  auto& vox = tape.ensure("in:q:1");
  vox.audio = true;
  vox.record = true;
  tape.setPreRoll(2.0);
  std::vector<TapeOut> out;
  tape.locate(5.0, 0.0, out);
  tape.record(100.0, out);
  tape.pause(101.0, out);  // a second before the punch-in
  CHECK(audio.started.empty());  // the recorder was stopped all the same
  CHECK(tape.track("in:q:1")->takes.empty());
  CHECK_FALSE(tape.canUndo());
  // Past the punch-in it is a take, from the punch-in.
  tape.locate(5.0, 200.0, out);
  tape.record(200.0, out);
  tape.pause(203.0, out);
  REQUIRE(tape.track("in:q:1")->takes.size() == 1);
  CHECK(tape.track("in:q:1")->takes[0].begin == doctest::Approx(5.0));
}

TEST_CASE("audio: ARMED starts a marked audio track's take where it began to sound") {
  Tape tape;
  FakeAudio audio;
  tape.setAudio(&audio);
  auto& vox = tape.ensure("in:q:1");
  vox.audio = true;
  vox.record = true;
  std::vector<TapeOut> out;
  tape.locate(30.0, 0.0, out);
  tape.setArmed(true, 0.0);
  // Sung from 6 to 7.5, then again from 10 (after a silence): the take starts at 10.
  audio.sound = {{6.0, 7.5}, {10.0, 13.9}};
  tape.record(14.0, out);
  REQUIRE(audio.caught);
  CHECK(*audio.caught == doctest::Approx(10.0));
  CHECK(audio.at == doctest::Approx(30.0));
  audio.at = 26.0;  // the file's first sample: where it was sung
  tape.pause(16.0, out);
  const auto& k = tape.track("in:q:1")->takes.back();
  CHECK(k.begin == doctest::Approx(26.0));
  CHECK(k.pre == doctest::Approx(30.0));
  CHECK(k.end == doctest::Approx(32.0));
  // The caught part can go on its own, as on a MIDI take.
  REQUIRE(tape.deletePre("in:q:1", k.id));
  CHECK(tape.track("in:q:1")->takes.back().begin == doctest::Approx(30.0));

  // MIDI and audio together: the take starts where the first of them began.
  tape.input("piano", Message::noteOn(1, 60, 100), 21.0);
  tape.input("piano", Message::noteOff(1, 60), 22.0);
  audio.sound = {{19.5, 23.0}};
  tape.record(24.0, out);
  REQUIRE(audio.caught);
  CHECK(*audio.caught == doctest::Approx(19.5));
  tape.pause(25.0, out);
  // Not ARMED: nothing caught.
  tape.setArmed(false, 26.0);
  tape.record(30.0, out);
  CHECK_FALSE(audio.caught);
  tape.pause(31.0, out);
}

TEST_CASE("smf: every MIDI track in one format 1 file (export)") {
  std::vector<SmfTrack> tracks{{"Piano", {{0.0, {{0x90, 60, 100}}}, {0.5, {{0x80, 60, 0}}}}},
                               {"Strings", {{1.25, {{0x91, 64, 80}}}, {2.0, {{0x81, 64, 0}}}}}};
  const auto bytes = writeSmf(tracks);
  REQUIRE(bytes.size() > 14);
  CHECK(bytes[9] == 1);   // format 1
  CHECK(bytes[11] == 3);  // a tempo track, then one per track
  // The names are there, in order.
  const std::string text(bytes.begin(), bytes.end());
  CHECK(text.find("Piano") < text.find("Strings"));
  const auto back = readSmf(bytes);
  REQUIRE(back);
  REQUIRE(back->size() == 4);
  CHECK((*back)[2].time == doctest::Approx(1.25));
  CHECK((*back)[2].msg.bytes == std::vector<std::uint8_t>{0x91, 64, 80});
  CHECK((*back)[3].time == doctest::Approx(2.0));
}

TEST_CASE("reel: audio takes are saved with their files") {
  const auto dir = tormix::test::tempPath("tormix-test-reel-audio");
  std::filesystem::remove_all(dir);
  std::vector<TapeTrack> tracks{{.id = "in:q:1", .audio = true, .name = "Vocal", .volumeDb = -6.5, .pan = 0.25}};
  TapeTake take{.id = 1, .begin = 1.0, .end = 3.0, .pre = 1.0};
  take.file = "Vocal-1.wav";
  take.fileStart = 0.5;
  tracks[0].takes.push_back(take);
  REQUIRE(saveReel(dir, tracks, {}));
  const auto reel = loadReel(dir);
  REQUIRE(reel);
  REQUIRE(reel->tracks[0].takes.size() == 1);
  CHECK(reel->tracks[0].takes[0].file == "Vocal-1.wav");
  CHECK(reel->tracks[0].takes[0].fileStart == doctest::Approx(0.5));
  CHECK(reel->tracks[0].takes[0].end == doctest::Approx(3.0));
  CHECK(reel->tracks[0].volumeDb == doctest::Approx(-6.5));
  CHECK(reel->tracks[0].pan == doctest::Approx(0.25));
  std::filesystem::remove_all(dir);
}

TEST_CASE("dawproject: MIDI and audio tracks, lined up, in a zip Cubase reads") {
  const auto dir = tormix::test::tempPath("tormix-test-dawproject");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  { std::ofstream(dir / "Vocal-1.wav", std::ios::binary) << std::string(1000, 'x'); }
  std::vector<TapeTrack> tracks(2);
  tracks[0].id = "piano";
  tracks[0].events = {{1.0, {{0x90, 60, 127}}}, {1.5, {{0xB0, 64, 127}}}, {2.0, {{0x80, 60, 64}}}, {2.5, {{0xE0, 0x00, 0x40}}}};
  tracks[1] = {.id = "in:q:1", .audio = true, .name = "Vocal & Co", .mute = true, .volumeDb = -6.0, .pan = 0.5};
  TapeTake take{.id = 1, .begin = 3.0, .end = 5.0, .pre = 3.0};
  take.file = "Vocal-1.wav";
  take.fileStart = 2.5;
  tracks[1].takes.push_back(take);
  tracks.push_back({.id = "empty"});  // nothing on it: left out
  DawExport e{.title = "My reel", .application = "Tormix", .version = "0.3.0", .tracks = tracks, .masterDb = 0};
  e.nameOf = [](const std::string& id) { return id == "piano" ? std::string("Piano") : id; };
  e.colorOf = [](const std::string& id) { return id == "piano" ? 0xFF8800u : 0u; };
  e.folder = dir;
  e.audioFile = [](const std::string&) { return DawAudioFile{1, 48000, 3.0}; };
  const auto p = dawProjectXml(e);
  REQUIRE(p);
  const auto& x = p->xml;
  if (const char* out = std::getenv("TORMIX_DAWPROJECT_XML")) std::ofstream(out) << x;
  CHECK(x.find("name=\"Piano\" color=\"#ff8800\"") != std::string::npos);
  CHECK(x.find("name=\"Vocal &amp; Co\"") != std::string::npos);
  CHECK(x.find("empty") == std::string::npos);
  // The note: at 1.0 s = beat 2, the clip starts there; a second long = 2 beats.
  CHECK(x.find("<Clip time=\"2.000000\"") != std::string::npos);
  CHECK(x.find("<Note time=\"0.000000\" duration=\"2.000000\" channel=\"0\" key=\"60\" vel=\"1.000000\"") != std::string::npos);
  CHECK(x.find("controller=\"64\"") != std::string::npos);
  CHECK(x.find("<RealPoint time=\"1.000000\" value=\"1.000000\" interpolation=\"hold\"/>") != std::string::npos);
  CHECK(x.find("expression=\"pitchBend\"") != std::string::npos);
  // The audio: at 3 s = beat 6, 2 s long, from half a second into its file; -6 dB, muted.
  CHECK(x.find("<Clip time=\"6.000000\" duration=\"4.000000\" playStart=\"1.000000\"") != std::string::npos);
  CHECK(x.find("<File path=\"audio/Vocal-1.wav\"/>") != std::string::npos);
  CHECK(x.find("<Warp time=\"6.000000\" contentTime=\"3.000000\"/>") != std::string::npos);
  CHECK(x.find("value=\"0.501187\"") != std::string::npos);  // -6 dB linear
  CHECK(x.find("<Mute value=\"true\"") != std::string::npos);
  CHECK(x.find("role=\"master\"") != std::string::npos);
  CHECK(p->audioFiles == std::vector<std::string>{"Vocal-1.wav"});

  const auto file = dir / "My reel.dawproject";
  REQUIRE(writeDawProject(file, e));
  std::ifstream f(file, std::ios::binary);
  const std::string zip((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  f.close();  // Windows can't remove a folder with an open file in it
  CHECK(zip.substr(0, 4) == std::string("PK\x03\x04", 4));
  CHECK(zip.find("project.xml") != std::string::npos);
  CHECK(zip.find("audio/Vocal-1.wav") != std::string::npos);
  CHECK(zip.find(std::string(1000, 'x')) != std::string::npos);
  if (!std::getenv("TORMIX_DAWPROJECT_XML")) std::filesystem::remove_all(dir);
}

TEST_CASE("tempo: a guide for bars, beats and exports") {
  TapeTempo t{.bpm = 90, .beats = 3, .unit = 4};
  CHECK(t.beatSeconds(0) == doctest::Approx(60.0 / 90));
  CHECK(t.barBeat(0.0) == std::pair{1, 1});
  CHECK(t.barBeat(t.beatSeconds(0) * 4 + 0.01) == std::pair{2, 2});  // beat 5 = bar 2, beat 2
  CHECK(t.barBeat(-0.01).first == 0);                                  // a pre-roll before 0:00
  TapeTempo eighth{.bpm = 120, .beats = 6, .unit = 8};
  CHECK(eighth.beatSeconds(0) == doctest::Approx(0.25));  // an eighth at 120 quarter notes a minute

  // The MIDI file: tempo and time signature, ticks from the tempo (500 a beat).
  const auto bytes = writeSmf(std::vector<SmfTrack>{{"P", {{1.0, {{0x90, 60, 100}}}, {2.0, {{0x80, 60, 0}}}}}}, t);
  const std::string s(bytes.begin(), bytes.end());
  CHECK(s.find(std::string("\xFF\x51\x03\x0A\x2C\x2B", 6)) != std::string::npos);  // 666667 us = 90 BPM
  CHECK(s.find(std::string("\xFF\x58\x04\x03\x02", 5)) != std::string::npos);      // 3/4
  const auto back = readSmf(bytes);
  REQUIRE(back);
  CHECK((*back)[0].time == doctest::Approx(1.0).epsilon(0.001));  // still at its second
  CHECK((*back)[1].time == doctest::Approx(2.0).epsilon(0.001));

  // Saved with the reel.
  const auto dir = tormix::test::tempPath("tormix-test-reel-tempo");
  std::filesystem::remove_all(dir);
  std::vector<TapeTrack> tracks{{.id = "p", .events = {{0.5, {{0x90, 60, 100}}}, {0.6, {{0x80, 60, 0}}}}}};
  const TapeTempo saved{.bpm = 97.5, .beats = 7, .unit = 8, .changes = {{5, 140, 4, 4}}, .bars = true, .click = true, .clickTrack = "drums",
                        .clickNote1 = 37, .clickDb = -12, .clickVelocity = 90};
  REQUIRE(saveReel(dir, tracks, {}, {}, 0, saved));
  const auto reel = loadReel(dir);
  REQUIRE(reel);
  CHECK(reel->tempo == saved);
  std::filesystem::remove_all(dir);

  // DAWproject: its tempo, and beats from it.
  DawExport e{.title = "t", .application = "Tormix", .version = "0", .tracks = tracks, .tempo = t};
  const auto p = dawProjectXml(e);
  REQUIRE(p);
  CHECK(p->xml.find("unit=\"bpm\" value=\"90.000000\"") != std::string::npos);
  CHECK(p->xml.find("<TimeSignature denominator=\"4\" numerator=\"3\"") != std::string::npos);
  CHECK(p->xml.find("<Clip time=\"0.750000\"") != std::string::npos);  // 0.5 s at 1.5 beats a second
}

#include "tormix/midi/midi_clock.hpp"

namespace {

// Runs the clock from `from` to `to` in 1 ms steps; what it sent, as status bytes (F2 with
// its position packed in: 0xF20000 | lsb << 8 | msb).
std::vector<std::uint32_t> runClock(MidiClock& c, const TapeTempo& tempo, double from, double to, bool playing = true) {
  std::vector<std::uint32_t> got;
  std::vector<Message> out;
  for (double t = from; t <= to + 1e-9; t += 0.001) {
    out.clear();
    c.update(playing, t, tempo, out);
    for (const auto& m : out)
      got.push_back(m.status() == 0xF2 ? 0xF20000u | (m.data1() << 8) | m.data2() : m.status());
  }
  return got;
}

std::ptrdiff_t count(const std::vector<std::uint32_t>& v, std::uint32_t s) { return std::count(v.begin(), v.end(), s); }

}  // namespace

TEST_CASE("midi clock: Start at bar 1, 24 a quarter note, Stop") {
  MidiClock c;
  TapeTempo tempo;  // 120 BPM 4/4: a clock every 1/48 s
  auto got = runClock(c, tempo, 0.0, 1.0);
  REQUIRE(got.size() >= 2);
  CHECK(got[0] == 0xFA);
  CHECK(got[1] == 0xF8);
  CHECK(count(got, 0xF8) == 49);  // 0 .. 1 s
  CHECK(count(got, 0xFB) == 0);
  std::vector<Message> out;
  c.update(false, 1.0, tempo, out);
  REQUIRE(out.size() == 1);
  CHECK(out[0].status() == 0xFC);
  out.clear();
  c.update(false, 1.0, tempo, out);
  CHECK(out.empty());  // Stop once
}

TEST_CASE("midi clock: started later, Song Position then Continue on the next 16th") {
  MidiClock c;
  TapeTempo tempo;
  auto got = runClock(c, tempo, 1.06, 1.2);
  REQUIRE(!got.empty());
  CHECK(got[0] == 0xF20900);  // 16th 9 (1.125 s)
  const auto cont = std::find(got.begin(), got.end(), 0xFBu);
  REQUIRE(cont != got.end());
  CHECK(std::count(got.begin(), cont, 0xF8u) == 3);  // clocks 51..53, then Continue before 54
  CHECK(*(cont + 1) == 0xF8);
  CHECK(count(got, 0xFA) == 0);
}

TEST_CASE("midi clock: a jump stops, moves and continues - a count-in before bar 1") {
  MidiClock c;
  TapeTempo tempo;
  runClock(c, tempo, 4.0, 4.5);
  std::vector<Message> out;
  c.update(true, 2.0, tempo, out);  // a loop going round to 2:00
  REQUIRE(out.size() >= 2);
  CHECK(out[0].status() == 0xFC);
  CHECK(out[1].status() == 0xF2);
  CHECK(out[1].data1() == 16);  // 2 s = 16 sixteenths
  CHECK(out.back().status() == 0xF8);
  CHECK(std::any_of(out.begin(), out.end(), [](const Message& m) { return m.status() == 0xFB; }));

  // A pre-roll from before 0:00: clocks first (devices lock), Start at 0:00.
  MidiClock d;
  auto got = runClock(d, tempo, -2.0, 0.5);
  const auto start = std::find(got.begin(), got.end(), 0xFAu);
  REQUIRE(start != got.end());
  CHECK(std::count(got.begin(), start, 0xF8u) == 96);  // a bar of 4/4 at 120: 2 s
  CHECK(count(got, 0xF2) == 0);

  // On the tempo map: from bar 3, 60 BPM (a quarter a second): 24 clocks a second there.
  TapeTempo map;
  map.set({3, 60, 4, 4});
  MidiClock e;
  auto slow = runClock(e, map, 4.0, 5.0);  // bar 3 starts at 4 s
  CHECK(count(slow, 0xF8) == 25);           // 4.0 .. 5.0 s, both ends
  REQUIRE(!slow.empty());
  CHECK(slow[0] == 0xF22000);  // Song Position 32 (16ths): bars 1-2 = 8 quarters
}

TEST_CASE("tempo map: markers at bars, sections, bars and beats across them") {
  TapeTempo t;  // 120 4/4: bars of 2 s
  t.set({5, 60, 3, 4});  // from bar 5: 60 BPM 3/4 (bars of 3 s)
  t.set({7, 120, 6, 8}); // from bar 7: 6/8 at 120 (eighths of 0.25 s, bars of 1.5 s)
  const auto secs = t.sections();
  REQUIRE(secs.size() == 3);
  CHECK(secs[1].start == doctest::Approx(8.0));
  CHECK(secs[1].firstBeat == 16);
  CHECK(secs[2].start == doctest::Approx(14.0));
  CHECK(secs[2].firstBeat == 22);
  CHECK(secs[2].firstQuarter == doctest::Approx(22.0));
  CHECK(t.timeOfBar(5) == doctest::Approx(8.0));
  CHECK(t.timeOfBar(8) == doctest::Approx(15.5));
  CHECK(t.barBeat(8.0) == std::pair{5, 1});
  CHECK(t.barBeat(10.5) == std::pair{5, 3});
  CHECK(t.barBeat(14.3) == std::pair{7, 2});
  CHECK(t.at(9.0).bpm == 60.0);
  CHECK(t.atBar(6).beats == 3);
  CHECK(t.quarterAt(9.0) == doctest::Approx(17.0));
  CHECK(t.timeOfQuarter(17.0) == doctest::Approx(9.0));
  CHECK(t.timeOfBeat(t.beatAt(12.34)) == doctest::Approx(12.34));
  // A marker stays at its bar when an earlier tempo changes; it moves in time.
  t.bpm = 60;
  CHECK(t.timeOfBar(5) == doctest::Approx(16.0));
  CHECK(t.barBeat(16.0) == std::pair{5, 1});
  // tidy: in order, one a bar, none on bar 1.
  TapeTempo messy;
  messy.changes = {{9, 100, 4, 4}, {1, 90, 4, 4}, {3, 300, 4, 4}, {9, 110, 4, 4}, {4, 500, 0, 5}};
  const auto clean = Tape::tidy(messy);
  REQUIRE(clean.changes.size() == 3);
  CHECK(clean.changes[0].bar == 3);
  CHECK(clean.changes[1].bar == 4);
  CHECK(clean.changes[1].bpm == 300.0);
  CHECK(clean.changes[1].beats == 1);
  CHECK(clean.changes[1].unit == 4);
  CHECK(clean.changes[2].bar == 9);

  // The MIDI file: a tempo and signature event at each section; notes keep their seconds.
  const auto bytes = writeSmf(std::vector<SmfTrack>{{"P", {{9.0, {{0x90, 60, 100}}}, {14.5, {{0x80, 60, 0}}}}}}, t);
  const auto back = readSmf(bytes);
  REQUIRE(back);
  CHECK((*back)[0].time == doctest::Approx(9.0).epsilon(0.001));
  CHECK((*back)[1].time == doctest::Approx(14.5).epsilon(0.001));

  // DAWproject: tempo and signature automation, a point a section.
  std::vector<TapeTrack> tracks{{.id = "p", .events = {{0.5, {{0x90, 60, 100}}}, {0.6, {{0x80, 60, 0}}}}}};
  DawExport e{.title = "t", .application = "Tormix", .version = "0", .tracks = tracks, .tempo = t};
  const auto p = dawProjectXml(e);
  REQUIRE(p);
  CHECK(p->xml.find("<TempoAutomation") != std::string::npos);
  if (const char* keep = std::getenv("TORMIX_DAWPROJECT_TEMPO_XML")) std::ofstream(keep) << p->xml;  // for xmllint
  CHECK(p->xml.find("<TimeSignaturePoint time=\"16.000000\" numerator=\"3\" denominator=\"4\"/>") != std::string::npos);
}

TEST_CASE("midi click: notes on the beats, its own note on beat 1, ended") {
  TapeTempo t;
  t.click = true;
  t.clickTrack = "drums";
  MidiClick c;
  std::vector<TapeOut> out;
  for (double x = 0.0; x <= 1.0 + 1e-9; x += 0.001) c.update(true, x, x, t, out);
  std::vector<int> ons;
  int offs = 0;
  for (const auto& o : out) {
    CHECK(o.track == "drums");
    if (o.msg.isNoteOn()) ons.push_back(o.msg.note());
    else if (o.msg.isNoteOff()) ++offs;
  }
  REQUIRE(ons.size() == 3);  // 0, 0.5, 1.0 s
  CHECK(ons[0] == 76);
  CHECK(ons[1] == 77);
  CHECK(offs >= 2);
  out.clear();
  c.update(false, 1.01, 1.01, t, out);  // stopping lets go of what sounds
  CHECK(std::ranges::all_of(out, [](const TapeOut& o) { return o.msg.isNoteOff(); }));
  CHECK(std::string(gmDrumName(76)) == "Hi Wood Block");

  // Recording from bar 1: the first update comes a few ms after the tape started on beat 1.
  MidiClick late;
  out.clear();
  for (double x = 0.004; x <= 0.2; x += 0.001) late.update(true, x, x, t, out, 0.0);
  CHECK(std::ranges::count_if(out, [](const TapeOut& o) { return o.msg.isNoteOn(); }) == 1);  // beat 1, not skipped
  // Turned on mid-beat (started long ago): no click until the next beat.
  MidiClick mid;
  out.clear();
  for (double x = 3.2; x <= 3.4; x += 0.001) mid.update(true, x, x, t, out, 0.0);
  CHECK(out.empty());
  CHECK(std::string(gmDrumName(20)).empty());
}

TEST_CASE("tape: control lanes, chasing, range delete") {
  Tape tape;
  auto& t = tape.ensure("pad");
  t.events = {{0.5, Message::cc(1, 0, 87)},        {0.5, Message::cc(1, 32, 64)},  {0.5, Message::programChange(1, 12)},
              {1.0, Message::noteOn(1, 60, 100)},  {1.2, Message::cc(1, 1, 90)},   {1.5, Message::cc(1, 64, 127)},
              {2.0, Message::noteOff(1, 60)},      {2.5, Message::pitchBend(1, 4000)}, {3.0, Message::cc(1, 64, 0)},
              {4.0, Message::programChange(1, 20)}, {5.0, Message::cc(1, 74, 30)}};

  // What it holds: programs first, then controllers by number, then bend.
  const auto kinds = controlKinds(t.events);
  using CT = ControlKind::Type;
  REQUIRE(kinds.size() == 5);
  CHECK(kinds[0] == ControlKind{CT::Program, 0});
  CHECK(kinds[1] == ControlKind{CT::Controller, 1});
  CHECK(kinds[2] == ControlKind{CT::Controller, 64});
  CHECK(kinds[3] == ControlKind{CT::Controller, 74});
  CHECK(kinds[4] == ControlKind{CT::PitchBend, 0});
  CHECK(kinds[2].isSwitch());
  CHECK(controlName(kinds[1]) == "Modulation (CC 1)");
  CHECK(controlName(kinds[4]) == "Pitch bend");
  CHECK(ControlKind{CT::Program, 0}.matches(Message::cc(1, 32, 1)));  // bank select goes with its program

  // Starting at 1.8 s: the program with its bank, the mod wheel, the pedal held, bend at rest.
  std::vector<TapeOut> out;
  tape.locate(1.8, 100.0, out);
  tape.play(100.0);
  out.clear();
  tape.advance(100.0, out);
  const auto has = [&](const Message& m) { return std::ranges::contains(out, TapeOut{"pad", m}); };
  CHECK(has(Message::cc(1, 0, 87)));
  CHECK(has(Message::cc(1, 32, 64)));
  CHECK(has(Message::programChange(1, 12)));
  CHECK(has(Message::cc(1, 1, 90)));
  CHECK(has(Message::cc(1, 64, 127)));
  CHECK(has(Message::pitchBend(1, 0)));
  CHECK_FALSE(has(Message::cc(1, 74, 30)));  // CC 74 has no resting value: left alone
  CHECK_FALSE(has(Message::noteOn(1, 60, 100)));  // a note isn't chased
  // Stopping lets go of the chased pedal.
  out.clear();
  tape.pause(100.1, out);
  CHECK(std::ranges::contains(out, TapeOut{"pad", Message::cc(1, 64, 0)}));

  // From the start: nothing set yet, the wheel and pedal go to rest, no program.
  tape.locate(0.0, 200.0, out);
  tape.play(200.0);
  out.clear();
  tape.advance(200.0, out);
  CHECK(has(Message::cc(1, 1, 0)));
  CHECK(has(Message::cc(1, 64, 0)));
  CHECK(std::ranges::none_of(out, [](const TapeOut& o) { return o.msg.type() == Type::ProgramChange; }));

  // A loop going round doesn't send the same program again.
  tape.pause(200.0, out);
  tape.setLeft(4.5);
  tape.setRight(6.0);
  tape.setLoop(true);
  tape.locate(4.5, 300.0, out);
  tape.play(300.0);
  out = playUntil(tape, 300.0, 302.0);  // round once
  CHECK(std::ranges::count_if(out, [](const TapeOut& o) { return o.msg.type() == Type::ProgramChange; }) == 1);
  tape.pause(302.0, out);

  // Range delete: the mod wheel between 1 and 2 s goes; the rest stays; undo brings it back.
  const auto before = tape.track("pad")->events.size();
  CHECK(tape.deleteControls("pad", {CT::Controller, 1}, 1.0, 2.0));
  CHECK(tape.track("pad")->events.size() == before - 1);
  CHECK_FALSE(tape.deleteControls("pad", {CT::Controller, 1}, 1.0, 2.0));  // nothing left there
  CHECK(tape.deleteControls("pad", {CT::Program, 0}, 0.0, 1.0));  // the program and its bank
  CHECK(tape.track("pad")->events.size() == before - 4);
  out.clear();
  CHECK(tape.undo(400.0, out));
  CHECK(tape.track("pad")->events.size() == before - 1);
}

TEST_CASE("reel: a track's control lane is saved") {
  const auto dir = tormix::test::tempPath("tormix-test-reel-lanes");
  std::filesystem::remove_all(dir);
  std::vector<TapeTrack> tracks{{.id = "t1",
                                 .controlLane = true,
                                 .controlShow = {ControlKind::Type::Controller, 64},
                                 .events = {{1.0, Message::noteOn(1, 60, 100)}, {2.0, Message::noteOff(1, 60)}}},
                                {.id = "t2", .controlShow = {ControlKind::Type::PitchBend, 0}}};
  REQUIRE(saveReel(dir, tracks, {}));
  const auto reel = loadReel(dir);
  REQUIRE(reel);
  REQUIRE(reel->tracks.size() == 2);
  CHECK(reel->tracks[0].controlLane);
  CHECK(reel->tracks[0].controlShow == ControlKind{ControlKind::Type::Controller, 64});
  CHECK_FALSE(reel->tracks[1].controlLane);
  CHECK(reel->tracks[1].controlShow == ControlKind{ControlKind::Type::PitchBend, 0});
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape: play stops just past the end, unless told to run on (the master's real-time pass)") {
  Tape tape;
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  tape.record(100.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 101.0);
  tape.input("piano", Message::noteOff(1, 60), 102.0);
  tape.pause(102.5, out);
  REQUIRE(tape.length() == doctest::Approx(2.0));

  tape.locate(0, 200.0, out);
  tape.play(200.0);
  playUntil(tape, 200.0, 203.0);
  CHECK_FALSE(tape.playing());  // stopped at 2.5 s

  tape.setStopAtEnd(false);
  tape.locate(0, 300.0, out);
  tape.play(300.0);
  playUntil(tape, 300.0, 305.0);
  CHECK(tape.playing());
  CHECK(tape.position(305.0) == doctest::Approx(5.0));
}

TEST_CASE("tempo change: MIDI takes keep their place in the bars - audio, undo and markers follow") {
  Tape tape;
  TapeTempo t80;
  t80.bpm = 80;  // a quarter: 0.75 s
  tape.setTempo(t80);
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 3.0);   // bar 2 (4 quarters = 3 s)
  tape.input("piano", Message::noteOff(1, 60), 3.75);      // a quarter later
  tape.pause(4.0, out);
  tape.setLeft(3.0);
  REQUIRE(tape.track("piano")->events.size() == 2);
  const auto before = tape.track("piano")->events;

  // 80 -> 120: a quarter is 0.5 s, bar 2 at 2 s.
  auto t120 = t80;
  t120.bpm = 120;
  tape.changeTempo(t120);
  CHECK(tape.tempo().bpm == 120);
  const auto& ev = tape.track("piano")->events;
  REQUIRE(ev.size() == 2);
  CHECK(ev[0].time == doctest::Approx(2.0));
  CHECK(ev[1].time == doctest::Approx(2.5));
  CHECK(tape.track("piano")->takes[0].begin == doctest::Approx(0.0));
  CHECK(tape.track("piano")->takes[0].end == doctest::Approx(4.0 * 80.0 / 120.0));
  CHECK(tape.markers().left == doctest::Approx(2.0));

  // The click alone (same grid): nothing moves.
  auto click = t120;
  click.click = true;
  tape.changeTempo(click);
  CHECK(tape.track("piano")->events[0].time == doctest::Approx(2.0));

  // Undo the take: the tape before it, in the new tempo; redo brings the take back, moved.
  CHECK(tape.undo(10.0, out));
  CHECK(tape.track("piano")->events.empty());
  CHECK(tape.redo(10.0, out));
  CHECK(tape.track("piano")->events[0].time == doctest::Approx(2.0));

  // And back to 80: where it was.
  tape.changeTempo(t80);
  CHECK(tape.track("piano")->events[0].time == doctest::Approx(before[0].time));
  CHECK(tape.track("piano")->events[1].time == doctest::Approx(before[1].time));

  // A loaded reel's tempo moves nothing.
  tape.setTempo(t120);
  CHECK(tape.track("piano")->events[0].time == doctest::Approx(before[0].time));
}

TEST_CASE("tempo change while recording: the take stays where it was played, the takes before it follow") {
  Tape tape;  // 120
  tape.ensure("piano").record = true;
  TapeTrack old;
  old.id = "old";
  old.takes.push_back({.id = 90, .begin = 0, .end = 4, .events = {{2.0, Message::noteOn(1, 40, 90)}, {3.0, Message::noteOff(1, 40)}}});
  flatten(old);
  tape.setTracks({*tape.track("piano"), old});
  std::vector<TapeOut> out;
  tape.locate(20.0, 0.0, out);
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 1.0);
  tape.input("piano", Message::noteOff(1, 60), 2.0);
  auto t60 = tape.tempo();
  t60.bpm = 60;
  tape.changeTempo(t60);
  tape.input("piano", Message::noteOn(1, 62, 100), 3.0);
  tape.input("piano", Message::noteOff(1, 62), 4.0);
  tape.pause(5.0, out);
  REQUIRE(tape.track("piano")->takes.size() == 1);
  const auto& take = tape.track("piano")->takes[0];
  CHECK(take.begin == doctest::Approx(20.0));
  CHECK(take.end == doctest::Approx(25.0));
  const auto& ev = tape.track("piano")->events;
  REQUIRE(ev.size() == 4);
  for (int i = 0; i < 4; ++i) CHECK(ev[static_cast<std::size_t>(i)].time == doctest::Approx(21.0 + i));
  CHECK(tape.track("old")->events[0].time == doctest::Approx(4.0));
}

TEST_CASE("tape: punching out after a pre-roll before 0:00 plays on from there, not what the reel moved past") {
  Tape tape;
  TapeTrack old;
  old.id = "old";
  old.takes.push_back({.id = 90, .begin = 0, .end = 20, .events = {{0.5, Message::noteOn(1, 40, 90)}, {0.6, Message::noteOff(1, 40)},
                       {10.0, Message::noteOn(1, 41, 90)}, {11.0, Message::noteOff(1, 41)}}});
  flatten(old);
  TapeTrack piano;
  piano.id = "piano";
  piano.record = true;
  tape.setTracks({piano, old});
  tape.setPreRoll(4);
  std::vector<TapeOut> out;
  tape.locate(0, 0, out);
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 1.0);  // at -3 s: the reel moves
  tape.input("piano", Message::noteOff(1, 60), 2.0);
  CHECK(noteOns(playUntil(tape, 0.0, 5.0)) == 1);  // the old track's first note
  tape.record(5.0, out);  // out, playing on
  REQUIRE(tape.track("old")->events[0].time > 1.0);
  CHECK(noteOns(playUntil(tape, 5.001, 6.0)) == 0);
}

TEST_CASE("tape: a sounding note is let go when its track goes silent or an edit takes it away") {
  // A note from 1 to 3 s with the pedal down; at 2 s something happens to it.
  auto after = [](const std::function<void(Tape&, std::vector<TapeOut>&)>& happens) {
    Tape tape;
    TapeTrack t;
    t.id = "piano";
    t.takes.push_back({.id = 1, .begin = 0, .end = 10, .events = {{0.5, Message::cc(1, 64, 127)}, {1.0, Message::noteOn(1, 60, 100)},
                       {3.0, Message::noteOff(1, 60)}, {3.5, Message::cc(1, 64, 0)}, {9.0, Message::noteOn(1, 70, 1)}, {9.5, Message::noteOff(1, 70)}}});
    flatten(t);
    tape.setTracks({t});
    std::vector<TapeOut> out;
    tape.locate(0, 0, out);
    tape.play(0);
    CHECK(noteOns(playUntil(tape, 0, 2.0)) == 1);
    happens(tape, out);
    auto now = playUntil(tape, 2.001, 2.01);
    out.insert(out.end(), now.begin(), now.end());
    return out;
  };
  const std::vector<TapeOut> letGo{{"piano", Message::noteOff(1, 60)}, {"piano", Message::cc(1, 64, 0)}};
  CHECK(after([](Tape& t, auto&) { t.track("piano")->mute = true; }) == letGo);
  CHECK(after([](Tape& t, auto& out) { t.track("piano")->record = true; t.record(2.0, out); }) == letGo);
  CHECK(after([](Tape& t, auto&) { (void)t.deleteTake("piano", 1); }) == letGo);
  CHECK(after([](Tape& t, auto&) { (void)t.moveTake("piano", 1, 5.0); }) == letGo);
  CHECK(after([](Tape& t, auto&) { t.remove("piano"); }) == letGo);
  // An edit that leaves it there leaves it sounding.
  CHECK(after([](Tape& t, auto&) { (void)t.moveTake("piano", 1, 0.5); }).empty());
  CHECK(after([](Tape& t, auto&) { t.touch(); }).empty());
}

TEST_CASE("reel: an ARMED recording's caught first note, at the very start of the reel, survives saving and loading") {
  Tape tape;
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  tape.locate(1.0, 0.0, out);
  tape.setArmed(true, 0.0);
  tape.input("piano", Message::noteOn(1, 72, 100), 10.0);  // caught before Record: 3 s back
  tape.input("piano", Message::noteOff(1, 72), 10.5);
  tape.record(13.0, out);  // 2 s more than the tape has before 1 s: the reel moves later
  tape.input("piano", Message::noteOn(1, 64, 90), 13.5);
  tape.input("piano", Message::noteOff(1, 64), 14.0);
  tape.pause(15.0, out);
  const auto& recorded = *tape.track("piano");
  REQUIRE(recorded.takes.size() == 1);
  REQUIRE(recorded.events.size() == 4);
  REQUIRE(recorded.events.front().time == doctest::Approx(0.0));

  const auto dir = tormix::test::tempPath("tormix-test-reel-armed");
  std::filesystem::remove_all(dir);
  REQUIRE(saveReel(dir, tape.tracks(), [](const std::string&) { return std::string("Piano"); }));
  const auto reel = loadReel(dir);
  REQUIRE(reel);
  CHECK(reel->problems.empty());
  REQUIRE(reel->tracks.size() == 1);
  const auto& t = reel->tracks[0];
  CHECK(t.record);
  REQUIRE(t.takes.size() == 1);
  CHECK(t.takes[0].begin == doctest::Approx(recorded.takes[0].begin).epsilon(0.001));
  CHECK(t.takes[0].pre == doctest::Approx(recorded.takes[0].pre).epsilon(0.001));
  CHECK(t.takes[0].end == doctest::Approx(recorded.takes[0].end).epsilon(0.001));
  REQUIRE(t.events.size() == recorded.events.size());
  CHECK(t.events.front().msg == Message::noteOn(1, 72, 100));
  CHECK(t.events.front().time == doctest::Approx(0.0));
  for (std::size_t i = 0; i < t.events.size(); ++i) {
    CAPTURE(i);
    CHECK(t.events[i].msg == recorded.events[i].msg);
    CHECK(std::abs(t.events[i].time - recorded.events[i].time) <= 0.001);  // ticks are milliseconds
  }
  // Loaded into a tape it plays the caught note first, and its pre-recording can still go.
  Tape back;
  back.ensure("piano") = t;
  CHECK(pitchesPlayed(back) == std::vector<int>{72, 64});
  REQUIRE(back.deletePre("piano", t.takes[0].id));
  CHECK(pitchesPlayed(back) == std::vector<int>{64});
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape: the song's end is where its last note ends") {
  std::vector<TapeTrack> tracks(2);
  tracks[0].events = {{1.0, Message::noteOn(1, 60, 100)}, {3.0, Message::noteOff(1, 60)}, {7.0, Message::cc(1, 64, 0)}};
  tracks[1].events = {{2.0, Message::noteOn(1, 62, 100)}, {2.5, Message::noteOff(1, 62)}};
  CHECK(Tape::songEnd(tracks) == doctest::Approx(3.0));  // not the pedal let go at 7 s
  CHECK(Tape::songEnd({}) == 0.0);
}

TEST_CASE("tape: a note's velocity is set in its take, one undo step for several") {
  Tape tape;
  auto& t = tape.ensure("piano");
  t.record = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 90), 1.0);
  tape.input("piano", Message::noteOff(1, 60), 1.5);
  tape.input("piano", Message::noteOn(1, 62, 80), 2.0);
  tape.input("piano", Message::noteOff(1, 62), 2.5);
  tape.pause(3.0, out);
  const auto notes = pairNotes(tape.track("piano")->events);
  REQUIRE(notes.size() == 2);
  CHECK(tape.setVelocities("piano", {{.start = notes[0].start, .key = 60, .velocity = 127}, {.start = notes[1].start, .key = 62, .velocity = 0}}));
  const auto after = pairNotes(tape.track("piano")->events);
  CHECK(after[0].velocity == 127);
  CHECK(after[1].velocity == 1);  // never 0 (that would be a Note Off)
  CHECK(pairNotes(tape.track("piano")->takes.front().events)[0].velocity == 127);  // in the take: kept through edits
  CHECK_FALSE(tape.setVelocities("piano", {{.start = notes[0].start, .key = 60, .velocity = 127}}));  // no change, no undo step
  tape.undo(3.0, out);
  CHECK(pairNotes(tape.track("piano")->events)[0].velocity == 90);
  CHECK(pairNotes(tape.track("piano")->events)[1].velocity == 80);
}

TEST_CASE("tape: a controller's value changed in place, undoable") {
  Tape tape;
  auto& t = tape.ensure("piano");
  t.events = {{1.0, Message::cc(1, 1, 20)}, {2.0, Message::cc(1, 1, 40)}, {3.0, Message::pitchBend(1, 0)}};
  CHECK(tape.changeEvents("piano", {{.time = 2.0, .before = Message::cc(1, 1, 40), .after = Message::cc(1, 1, 99)},
                                    {.time = 3.0, .before = Message::pitchBend(1, 0), .after = Message::pitchBend(1, 4000)}}));
  CHECK(tape.track("piano")->events[1].msg == Message::cc(1, 1, 99));
  CHECK(tape.track("piano")->events[2].msg.pitchBend() == 4000);
  CHECK(tape.track("piano")->events[0].msg == Message::cc(1, 1, 20));  // the others as they were
  CHECK_FALSE(tape.changeEvents("piano", {{.time = 2.0, .before = Message::cc(1, 1, 40), .after = Message::cc(1, 1, 1)}}));  // not there now
  std::vector<TapeOut> out;
  tape.undo(0.0, out);
  CHECK(tape.track("piano")->events[1].msg == Message::cc(1, 1, 40));
}

TEST_CASE("tape: stopping in a bend puts the wheel back at rest") {
  Tape tape;
  tape.ensure("lead").events = {{1.0, Message::pitchBend(3, 1500)}, {1.0, Message::noteOn(3, 60, 100)},
                                {2.0, Message::noteOff(3, 60)}, {2.5, Message::pitchBend(3, 0)}};
  auto rest = [](const std::vector<TapeOut>& v) { return std::ranges::contains(v, TapeOut{"lead", Message::pitchBend(3, 0)}); };
  std::vector<TapeOut> out;
  tape.play(0.0);
  (void)playUntil(tape, 0.0, 1.5);
  tape.pause(1.5, out);
  CHECK(rest(out));
  // Started again there it is bent again (chased), and stopping past the bend has nothing to undo.
  tape.play(10.0);
  CHECK(std::ranges::contains(playUntil(tape, 10.0, 11.4), TapeOut{"lead", Message::pitchBend(3, 1500)}));
  out.clear();
  tape.pause(11.4, out);
  CHECK_FALSE(rest(out));
}

TEST_CASE("tape: a new take replaces the notes and pedals under it, and only the controls it plays") {
  Tape tape;
  auto& t = tape.ensure("keys");
  t.record = true;
  std::vector<TapeOut> out;
  // Take 1, 0-10 s: notes, the pedal, a mod wheel move, a program change, bend.
  tape.locate(0.0, 0.0, out);
  tape.record(0.0, out);
  tape.input("keys", Message::programChange(1, 5), 4.0);
  tape.input("keys", Message::noteOn(1, 60, 100), 4.5);
  tape.input("keys", Message::cc(1, 64, 127), 4.6);
  tape.input("keys", Message::cc(1, 1, 90), 5.0);
  tape.input("keys", Message::pitchBend(1, 2000), 5.5);
  tape.input("keys", Message::noteOff(1, 60), 6.0);
  tape.input("keys", Message::cc(1, 64, 0), 6.5);
  tape.input("keys", Message::pitchBend(1, 0), 7.0);
  tape.pause(10.0, out);
  // Take 2 over 3-8 s: other notes and its own bend, no pedal, no mod wheel, no program.
  tape.locate(3.0, 20.0, out);
  tape.record(20.0, out);
  tape.input("keys", Message::noteOn(1, 64, 100), 22.0);  // at 5.0
  tape.input("keys", Message::pitchBend(1, -3000), 22.5);
  tape.input("keys", Message::noteOff(1, 64), 23.0);
  tape.pause(25.0, out);  // out at 8.0
  const auto& e = tape.track("keys")->events;
  auto has = [&](const Message& m) { return std::ranges::any_of(e, [&](const TapeEvent& x) { return x.msg == m; }); };
  CHECK(has(Message::programChange(1, 5)));      // the sound change stays
  CHECK(has(Message::cc(1, 1, 90)));             // the mod wheel move it didn't play
  CHECK_FALSE(has(Message::noteOn(1, 60, 100)));  // the old notes go
  CHECK_FALSE(has(Message::cc(1, 64, 127)));      // the old pedal goes (it belongs to the playing)
  CHECK_FALSE(has(Message::pitchBend(1, 2000)));  // its own bend replaces the old
  CHECK(has(Message::noteOn(1, 64, 100)));
  CHECK(has(Message::pitchBend(1, -3000)));
}

TEST_CASE("undo: takes go back - the mix, marks and tracks added since stay") {
  Tape tape;
  tape.ensure("piano").record = true;
  std::vector<TapeOut> out;
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 1.0);
  tape.input("piano", Message::noteOff(1, 60), 2.0);
  tape.pause(3.0, out);
  REQUIRE(tape.moveTake("piano", tape.track("piano")->takes[0].id, 1.0));
  auto& p = *tape.track("piano");
  p.mute = true;
  p.volumeDb = -9;
  tape.ensure("in:1").audio = true;
  REQUIRE(tape.undo(4.0, out));
  CHECK(tape.track("piano")->events[0].time == doctest::Approx(1.0));
  CHECK(tape.track("piano")->mute);
  CHECK(tape.track("piano")->volumeDb == -9);
  CHECK(tape.track("in:1"));
  REQUIRE(tape.undo(4.0, out));
  CHECK(tape.track("piano")->takes.empty());
  REQUIRE(tape.redo(4.0, out));
  REQUIRE(tape.redo(4.0, out));
  CHECK(tape.track("piano")->events[0].time == doctest::Approx(2.0));
  CHECK(tape.track("piano")->mute);
  // A removed track comes back where it was, with what it held; redo removes it again.
  tape.remove("piano");
  REQUIRE(tape.undo(4.0, out));
  CHECK(tape.tracks()[0].id == "piano");
  CHECK(tape.tracks()[0].takes.size() == 1);
  CHECK(tape.tracks()[0].volumeDb == -9);
  REQUIRE(tape.redo(4.0, out));
  CHECK_FALSE(tape.track("piano"));
  CHECK(tape.track("in:1"));
}

TEST_CASE("undo: a take that moved the reel takes its tempo changes and loop back too, also in another tempo") {
  Tape tape;  // 120: a bar is 2 s
  auto tempo = tape.tempo();
  tempo.changes = {{5, 90, 4, 4}};
  tape.setTempo(tempo);
  TapeTrack old;
  old.id = "old";
  old.takes.push_back({.id = 90, .begin = 0, .end = 4, .events = {{2.0, Message::noteOn(1, 40, 90)}, {3.0, Message::noteOff(1, 40)}}});
  flatten(old);
  TapeTrack piano;
  piano.id = "piano";
  piano.record = true;
  tape.setTracks({old, piano});
  tape.setMarkers({2, 6, false});
  tape.setPreRoll(4);
  std::vector<TapeOut> out;
  tape.locate(0, 0, out);
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 60, 100), 1.0);  // at -3 s: the reel moves 2 bars
  tape.input("piano", Message::noteOff(1, 60), 2.0);
  tape.pause(6.0, out);
  REQUIRE(tape.tempo().changes[0].bar == 7);
  REQUIRE(tape.markers().left == doctest::Approx(6.0));
  REQUIRE(tape.track("old")->events[0].time == doctest::Approx(6.0));
  REQUIRE(tape.undo(7.0, out));
  CHECK(tape.tempo().changes[0].bar == 5);
  CHECK(tape.markers().left == doctest::Approx(2.0));
  CHECK(tape.markers().right == doctest::Approx(6.0));
  CHECK(tape.track("old")->events[0].time == doctest::Approx(2.0));
  REQUIRE(tape.redo(7.0, out));
  CHECK(tape.tempo().changes[0].bar == 7);
  CHECK(tape.track("old")->events[0].time == doctest::Approx(6.0));
  // Half the tempo in between: the old note was on bar 2, and is again.
  auto t60 = tape.tempo();
  t60.bpm = 60;
  tape.changeTempo(t60);
  CHECK(tape.track("old")->events[0].time == doctest::Approx(12.0));
  REQUIRE(tape.undo(7.0, out));
  CHECK(tape.track("old")->events[0].time == doctest::Approx(4.0));
  CHECK(tape.markers().left == doctest::Approx(4.0));
}

TEST_CASE("loop recording: a pre-roll with notes before 0:00 leaves the first pass whole") {
  Tape tape;
  FakeAudio audio;
  tape.setAudio(&audio);
  tape.ensure("piano").record = true;
  tape.setMarkers({0, 8, true});
  tape.setPreRoll(4);
  std::vector<TapeOut> out;
  tape.locate(0, 0, out);
  tape.record(0.0, out);
  tape.input("piano", Message::noteOn(1, 40, 99), 1.0);  // at -3 s
  tape.input("piano", Message::noteOff(1, 40), 1.5);
  tape.input("piano", Message::noteOn(1, 60, 99), 11.0);  // at 7 s
  tape.input("piano", Message::noteOff(1, 60), 11.5);
  playUntil(tape, 11.9, 12.1);  // round the loop
  REQUIRE(tape.track("piano")->takes.size() == 1);
  CHECK(tape.markers().left == doctest::Approx(4.0));
  CHECK(tape.markers().right == doctest::Approx(12.0));
  const auto& k = tape.track("piano")->takes[0];
  CHECK(k.end == doctest::Approx(12.0));
  CHECK(tape.track("piano")->events.size() == 4);  // both notes play
  CHECK(tape.position(12.1) == doctest::Approx(4.1).epsilon(0.01));
}

TEST_CASE("reel: notes hidden before 0:00 are still hidden there after saving and loading") {
  const auto dir = tormix::test::tempPath("tormix-test-reel-before-zero");
  std::filesystem::remove_all(dir);
  Tape tape;
  TapeTrack t;
  t.id = "piano";
  t.takes.push_back({.id = 1, .begin = 5, .end = 8, .events = {{4.0, Message::noteOn(1, 50, 100)}, {4.5, Message::noteOff(1, 50)},
                     {6.0, Message::noteOn(1, 60, 100)}, {7.0, Message::noteOff(1, 60)}}, .clip = 1});
  flatten(t);
  tape.setTracks({t});
  REQUIRE(tape.moveTake("piano", 1, -5.0));
  REQUIRE(tape.track("piano")->events.size() == 2);
  REQUIRE(saveReel(dir, tape.tracks(), [](const std::string&) { return std::string("Piano"); }));
  const auto back = loadReel(dir);
  REQUIRE(back);
  CHECK(back->tracks[0].events == tape.track("piano")->events);
  const auto& events = back->tracks[0].takes[0].events;
  REQUIRE(events.size() == 4);
  CHECK(events[0].time == doctest::Approx(-1.0));
  CHECK(events[2].time == doctest::Approx(1.0));
  CHECK(back->tracks[0].takes[0].fileStart == 0);
  std::filesystem::remove_all(dir);
}

namespace {
// A note 1..6 s in a take shown 0..4 s: it ends where the take does.
Tape trimmedNote() {
  Tape tape;
  TapeTrack t;
  t.id = "piano";
  t.takes.push_back({.id = 1, .begin = 0, .end = 4,
                     .events = {{1.0, Message::noteOn(1, 60, 100)}, {6.0, Message::noteOff(1, 60)}}, .clip = 1});
  flatten(t);
  tape.setTracks({t});
  return tape;
}
}  // namespace

TEST_CASE("tape: a copy of a trimmed note ends where the take ends") {
  auto tape = trimmedNote();
  const auto c = tape.copySegments({{"piano", 1, 0.0, 4.0}}, {"piano"});
  REQUIRE(c.pieces.size() == 1);
  REQUIRE(c.pieces[0].events.size() == 2);
  CHECK(c.pieces[0].events[1].msg.isNoteOff());
  CHECK(c.pieces[0].events[1].time == doctest::Approx(4.0));
}

TEST_CASE("tape: a note held across a cut is copied whole from the part after it") {
  Tape tape;
  TapeTrack t;
  t.id = "piano";
  t.takes.push_back({.id = 1, .begin = 0, .end = 8,
                     .events = {{1.0, Message::noteOn(1, 60, 100)}, {6.0, Message::noteOff(1, 60)}}, .clip = 1});
  flatten(t);
  tape.setTracks({t});
  REQUIRE(tape.cutTake("piano", 1, 3.0));
  const auto right = tape.copySegments({{"piano", 1, 3.0, 8.0}}, {"piano"});
  REQUIRE(right.pieces.size() == 1);
  REQUIRE(right.pieces[0].events.size() == 2);
  CHECK(right.pieces[0].events[0].time == doctest::Approx(0.0));
  CHECK(right.pieces[0].events[1].time == doctest::Approx(3.0));  // 6 s, from 3 s
  const auto left = tape.copySegments({{"piano", 1, 0.0, 3.0}}, {"piano"});
  REQUIRE(left.pieces.size() == 1);
  REQUIRE(left.pieces[0].events.size() == 2);
  CHECK(left.pieces[0].events[1].time - left.pieces[0].events[0].time == doctest::Approx(2.0));  // 1 s to the cut
}

TEST_CASE("tape: controls a second take replaced stay replaced under a third") {
  TapeTrack t;
  t.id = "piano";
  t.takes.push_back({.id = 1, .begin = 0, .end = 10, .events = {{5.0, Message::cc(1, 1, 11)}}, .clip = 1});
  t.takes.push_back({.id = 2, .begin = 0, .end = 10, .events = {{4.0, Message::cc(1, 1, 22)}}, .clip = 2});
  t.takes.push_back({.id = 3, .begin = 0, .end = 10,
                     .events = {{2.0, Message::noteOn(1, 60, 100)}, {3.0, Message::noteOff(1, 60)}}, .clip = 3});
  flatten(t);
  const auto has = [&](int v) {
    return std::ranges::any_of(t.events, [&](const TapeEvent& e) { return e.msg == Message::cc(1, 1, v); });
  };
  CHECK(has(22));
  CHECK_FALSE(has(11));
}

TEST_CASE("tape: started in the middle, a parameter is chosen before its value is set") {
  Tape tape;
  TapeTrack t;
  t.id = "piano";
  // Bend range 12, then fine tuning, then the parameter is let go of.
  t.events = {{0.1, Message::cc(1, 101, 0)}, {0.2, Message::cc(1, 100, 0)}, {0.3, Message::cc(1, 6, 12)},
              {0.4, Message::cc(1, 100, 1)}, {0.5, Message::cc(1, 6, 70)},  {0.6, Message::cc(1, 101, 127)},
              {0.7, Message::cc(1, 100, 127)}, {9.0, Message::noteOn(1, 60, 100)}, {9.5, Message::noteOff(1, 60)}};
  tape.setTracks({t});
  std::vector<TapeOut> out;
  tape.locate(5.0, 0.0, out);
  tape.play(0.0);
  out.clear();
  tape.advance(0.01, out);
  // What a module makes of it: the parameter chosen when each value arrives.
  int msb = -1, lsb = -1;
  std::vector<std::pair<int, int>> set;
  for (const auto& o : out) {
    if (o.msg.controller() == 101) msb = o.msg.value();
    else if (o.msg.controller() == 100) lsb = o.msg.value();
    else if (o.msg.controller() == 6) set.emplace_back(msb * 128 + lsb, o.msg.value());
  }
  CHECK(set == std::vector<std::pair<int, int>>{{0, 12}, {1, 70}});
  CHECK(msb == 127);
  CHECK(lsb == 127);
}

TEST_CASE("midi clock: a tempo change while it runs keeps the clocks coming, at the new tempo") {
  for (const double bpm : {60.0, 240.0}) {
    CAPTURE(bpm);
    MidiClock c;
    TapeTempo tempo;  // 120
    runClock(c, tempo, 0.0, 10.0);
    tempo.set({1, bpm, 4, 4});
    const auto got = runClock(c, tempo, 10.001, 11.0);
    CHECK(count(got, 0xF8) >= static_cast<long>(bpm / 60 * 24) - 1);
    CHECK(count(got, 0xF8) <= static_cast<long>(bpm / 60 * 24) + 1);
    CHECK(count(got, 0xFC) == 1);  // Stop, the new place in the bars, Continue
    CHECK(count(got, 0xFB) == 1);
  }
}
