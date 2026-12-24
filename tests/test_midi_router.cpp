#include <doctest/doctest.h>

#include <algorithm>

#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/router.hpp"

using namespace tormix::midi;

namespace {

const PortRef kKeys{"KeyLab mkII 88 MIDI", 0};
const PortRef kPads{"Pads", 0};
const Sink kIntegra{{"INTEGRA-7", 0}, Sink::Kind::Port, {}};
const Sink kJv{{"MIDISPORT 1 A", 0}, Sink::Kind::Port, {}};

// A rig with All MIDI In = keys + pads and one track per call to add().
struct Fixture {
  Rig rig;
  Router router;
  std::vector<Routed> out;

  Fixture() { rig.groups.push_back({std::string(kAllInputs), "All MIDI In", {kKeys, kPads}}); }

  Track& add(std::string id, Sink sink = kIntegra) {
    Track t;
    t.id = std::move(id);
    t.out = std::move(sink);
    return rig.tracks.emplace_back(std::move(t));
  }
  Track& track(std::string_view id) { return *std::ranges::find(rig.tracks, id, &Track::id); }

  std::vector<Routed> send(const Message& m, const PortRef& from = kKeys) {
    out.clear();
    router.route(rig, from, m, out);
    return out;
  }
  // Applies an edit the way the UI will: copy, change, rigChanged, swap.
  template <class F>
  std::vector<Routed> edit(F&& f) {
    Rig before = rig;
    f(rig);
    out.clear();
    router.rigChanged(before, rig, out);
    return out;
  }
};

Routed to(const Sink& s, Message m) { return {s, std::move(m)}; }

}  // namespace

TEST_CASE("router: a track plays what it receives") {
  Fixture f;
  f.add("a");
  CHECK(f.send(Message::noteOn(1, 60, 100)) == std::vector{to(kIntegra, Message::noteOn(1, 60, 100))});
  CHECK(f.send(Message::noteOff(1, 60, 64)) == std::vector{to(kIntegra, Message::noteOff(1, 60, 64))});
  CHECK(f.router.heldNotes() == 0);
  CHECK(f.send(Message::cc(1, 1, 50)) == std::vector{to(kIntegra, Message::cc(1, 1, 50))});
  // Note On with velocity 0 counts as Note Off.
  f.send(Message::noteOn(1, 62, 90));
  CHECK(f.send(Message{0x90, 62, 0}) == std::vector{to(kIntegra, Message::noteOff(1, 62, 0))});
}

TEST_CASE("router: source port and groups") {
  Fixture f;
  auto& t = f.add("a");
  t.in = {Source::Kind::Port, kPads, {}};
  CHECK(f.send(Message::noteOn(1, 60, 100), kKeys).empty());
  CHECK(f.send(Message::noteOn(1, 60, 100), kPads).size() == 1);

  f.track("a").in = Source{};  // All MIDI In
  CHECK(f.send(Message::noteOn(1, 61, 100), kKeys).size() == 1);
  CHECK(f.send(Message::noteOn(1, 62, 100), {"X-Touch INT", 0}).empty());  // not a member
  f.rig.groups.clear();  // group gone: nothing matches
  CHECK(f.send(Message::noteOn(1, 63, 100), kKeys).empty());
}

TEST_CASE("router: nothing goes back to the device it came from") {
  Fixture f;
  f.rig.groups[0].members.insert(kIntegra.port);  // the INTEGRA-7's own input is in All MIDI In
  f.add("a");
  CHECK(f.send(Message::noteOn(1, 60, 100), kIntegra.port).empty());
  CHECK(f.send(Message::noteOn(1, 60, 100), kKeys).size() == 1);
}

TEST_CASE("router: channel filter and remap") {
  Fixture f;
  auto& t = f.add("a");
  t.inChannel = 2;
  CHECK(f.send(Message::noteOn(1, 60, 100)).empty());
  t.outChannel = 5;
  CHECK(f.send(Message::noteOn(2, 60, 100)) == std::vector{to(kIntegra, Message::noteOn(5, 60, 100))});
  CHECK(f.send(Message::pitchBend(2, 100)) == std::vector{to(kIntegra, Message::pitchBend(5, 100))});
  CHECK(f.send(Message::noteOff(2, 60)) == std::vector{to(kIntegra, Message::noteOff(5, 60))});
  // Same as in, any channel.
  f.track("a").inChannel = 0;
  f.track("a").outChannel = 0;
  CHECK(f.send(Message::cc(9, 7, 1)) == std::vector{to(kIntegra, Message::cc(9, 7, 1))});
}

