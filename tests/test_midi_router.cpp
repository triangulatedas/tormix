#include <doctest/doctest.h>

#include <algorithm>

#include "oqm/midi/router.hpp"

using namespace oqm::midi;

namespace {

const PortRef kKeys{"KeyLab mkII 88 MIDI", 0};
const PortRef kPads{"Pads", 0};
const Sink kIntegra{{"INTEGRA-7", 0}};
const Sink kJv{{"MIDISPORT 1 A", 0}};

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
  t.velScale = 50;
  t.velOffset = 10;
  CHECK(f.send(Message::noteOn(1, 60, 100)) == std::vector{to(kIntegra, Message::noteOn(1, 72, 60))});
  CHECK(f.send(Message::noteOn(1, 47, 100)).empty());  // below range
  CHECK(f.send(Message::noteOn(1, 72, 100)).empty());  // above range
  CHECK(f.send(Message::noteOn(1, 50, 1)) == std::vector{to(kIntegra, Message::noteOn(1, 62, 11))});
  // Poly aftertouch follows range and transpose.
  CHECK(f.send(Message{0xA0, 60, 30}) == std::vector{to(kIntegra, Message{0xA0, 72, 30})});
  CHECK(f.send(Message{0xA0, 40, 30}).empty());

  // Velocity is clamped to 1..127 (a Note On must not turn into a Note Off).
  f.track("a").velScale = 0;
  f.track("a").velOffset = 0;
  CHECK(f.send(Message::noteOn(1, 55, 100)).front().msg.velocity() == 1);
  f.track("a").velScale = 200;
  CHECK(f.send(Message::noteOn(1, 56, 100)).front().msg.velocity() == 127);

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