TEST_CASE("router: transpose, key range and velocity") {
  Fixture f;
  auto& t = f.add("a");
  t.transpose = 12;
  t.lowNote = 48;
  t.highNote = 71;
  t.velMin = 11;
  t.velMax = 60;
  CHECK(f.send(Message::noteOn(1, 60, 127)) == std::vector{to(kIntegra, Message::noteOn(1, 72, 60))});
  CHECK(f.send(Message::noteOn(1, 47, 100)).empty());  // below range
  CHECK(f.send(Message::noteOn(1, 72, 100)).empty());  // above range
  CHECK(f.send(Message::noteOn(1, 50, 1)) == std::vector{to(kIntegra, Message::noteOn(1, 62, 11))});
  // Poly aftertouch follows range and transpose.
  CHECK(f.send(Message{0xA0, 60, 30}) == std::vector{to(kIntegra, Message{0xA0, 72, 30})});
  CHECK(f.send(Message{0xA0, 40, 30}).empty());

  // Fixed velocity: min = max.
  f.track("a").velMin = f.track("a").velMax = 100;
  CHECK(f.send(Message::noteOn(1, 55, 3)).front().msg.velocity() == 100);

  // Transposed out of 0..127: dropped.
  f.track("a").lowNote = 0;
  f.track("a").highNote = 127;
  f.track("a").transpose = 48;
  CHECK(f.send(Message::noteOn(1, 100, 100)).empty());
}

TEST_CASE("router: pass filters") {
  Fixture f;
  auto& t = f.add("a");
  CHECK(f.send(Message{0xF8}).empty());  // clock off by default
  CHECK(f.send(Message{0xF0, 0x41, 0xF7}).empty());  // sysex off by default
  t.pass.realtime = true;
  t.pass.sysex = true;
  CHECK(f.send(Message{0xF8}) == std::vector{to(kIntegra, Message{0xF8})});
  CHECK(f.send(Message{0xF0, 0x41, 0xF7}).size() == 1);

  auto& p = f.track("a").pass;
  p.cc = false;
  p.pitchBend = false;
  p.aftertouch = false;
  p.program = false;
  CHECK(f.send(Message::cc(1, 1, 1)).empty());
  CHECK(f.send(Message::pitchBend(1, 1)).empty());
  CHECK(f.send(Message{0xD0, 5}).empty());
  CHECK(f.send(Message{0xA0, 60, 5}).empty());
  CHECK(f.send(Message::programChange(1, 3)).empty());
  p.notes = false;
  CHECK(f.send(Message::noteOn(1, 60, 100)).empty());
}

TEST_CASE("router: mute, disable and solo") {
  Fixture f;
  f.add("a");
  f.add("b", kJv);
  CHECK(f.send(Message::cc(1, 1, 1)).size() == 2);
  f.track("a").mute = true;
  CHECK(f.send(Message::cc(1, 1, 2)) == std::vector{to(kJv, Message::cc(1, 1, 2))});
  f.track("a").mute = false;
  f.track("b").enabled = false;
  CHECK(f.send(Message::cc(1, 1, 3)) == std::vector{to(kIntegra, Message::cc(1, 1, 3))});
  f.track("b").enabled = true;
  f.track("b").solo = true;
  CHECK(f.send(Message::cc(1, 1, 4)) == std::vector{to(kJv, Message::cc(1, 1, 4))});
  // A disabled track's solo doesn't count.
  f.track("b").enabled = false;
  CHECK(f.send(Message::cc(1, 1, 5)) == std::vector{to(kIntegra, Message::cc(1, 1, 5))});
}

TEST_CASE("router: layers and splits") {
  Fixture f;
  auto& lo = f.add("bass", kJv);
  lo.highNote = 59;
  lo.transpose = -12;
  auto& hi = f.add("piano");
  hi.lowNote = 60;
  CHECK(f.send(Message::noteOn(1, 48, 90)) == std::vector{to(kJv, Message::noteOn(1, 36, 90))});
  CHECK(f.send(Message::noteOn(1, 64, 90)) == std::vector{to(kIntegra, Message::noteOn(1, 64, 90))});
  // Pedal goes to both halves.
  CHECK(f.send(Message::cc(1, 64, 127)).size() == 2);

  // Layer: both tracks on the full keyboard.
  f.track("bass").highNote = 127;
  f.track("piano").lowNote = 0;
  CHECK(f.send(Message::noteOn(1, 70, 90)).size() == 2);
}

TEST_CASE("router: identical outputs are sent once and released once") {
  Fixture f;
  f.add("a");
  f.add("b");  // same module, same channel
  CHECK(f.send(Message{0xF8}).empty());
  f.track("a").pass.realtime = f.track("b").pass.realtime = true;
  CHECK(f.send(Message{0xF8}).size() == 1);  // clock not doubled
  CHECK(f.send(Message::cc(1, 1, 9)).size() == 1);
  CHECK(f.send(Message::noteOn(1, 60, 100)).size() == 1);
  CHECK(f.router.heldNotes() == 2);
  CHECK(f.send(Message::noteOff(1, 60)) == std::vector{to(kIntegra, Message::noteOff(1, 60))});
  CHECK(f.router.heldNotes() == 0);
}

TEST_CASE("router: an output note held by two keys stops only when both are released") {
  Fixture f;
  f.add("a");
  auto& b = f.add("b");
  b.transpose = 12;
  b.inChannel = 2;
  b.outChannel = 1;
  f.track("a").inChannel = 1;
  f.send(Message::noteOn(1, 72, 100));  // a: C5
  f.send(Message::noteOn(2, 60, 100));  // b: C4 + 12 = C5 as well
  CHECK(f.send(Message::noteOff(1, 72)).empty());
  CHECK(f.send(Message::noteOff(2, 60)) == std::vector{to(kIntegra, Message::noteOff(1, 72))});
}

TEST_CASE("router: Note Off follows the Note On after settings change") {
  Fixture f;
  auto& t = f.add("a");
  t.transpose = 5;
  t.outChannel = 3;
  f.send(Message::noteOn(1, 60, 100));
  // Change transpose and range while the key is held: no release, and the Note Off
  // still goes to the note that is sounding.
  CHECK(f.edit([](Rig& r) {
          r.tracks[0].transpose = -7;
          r.tracks[0].lowNote = 70;
        }).empty());
  CHECK(f.send(Message::noteOff(1, 60)) == std::vector{to(kIntegra, Message::noteOff(3, 65))});
}

TEST_CASE("router: a track that stops playing releases its notes, pedal and bend") {
  for (int which = 0; which < 6; ++which) {
    CAPTURE(which);
    Fixture f;
    auto& t = f.add("a");
    t.outChannel = 2;
    t.volume = -1;
    t.pan = -1;
    f.add("other", kJv).inChannel = 9;  // plays nothing here; for the solo case
    f.send(Message::noteOn(1, 60, 100));
    f.send(Message::noteOn(1, 64, 100));
    f.send(Message::cc(1, 64, 127));
    f.send(Message::pitchBend(1, 2000));
    const auto released = f.edit([&](Rig& r) {
      auto& a = r.tracks[0];
      switch (which) {
        case 0: a.enabled = false; break;
        case 1: a.mute = true; break;
        case 2: r.tracks[1].solo = true; break;
        case 3: a.out = kJv; break;
        case 4: a.outChannel = 4; break;
        case 5: r.tracks.erase(r.tracks.begin()); break;
      }
    });
    REQUIRE(released.size() >= 4);
    const std::vector expect{to(kIntegra, Message::noteOff(2, 64)), to(kIntegra, Message::noteOff(2, 60)),
                             to(kIntegra, Message::cc(2, 64, 0)), to(kIntegra, Message::pitchBend(2, 0))};
    CHECK(std::vector(released.begin(), released.begin() + 4) == expect);
    CHECK(f.router.heldNotes() == 0);
    // Releasing the keys afterwards sends nothing.
    CHECK(f.send(Message::noteOff(1, 60)).empty());
  }
}

TEST_CASE("router: input changes release held notes") {
  Fixture f;
  auto& t = f.add("a");
  t.volume = t.pan = -1;  // only the releases matter here
  f.send(Message::noteOn(1, 60, 100), kPads);
  f.send(Message::noteOn(1, 62, 100), kKeys);
  // Pads leave All MIDI In: only the pad note is released.
  CHECK(f.edit([](Rig& r) { r.groups[0].members.erase(kPads); }) ==
        std::vector{to(kIntegra, Message::noteOff(1, 60))});
  // In channel no longer matches.
  CHECK(f.edit([](Rig& r) { r.tracks[0].inChannel = 2; }) == std::vector{to(kIntegra, Message::noteOff(1, 62))});
}

TEST_CASE("router: pedal stays down while another track holds it on the same channel") {
  Fixture f;
  f.add("a");
  f.add("b");
  f.send(Message::cc(1, 64, 127));
  const auto out = f.edit([](Rig& r) { r.tracks[0].mute = true; });
  CHECK(std::ranges::none_of(out, [](const Routed& r) { return r.msg.type() == Type::ControlChange; }));
}

TEST_CASE("router: program, bank, volume and pan") {
  Fixture f;
  auto& t = f.add("a");
  t.outChannel = 3;
  t.program = 5;
  t.bankMsb = 87;
  t.bankLsb = 64;
  t.volume = 100;
  t.pan = 64;
  std::vector<Routed> out;
  Router::setup(t, nullptr, out);
  CHECK(out == std::vector{to(kIntegra, Message::cc(3, 0, 87)), to(kIntegra, Message::cc(3, 32, 64)),
                           to(kIntegra, Message::programChange(3, 5)), to(kIntegra, Message::cc(3, 7, 100)),
                           to(kIntegra, Message::cc(3, 10, 64))});

  // Only what changed is sent.
  CHECK(f.edit([](Rig& r) { r.tracks[0].volume = 90; }) == std::vector{to(kIntegra, Message::cc(3, 7, 90))});
  CHECK(f.edit([](Rig& r) { r.tracks[0].program = 6; }) ==
        std::vector{to(kIntegra, Message::cc(3, 0, 87)), to(kIntegra, Message::cc(3, 32, 64)),
                    to(kIntegra, Message::programChange(3, 6))});
  // Muting doesn't touch the module's settings.
  CHECK(f.edit([](Rig& r) { r.tracks[0].mute = true; }).empty());
  // A new output gets everything.
  CHECK(f.edit([](Rig& r) { r.tracks[0].out = kJv; }).size() == 5);
  // A new track gets everything; -1 means don't send.
  CHECK(f.edit([](Rig& r) {
          Track n;
          n.id = "new";
          n.out = kJv;
          n.pan = -1;
          r.tracks.push_back(n);
        }) == std::vector{to(kJv, Message::cc(1, 7, 100))});
  // Disabled tracks send nothing.
  f.track("a").enabled = false;
  out.clear();
  Router::setup(f.track("a"), nullptr, out);
  CHECK(out.empty());
}

TEST_CASE("router: a sound sent again isn't something let go of") {
  Track t;
  t.id = "a";
  t.out = Sink{PortRef{"Module", 0}, Sink::Kind::Port, {}};
  t.program = 5;
  t.bankMsb = 87;
  t.bankLsb = 64;
  std::vector<Routed> sent;
  Router::setup(t, nullptr, sent);
  REQUIRE(sent.size() >= 3);
  sent.emplace_back(t.out, Message::noteOff(1, 60), "a");
  sent.emplace_back(t.out, Message::cc(1, 64, 0), "a");
  std::vector<Message> tapped;
  for (const auto& r : Router::released(sent))
    if (!r.track.empty()) tapped.push_back(r.msg);
  CHECK(tapped == std::vector<Message>{Message::noteOff(1, 60), Message::cc(1, 64, 0)});
}

TEST_CASE("router: panic and releaseAll") {
  Fixture f;
  f.add("a");
  f.send(Message::noteOn(1, 60, 100));
  f.send(Message::cc(1, 64, 127));
  std::vector<Routed> out;
  f.router.releaseAll(out);
  CHECK(out == std::vector{to(kIntegra, Message::noteOff(1, 60)), to(kIntegra, Message::cc(1, 64, 0))});
  CHECK(f.router.heldNotes() == 0);

  f.send(Message::noteOn(1, 60, 100));
  out.clear();
  f.router.panic({kIntegra, kJv}, out);
  CHECK(out.size() == 2 * 16 * 4);
  CHECK(std::ranges::count(out, to(kJv, Message::cc(16, 123, 0))) == 1);
  CHECK(f.router.heldNotes() == 0);
  CHECK(f.send(Message::noteOff(1, 60)).empty());
}

TEST_CASE("router: forgetSink drops what was held on an unplugged output") {
  Fixture f;
  f.add("a");
  f.send(Message::noteOn(1, 60, 100));
  f.router.forgetSink(kIntegra);
  CHECK(f.router.heldNotes() == 0);
  CHECK(f.send(Message::noteOff(1, 60)).empty());
}

TEST_CASE("control-surface ports and the default All MIDI In") {
  CHECK(isControlSurfacePort("KeyLab mkII 88 DAW"));
  CHECK(isControlSurfacePort("Quantum HD 8 Control"));
  CHECK(isControlSurfacePort("X-Touch INT"));
  CHECK_FALSE(isControlSurfacePort("KeyLab mkII 88 MIDI"));
  CHECK_FALSE(isControlSurfacePort("Controller 49"));
  CHECK_FALSE(isControlSurfacePort("MIDISPORT 1 A"));

  std::vector<PortInfo> ins{{{"KeyLab mkII 88 MIDI", 0}, Direction::In, {}, {}, true},
                            {{"KeyLab mkII 88 DAW", 0}, Direction::In, {}, {}, true},
                            {{"INTEGRA-7", 0}, Direction::In, {}, {}, true}};
  const auto g = defaultAllGroup(ins);
  CHECK(g.id == kAllInputs);
  CHECK(g.members == std::set<PortRef>{{"KeyLab mkII 88 MIDI", 0}, {"INTEGRA-7", 0}});
}

TEST_CASE("velocity curve") {
  Track t;
  // Straight line by default: as played.
  for (int v : {1, 2, 64, 100, 127}) CHECK(velocityOut(t, v) == v);
  // Soft lifts quiet playing, hard lowers it; the ends stay put.
  t.velCurve = 50;
  CHECK(velocityOut(t, 64) > 64);
  CHECK(velocityOut(t, 1) == 1);
  CHECK(velocityOut(t, 127) == 127);
  t.velCurve = -50;
  CHECK(velocityOut(t, 64) < 64);
  // Min/max squeeze the range; never 0 (a Note On with velocity 0 is a Note Off).
  t.velCurve = 0;
  t.velMin = 40;
  t.velMax = 90;
  CHECK(velocityOut(t, 1) == 40);
  CHECK(velocityOut(t, 127) == 90);
  t.velMin = 0;
  t.velMax = 0;
  CHECK(velocityOut(t, 100) == 1);
}

TEST_CASE("router: two layered tracks on one part with different velocities start the note once") {
  // Two tracks on the same module and channel, different velocity curves: the module must
  // get one Note On and one Note Off, or a voice keeps ringing (as if the pedal were down).
  Fixture f;
  f.add("piano").velCurve = 40;
  auto& s = f.add("strings");
  s.velMin = 40;
  s.velMax = 90;
  const auto on = f.send(Message::noteOn(1, 60, 64));
  REQUIRE(on.size() == 1);
  CHECK(on[0].msg.type() == Type::NoteOn);
  CHECK(f.router.heldNotes() == 2);
  CHECK(f.send(Message::noteOff(1, 60)) == std::vector{to(kIntegra, Message::noteOff(1, 60))});
  CHECK(f.router.heldNotes() == 0);

  // Another key transposed onto a sounding note doesn't restart it either.
  f.track("strings").inChannel = 2;
  f.track("strings").outChannel = 1;
  f.track("strings").transpose = 12;
  f.track("piano").inChannel = 1;
  CHECK(f.send(Message::noteOn(1, 72, 100)).size() == 1);
  CHECK(f.send(Message::noteOn(2, 60, 100)).empty());
  CHECK(f.send(Message::noteOff(1, 72)).empty());
  CHECK(f.send(Message::noteOff(2, 60)).size() == 1);
}

TEST_CASE("play mode Selected: only selected and pinned tracks play") {
  Fixture f;
  f.add("piano");
  f.add("bass", kJv);
  f.add("pad").outChannel = 2;
  f.rig.playMode = Rig::PlayMode::Selected;
  f.rig.selected = {"piano"};
  CHECK(f.send(Message::noteOn(1, 60, 100)) == std::vector{to(kIntegra, Message::noteOn(1, 60, 100))});
  f.send(Message::noteOff(1, 60));
  // Pinned: always plays.
  f.track("pad").pinned = true;
  CHECK(f.send(Message::noteOn(1, 62, 100)).size() == 2);
  f.send(Message::noteOff(1, 62));
  // Several selected: a layer.
  f.track("pad").pinned = false;
  f.rig.selected = {"piano", "bass"};
  CHECK(f.send(Message::noteOn(1, 64, 100)).size() == 2);
  f.send(Message::noteOff(1, 64));
  // All: back to every track.
  f.rig.playMode = Rig::PlayMode::All;
  CHECK(f.send(Message::noteOn(1, 65, 100)).size() == 3);
}

TEST_CASE("play mode Selected: switching tracks lets held notes and the pedal finish") {
  Fixture f;
  f.add("piano");
  f.add("bass", kJv);
  f.rig.playMode = Rig::PlayMode::Selected;
  f.rig.selected = {"piano"};
  f.send(Message::cc(1, 64, 127));
  f.send(Message::noteOn(1, 60, 100));
  // Select bass while the key and pedal are down: nothing is cut.
  CHECK(f.edit([](Rig& r) { r.selected = {"bass"}; }).empty());
  // The key goes up: its Note Off still reaches the piano.
  CHECK(f.send(Message::noteOff(1, 60)) == std::vector{to(kIntegra, Message::noteOff(1, 60))});
  // Pedal up: the bass gets it as usual, and the piano too, so it stops sustaining.
  const auto up = f.send(Message::cc(1, 64, 0));
  CHECK(std::ranges::count(up, to(kIntegra, Message::cc(1, 64, 0))) == 1);
  CHECK(std::ranges::count(up, to(kJv, Message::cc(1, 64, 0))) == 1);
}

TEST_CASE("play mode, selection and pins are saved in the rig") {
  Rig rig;
  Track t;
  t.id = "a";
  t.pinned = true;
  rig.tracks.push_back(t);
  rig.playMode = Rig::PlayMode::Selected;
  rig.selected = {"a", "gone"};
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->playMode == Rig::PlayMode::Selected);
  CHECK(back->selected == std::vector<std::string>{"a"});  // unknown ids dropped
  CHECK(back->tracks[0].pinned);
}

TEST_CASE("performances: capture, recall, modified, update") {
  Rig rig;
  Track piano;
  piano.id = "piano";
  piano.program = 3;
  rig.tracks = {piano};
  rig.performances.push_back(rig.capture("Ballad"));
  rig.currentPerformance = 0;
  CHECK_FALSE(rig.performanceModified());

  // Another song: two tracks, play mode Selected.
  Track bass;
  bass.id = "bass";
  bass.highNote = 47;
  rig.tracks.push_back(bass);
  rig.playMode = Rig::PlayMode::Selected;
  CHECK(rig.performanceModified());
  rig.performances.push_back(rig.capture("Jazz trio"));
  rig.currentPerformance = 1;
  CHECK_FALSE(rig.performanceModified());
  // The selection alone doesn't count as a change.
  rig.selected = {"bass"};
  CHECK_FALSE(rig.performanceModified());

  rig.recall(0);
  CHECK(rig.tracks.size() == 1);
  CHECK(rig.playMode == Rig::PlayMode::All);
  CHECK(rig.currentPerformance == 0);
  rig.tracks[0].program = 9;
  CHECK(rig.performanceModified());
  rig.updatePerformance();
  CHECK_FALSE(rig.performanceModified());
  CHECK(rig.performances[0].tracks[0].program == 9);
  CHECK(rig.performances[0].name == "Ballad");

  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->performances == rig.performances);
  CHECK(back->currentPerformance == 0);
}

TEST_CASE("performance switch: program changes from the pedal switch, not the modules") {
  Fixture f;
  f.add("piano");
  const PortRef pedal{"FCB1010", 0};
  f.rig.performanceSwitch = {true, {Source::Kind::Port, pedal, {}}, 16};
  // From the pedal on channel 16: a switch, not routed.
  CHECK(f.rig.isPerformanceSwitch(pedal, Message::programChange(16, 4)));
  CHECK(f.send(Message::programChange(16, 4), pedal).empty());
  // Other channel or other input: an ordinary program change for the tracks.
  CHECK_FALSE(f.rig.isPerformanceSwitch(pedal, Message::programChange(1, 4)));
  CHECK_FALSE(f.rig.isPerformanceSwitch(kKeys, Message::programChange(16, 4)));
  CHECK(f.send(Message::programChange(16, 4)).size() == 1);
  // Off: nothing is a switch.
  f.rig.performanceSwitch.enabled = false;
  CHECK_FALSE(f.rig.isPerformanceSwitch(pedal, Message::programChange(16, 4)));

  f.rig.performanceSwitch.enabled = true;
  f.rig.clockOutputs = {PortRef{"MPC Studio", 0}};
  auto back = rigFromJson(rigToJson(f.rig));
  REQUIRE(back);
  CHECK(back->performanceSwitch == f.rig.performanceSwitch);
  CHECK(back->clockOutputs == f.rig.clockOutputs);
}

TEST_CASE("router: a track with no input plays nothing - one with no output sends nothing") {
  Fixture f;
  auto& a = f.add("a");
  a.in = {Source::Kind::None, {}, {}};
  CHECK(f.send(Message::noteOn(1, 60, 100)).empty());
  CHECK(f.send(Message::noteOn(1, 60, 100), kPads).empty());
  // It still sends its setup (e.g. an effects unit's patch).
  f.track("a").program = 4;
  f.track("a").outChannel = 14;
  f.track("a").volume = f.track("a").pan = -1;
  std::vector<Routed> setup;
  Router::setup(f.track("a"), nullptr, setup);
  CHECK(setup == std::vector{to(kIntegra, Message::programChange(14, 4))});

  f.track("a").in = Source{};
  f.track("a").out = Sink{};  // no output
  CHECK(f.send(Message::noteOn(1, 61, 100)).empty());
  CHECK(f.router.heldNotes() == 0);
  setup.clear();
  Router::setup(f.track("a"), nullptr, setup);
  CHECK(setup.empty());
}

TEST_CASE("rig file: no input and no output survive a save") {
  Rig rig;
  Track t;
  t.id = "a";
  t.in = {Source::Kind::None, {}, {}};
  rig.tracks.push_back(t);
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->tracks[0].in.kind == Source::Kind::None);
  CHECK(back->tracks[0].out.port.name.empty());
}

TEST_CASE("router: software instruments are outputs like ports") {
  const Sink grand = Sink::toInstrument("the-grand-3");
  Fixture f;
  f.add("piano", grand).highNote = 59;  // a split: piano below middle C
  f.add("pad");                         // the INTEGRA-7 above
  f.track("pad").lowNote = 60;
  CHECK(f.send(Message::noteOn(1, 48, 90)) == std::vector{to(grand, Message::noteOn(1, 48, 90))});
  CHECK(f.send(Message::noteOn(1, 72, 90)) == std::vector{to(kIntegra, Message::noteOn(1, 72, 90))});
  // An instrument is never "the device it came from", whatever port the notes come in on.
  CHECK(f.send(Message::noteOff(1, 48, 0), kPads).empty());  // held from the keys, not the pads
  CHECK(f.send(Message::noteOff(1, 48, 0)) == std::vector{to(grand, Message::noteOff(1, 48, 0))});
  // Muting the piano track releases what it holds on the instrument.
  f.send(Message::noteOn(1, 50, 90));
  const auto released = f.edit([](Rig& r) { std::ranges::find(r.tracks, "piano", &Track::id)->mute = true; });
  CHECK(std::ranges::contains(released, to(grand, Message::noteOff(1, 50, 0))));
  // Panic covers instruments too.
  f.out.clear();
  f.router.panic({grand}, f.out);
  CHECK(std::ranges::contains(f.out, to(grand, Message::cc(1, 123, 0))));
}

TEST_CASE("router: a software instrument's sound is a program change, bank select past 128") {
  const Sink halion = Sink::toInstrument("halion-sonic");
  Fixture f;
  auto& t = f.add("strings", halion);
  t.outChannel = 2;
  t.volume = t.pan = -1;
  t.program = 199 % 128;  // its sound 200
  t.bankMsb = 199 / 128;
  std::vector<Routed> setup;
  Router::setup(t, nullptr, setup);  // as sent when the instrument has loaded
  CHECK(setup == std::vector{to(halion, Message::cc(2, 0, 1)), to(halion, Message::programChange(2, 71))});
  // Picking another sound sends it at once.
  const auto sent = f.edit([](Rig& r) {
    auto& s = *std::ranges::find(r.tracks, "strings", &Track::id);
    s.program = 4;
    s.bankMsb = -1;
  });
  CHECK(std::ranges::contains(sent, to(halion, Message::programChange(2, 4))));
}

TEST_CASE("router: a track to an instrument that isn't set sends nothing") {
  Fixture f;
  f.add("x", Sink::toInstrument(""));
  CHECK(f.send(Message::noteOn(1, 60, 100)).empty());
}

TEST_CASE("router: the on-screen keyboard plays every track that has an input") {
  Fixture f;
  f.add("all");                                                // All MIDI In
  f.add("pads").in = Source{Source::Kind::Port, kPads, {}};    // one port
  f.track("pads").out = kJv;
  f.add("none").in = Source{Source::Kind::None, {}, {}};       // no input: never
  const PortRef screen{std::string(kScreenKeyboard), 0, 0};
  const auto out = f.send(Message::noteOn(1, 60, 90), screen);
  CHECK(out == std::vector{to(kIntegra, Message::noteOn(1, 60, 90)), to(kJv, Message::noteOn(1, 60, 90))});
}

TEST_CASE("router: the same key again with no release plays again, held once") {
  Fixture f;
  f.add("a");
  f.send(Message::noteOn(1, 36, 100), kPads);
  CHECK(f.send(Message::noteOn(1, 36, 80), kPads) ==
        std::vector{to(kIntegra, Message::noteOff(1, 36)), to(kIntegra, Message::noteOn(1, 36, 80))});
  CHECK(f.router.heldNotes() == 1);
  CHECK(f.send(Message::noteOff(1, 36), kPads) == std::vector{to(kIntegra, Message::noteOff(1, 36))});
  CHECK(f.router.heldNotes() == 0);
}

TEST_CASE("router: an input unplugged with keys and the pedal down lets go of them") {
  Fixture f;
  f.add("a");
  f.send(Message::noteOn(1, 60, 100), kKeys);
  f.send(Message::cc(1, 64, 127), kKeys);
  f.send(Message::noteOn(1, 64, 100), kPads);
  std::vector<Routed> out;
  f.router.releaseFrom(kKeys, out);
  CHECK(out == std::vector{to(kIntegra, Message::noteOff(1, 60)), to(kIntegra, Message::cc(1, 64, 0))});
  CHECK(f.router.heldNotes() == 1);  // the pads' note still sounds
  // The same key from another keyboard sounds now.
  CHECK(f.send(Message::noteOn(1, 60, 90), kPads) == std::vector{to(kIntegra, Message::noteOn(1, 60, 90))});
}

namespace {
int count(const std::vector<Routed>& v, Type type) {
  return static_cast<int>(std::ranges::count_if(v, [&](const Routed& r) { return r.msg.type() == type; }));
}
}  // namespace

TEST_CASE("router: the same key again many times, held once - one Note Off at the end") {
  Fixture f;
  f.add("a").transpose = 12;
  f.add("b", kJv);
  for (int i = 0; i < 5; ++i) {
    const auto out = f.send(Message::noteOn(1, 36, 100 - i), kPads);
    CAPTURE(i);
    CHECK(count(out, Type::NoteOn) == 2);
    CHECK(count(out, Type::NoteOff) == (i == 0 ? 0 : 2));  // each output lets go before it plays again
    CHECK(f.router.heldNotes() == 2);
  }
  CHECK(f.send(Message::noteOff(1, 36), kPads) ==
        std::vector{to(kJv, Message::noteOff(1, 36)), to(kIntegra, Message::noteOff(1, 48))});
  CHECK(f.router.heldNotes() == 0);
  CHECK(f.send(Message::noteOff(1, 36), kPads).empty());  // a second release: nothing held, nothing sent
}

TEST_CASE("router: the same key again on two layered tracks of one part starts the note once") {
  // As "two layered tracks on one part ... start the note once", but pressed again with no
  // release: the module must again get one Note On per press, or the single Note Off at the
  // end leaves a voice ringing (each layer's Note On differs in velocity, so emit() alone
  // wouldn't fold them).
  Fixture f;
  f.add("piano").velCurve = 40;
  auto& s = f.add("strings");
  s.velMin = 40;
  s.velMax = 90;
  CHECK(count(f.send(Message::noteOn(1, 60, 64), kPads), Type::NoteOn) == 1);
  const auto again = f.send(Message::noteOn(1, 60, 64), kPads);
  CHECK(count(again, Type::NoteOff) == 1);
  CHECK(count(again, Type::NoteOn) == 1);
  CHECK(f.send(Message::noteOff(1, 60), kPads) == std::vector{to(kIntegra, Message::noteOff(1, 60))});
}

TEST_CASE("router: the wheel let go after another track was selected brings the first one's bend back") {
  Fixture f;
  f.add("a").outChannel = 1;
  f.add("b", kJv).outChannel = 1;
  f.rig.playMode = Rig::PlayMode::Selected;
  f.rig.selected = {"a"};
  f.send(Message::pitchBend(1, 4000));
  f.edit([](Rig& r) { r.selected = {"b"}; });
  auto got = f.send(Message::pitchBend(1, 0));
  CHECK(std::ranges::count(got, Routed{kIntegra, Message::pitchBend(1, 0), "a"}) == 1);
  got = f.send(Message::pitchBend(1, 500));  // back at the middle: no longer its track
  CHECK(std::ranges::none_of(got, [](const Routed& r) { return r.sink == kIntegra; }));
}
