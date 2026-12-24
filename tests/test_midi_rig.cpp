#include <doctest/doctest.h>

#include "tormix/midi/input_help.hpp"
#include "temp_dir.hpp"

#include <algorithm>
#include <filesystem>
#include <numeric>

#include <nlohmann/json.hpp>

#include "tormix/audio/rack.hpp"
#include "tormix/midi/cubase.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/sysex.hpp"
#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/router.hpp"

using namespace tormix::midi;

namespace {

PortInfo port(std::string name, int index = 0, std::uint64_t location = 0, Direction d = Direction::In) {
  return {{std::move(name), index, location}, d, {}, {}, true};
}

Rig sampleRig() {
  Rig rig;
  rig.groups.push_back({std::string(kAllInputs), "All MIDI In", {{"KeyLab mkII 88 MIDI", 0, 0}, {"MIDISPORT 1 A", 0, 42}}});
  Track a;
  a.id = "integra";
  a.name = "Integra piano";
  a.color = "#3366CC";
  a.kind = "keys";
  a.out.port = {"INTEGRA-7", 0, 0x00123000};
  a.outChannel = 3;
  a.profile = "gs";
  a.volume = 90;
  a.pan = -1;
  a.program = 4;
  a.bankMsb = 87;
  a.bankLsb = 64;
  a.transpose = -12;
  a.velCurve = 30;
  a.velMin = 20;
  a.velMax = 110;
  a.lowNote = 21;
  a.highNote = 59;
  a.pass.sysex = true;
  a.pass.cc = false;
  a.solo = true;
  Track b;
  b.id = "jv";
  b.in = {Source::Kind::Port, {"MIDISPORT 2 A", 1, 0}, {}};
  b.inChannel = 10;
  b.out.port = {"MIDISPORT 2 A", 0, 0};
  b.enabled = false;
  b.mute = true;
  rig.tracks = {a, b};
  return rig;
}

}  // namespace

TEST_CASE("rig file: JSON round trip") {
  const Rig rig = sampleRig();
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->tracks == rig.tracks);
  CHECK(back->tracks[0].kind == "keys");  // the track's symbol
  REQUIRE(back->groups.size() == 1);
  CHECK(back->groups[0].id == "all");
  CHECK(back->groups[0].members == rig.groups[0].members);
  // USB locations survive too (they are not part of == when only one side has one).
  CHECK(back->tracks[0].out.port.location == 0x00123000);
}

TEST_CASE("rig file: the instruments' level") {
  Rig rig = sampleRig();
  CHECK(rig.audio.levelDb == 0.0);
  CHECK_FALSE(rigToJson(rig).contains("\"level\""));  // 0 dB isn't written
  rig.audio.levelDb = -10.0;
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->audio.levelDb == -10.0);
  CHECK(back->audio == rig.audio);
  // Out of range is clamped.
  auto loud = rigFromJson(R"({"version": 1, "audio": {"level": 6}})");
  REQUIRE(loud);
  CHECK(loud->audio.levelDb == 0.0);
  CHECK(tormix::audio::Rack::gainOf(-20.0) == doctest::Approx(0.1f));
  CHECK(tormix::audio::Rack::gainOf(0.0) == 1.0f);
}

TEST_CASE("rig file: old velocity scale/offset become min/max") {
  auto j = nlohmann::json::parse(rigToJson(sampleRig()));
  auto& t = j["tracks"][0];
  t.erase("velocityCurve");
  t.erase("velocityMin");
  t.erase("velocityMax");
  t["velocityScale"] = 50;
  t["velocityOffset"] = 10;
  auto back = rigFromJson(j.dump());
  REQUIRE(back);
  CHECK(back->tracks[0].velCurve == 0);
  CHECK(back->tracks[0].velMin == 11);   // 1 * 50% + 10, rounded
  CHECK(back->tracks[0].velMax == 74);   // 127 * 50% + 10, rounded
}

TEST_CASE("rig file: save and load") {
  const auto file = tormix::test::tempPath("tormix_test_rig.json");
  REQUIRE(saveRig(sampleRig(), file));
  auto back = loadRig(file);
  REQUIRE(back);
  CHECK(back->tracks == sampleRig().tracks);
  std::filesystem::remove(file);
  CHECK_FALSE(loadRig(file));
}

TEST_CASE("rig file: tolerant reading") {
  // Missing fields take defaults; bad numbers are clamped; duplicate or empty ids are renamed.
  auto rig = rigFromJson(R"({"tracks": [
      {"id": "a", "out": {"port": {"name": "X"}}, "volume": 500, "transpose": -99, "program": -7},
      {"id": "a"},
      {"name": "no id", "in": {"port": {"name": "K", "index": 1}}}
  ]})");
  REQUIRE(rig);
  REQUIRE(rig->tracks.size() == 3);
  const auto& a = rig->tracks[0];
  CHECK(a.out.port.name == "X");
  CHECK(a.volume == 127);
  CHECK(a.transpose == -48);
  CHECK(a.program == -1);  // a negative is "don't send", not program 1
  CHECK(a.pan == 64);
  CHECK(a.in.kind == Source::Kind::Group);
  CHECK(a.in.groupId == "all");
  CHECK(a.pass.notes);
  CHECK_FALSE(a.pass.sysex);
  CHECK(rig->tracks[1].id == "track2");
  CHECK(rig->tracks[2].id == "track3");
  CHECK(rig->tracks[2].in.port == PortRef{"K", 1, 0});

  CHECK_FALSE(rigFromJson("not json"));
  CHECK_FALSE(rigFromJson(R"({"version": 99})"));
  CHECK_FALSE(rigFromJson(R"([1, 2])"));
}

TEST_CASE("ports: identity uses the USB location when known") {
  CHECK(PortRef{"A", 0, 0} == PortRef{"A", 0, 0});
  CHECK(PortRef{"A", 0, 0} != PortRef{"A", 1, 0});
  CHECK(PortRef{"A", 0, 5} == PortRef{"A", 1, 5});  // index doesn't matter with a location
  CHECK(PortRef{"A", 0, 5} != PortRef{"A", 0, 6});
  CHECK(PortRef{"A", 0, 5} != PortRef{"A", 0, 0});
}

TEST_CASE("resolvePorts") {
  const std::vector<PortInfo> twinsIn{port("MIDISPORT A", 0, 100), port("MIDISPORT A", 1, 200)};

  SUBCASE("saved without location: matched by index, location filled in") {
    Rig rig;
    rig.groups.push_back({"all", "All", {{"MIDISPORT A", 1, 0}}});
    CHECK(resolvePorts(rig, twinsIn, {}));
    CHECK(rig.groups[0].members == std::set<PortRef>{{"MIDISPORT A", 1, 200}});
    CHECK_FALSE(resolvePorts(rig, twinsIn, {}));  // nothing more to do
  }
  SUBCASE("twins: each keeps its own unit, whatever the index") {
    Rig rig;
    Track t;
    t.in = {Source::Kind::Port, {"MIDISPORT A", 0, 200}, {}};
    rig.tracks.push_back(t);
    // The unit at 100 is unplugged: the one at 200 becomes index 0 and is still found.
    CHECK(resolvePorts(rig, {port("MIDISPORT A", 0, 200)}, {}) == false);
    CHECK(rig.tracks[0].in.port == PortRef{"MIDISPORT A", 0, 200});
  }
  SUBCASE("twins: a track on the unplugged unit does not jump to the other one") {
    Rig rig;
    Track a, b;
    a.id = "a";
    a.in = {Source::Kind::Port, {"MIDISPORT A", 0, 100}, {}};
    b.id = "b";
    b.in = {Source::Kind::Port, {"MIDISPORT A", 1, 200}, {}};
    rig.tracks = {a, b};
    resolvePorts(rig, {port("MIDISPORT A", 0, 200)}, {});
    CHECK(rig.tracks[0].in.port.location == 100);  // a still waits for its own unit
    CHECK(rig.tracks[1].in.port == PortRef{"MIDISPORT A", 0, 200});
    CHECK(rig.tracks[1].in.port.index == 0);        // b's unit is now the only one, so no "#2"
  }
  SUBCASE("a single device moved to another USB socket is found again") {
    Rig rig;
    Track t;
    t.out.port = {"INTEGRA-7", 0, 100};
    rig.tracks.push_back(t);
    CHECK(resolvePorts(rig, {}, {port("INTEGRA-7", 0, 300, Direction::Out)}));
    CHECK(rig.tracks[0].out.port.location == 300);
  }
  SUBCASE("a port's sound lists follow it to another socket, and twins on one device keep their places") {
    Rig rig;
    Track t;
    t.out.port = {"INTEGRA-7", 0, 100};
    rig.tracks.push_back(t);
    rig.setInstruments({"INTEGRA-7", 0, 100}, {"gm"});
    auto moved = port("INTEGRA-7", 0, 300, Direction::Out);
    moved.ref.sibling = 1;
    CHECK(resolvePorts(rig, {}, {moved}));
    CHECK(rig.tracks[0].out.port == moved.ref);
    CHECK(rig.instrumentsSetUp(moved.ref));
    CHECK_FALSE(resolvePorts(rig, {}, {moved}));
  }
  SUBCASE("not connected: left as saved") {
    Rig rig;
    Track t;
    t.out.port = {"JV-1080", 0, 0};
    rig.tracks.push_back(t);
    CHECK_FALSE(resolvePorts(rig, twinsIn, {}));
    CHECK(rig.tracks[0].out.port == PortRef{"JV-1080", 0, 0});
  }
}

TEST_CASE("built-in instrument profiles") {
  Rig rig;
  const auto* gm = rig.profile("gm");
  REQUIRE(gm);
  CHECK(gm->patches.size() == 128);
  CHECK(gm->patches.front().name == "Acoustic Grand Piano");
  CHECK(gm->patches.back().name == "Gunshot");
  CHECK(gm->patches[40].category == "Strings");  // Violin, program 41
  CHECK(gm->drumNotes.at(35) == "Acoustic Bass Drum");
  CHECK(gm->drumNotes.at(81) == "Open Triangle");
  CHECK(gm->drumNotes.size() == 47);
  CHECK(rig.profile("gs"));
  CHECK(rig.profile("xg")->patches.back().bankMsb == 127);
  CHECK(rig.profile("") == nullptr);
  CHECK(rig.profile("nope") == nullptr);
  // An imported profile with the same id wins over the built-in one.
  rig.profiles.push_back({.id = "gm", .name = "My GM"});
  CHECK(rig.profile("gm")->name == "My GM");
}

TEST_CASE("profiles decide what setup sends") {
  Track t;
  t.out.port = {"Synth", 0, 0};
  t.program = 10;
  t.bankMsb = 1;
  t.bankLsb = 2;
  t.volume = 100;
  t.pan = 64;
  Rig rig;
  auto types = [&](std::string_view profile) {
    std::vector<Routed> out;
    Router::setup(t, rig.profile(profile), out);
    std::vector<int> cc;  // CC numbers, -1 for program change
    for (const auto& r : out) cc.push_back(r.msg.type() == Type::ProgramChange ? -1 : r.msg.controller());
    return cc;
  };
  CHECK(types("") == std::vector{0, 32, -1, 7, 10});
  CHECK(types("gm") == std::vector{-1, 7, 10});  // GM 1: no bank select
  CHECK(types("gs") == std::vector{0, 32, -1, 7, 10});
  CHECK(types("analog").empty());
  // Bank select only goes with a program change.
  t.program = -1;
  CHECK(types("").empty() == false);
  CHECK(types("") == std::vector{7, 10});
}

TEST_CASE("changing a track's profile sends its setup again") {
  Rig before;
  Track t;
  t.id = "a";
  t.out.port = {"Synth", 0, 0};
  t.program = 3;
  before.tracks.push_back(t);
  Rig after = before;
  after.tracks[0].profile = "analog";
  Router r;
  std::vector<Routed> out;
  r.rigChanged(before, after, out);
  CHECK(out.empty());  // analog: nothing it understands
  r.rigChanged(after, before, out);
  CHECK(out.size() == 3);  // program, volume, pan
}

TEST_CASE("built-in INTEGRA-7 profile") {
  Rig rig;
  const auto* p = rig.profile(kProfileIntegra7);
  REQUIRE(p);  // the embedded JSON parsed
  CHECK(p->name == "Roland INTEGRA-7");
  CHECK(p->patches.size() == 6023);
  CHECK(p->bank == InstrumentProfile::Bank::MsbLsb);
  // SN-A "Full Grand 1": MSB 89, LSB 64, program 1 (sent as 0).
  const auto& first = p->patches.front();
  CHECK(first.name == "Full Grand 1");
  CHECK(first.bankMsb == 89);
  CHECK(first.bankLsb == 64);
  CHECK(first.program == 0);
  CHECK(first.category == "Acoustic Piano");
  CHECK(first.group == "SuperNATURAL / Acoustic Preset Tones");
  CHECK_FALSE(first.drums);
  // GM2 drum kits are marked as drums, and no Studio Sets (MSB 85) are listed.
  CHECK(std::ranges::any_of(p->patches, [](const Patch& x) { return x.drums && x.name == "GM2 STANDARD"; }));
  CHECK(std::ranges::none_of(p->patches, [](const Patch& x) { return x.bankMsb == 85; }));
  // It is the default for the INTEGRA-7 output.
  CHECK(profileForPort({}, "INTEGRA-7") == p);
  CHECK(profileForPort({}, "MIDISPORT 1 A") == nullptr);
}

TEST_CASE("instrument file round trip") {
  InstrumentProfile p;
  p.id = "jv1080";
  p.name = "Roland JV-1080";
  p.manufacturer = "Roland";
  p.ports = {"MIDISPORT 1 A"};
  p.panCc = false;
  p.bank = InstrumentProfile::Bank::Msb;
  p.patches = {{80, -1, 0, "A.Piano 1", "Piano", "Preset A", false},
               {80, -1, 1, "A.Piano 2", "Piano", "Preset A", false},
               {81, -1, 0, "Kit 1", "Drums", "Preset B", true}};
  p.drumNotes = {{36, "Kick"}};
  p.ccNames = {{74, "Cutoff"}};
  auto back = profileFromJson(profileToJson(p));
  REQUIRE(back);
  CHECK(back->id == p.id);
  CHECK(back->name == p.name);
  CHECK(back->ports == p.ports);
  CHECK_FALSE(back->panCc);
  CHECK(back->bank == InstrumentProfile::Bank::Msb);
  REQUIRE(back->patches.size() == 3);
  CHECK(back->patches[1].name == "A.Piano 2");
  CHECK(back->patches[1].bankLsb == -1);
  CHECK(back->patches[2].drums);
  CHECK(back->patches[2].group == "Preset B");
  CHECK(back->drumNotes == p.drumNotes);
  CHECK(back->ccNames == p.ccNames);

  CHECK_FALSE(profileFromJson(R"({"id": "x"})"));  // no format marker
  CHECK_FALSE(profileFromJson(R"({"format": "tormix-instrument"})"));  // no id
  CHECK_FALSE(profileFromJson("nope"));
}

TEST_CASE("every embedded device profile loads") {
  Rig rig;
  for (auto id : {"integra-7", "mc-101", "se-02", "td-25", "d-05", "gr-55", "midiverb-4"}) {
    CAPTURE(id);
    CHECK(rig.profile(id) != nullptr);
  }
  const auto* se02 = rig.profile("se-02");
  REQUIRE(se02);
  CHECK(se02->patches.size() == 512);
  CHECK(se02->bank == InstrumentProfile::Bank::Msb);
  CHECK_FALSE(se02->panCc);
  CHECK(se02->patches[128].name == "B-001");  // bank B = CC0 1
  CHECK(se02->patches[128].bankMsb == 1);
  CHECK(se02->ccNames.at(74) == "Filter Cutoff");

  const auto* td25 = rig.profile("td-25");
  REQUIRE(td25);
  CHECK(td25->patches.size() == 36);
  // Grouped by style; program = (variation - 1) * 6 + style, as checked on the unit.
  CHECK(td25->patches[0].name == "Custom Maple");
  CHECK(td25->patches[0].program == 0);
  CHECK(td25->patches[1].name == "Pop");
  CHECK(td25->patches[1].program == 6);
  CHECK(td25->patches[6].name == "Rock Stage");
  CHECK(td25->patches[6].program == 1);
  CHECK(td25->patches[14].name == "Metal Live");
  CHECK(td25->patches[14].program == 14);
  CHECK(td25->patches[35].name == "User Kit (Electro 6)");
  CHECK(td25->patches[35].program == 35);
  CHECK(td25->patches[0].drums);
  CHECK(td25->drumNotes.at(36) == "Kick");  // the V-Drums map, confirmed on the unit
  CHECK(td25->drumNotes.at(26) == "HH Open Edge");
  CHECK(td25->drumNotes.at(21) == "Crash2 Bow");  // the user's unit (Pad Note Number setting)
  CHECK(td25->ccNames.at(4) == "HH Pedal");

  const auto* mv4 = rig.profile("midiverb-4");
  REQUIRE(mv4);
  CHECK(mv4->patches.size() == 256);
  CHECK(mv4->bank == InstrumentProfile::Bank::Msb);
  CHECK(mv4->patches[18].name == "018 Large Hl");  // Preset bank: CC0 0
  CHECK(mv4->patches[18].bankMsb == 0);
  CHECK(mv4->patches[128].bankMsb == 1);  // User bank: CC0 1
  CHECK(mv4->patches[255].name == "User 127");

  const auto* mc101 = rig.profile("mc-101");
  REQUIRE(mc101);
  CHECK(mc101->patches.size() == 16);
  CHECK(mc101->bank == InstrumentProfile::Bank::None);
}

TEST_CASE("device channels: the user's per port, else the sound list's - saved") {
  Rig rig;
  const PortRef td25{"TD-25", 0, 3}, other{"MIDISPORT 1 B", 0, 4};
  CHECK(rig.channelFor(td25) == 10);   // the built-in TD-25 list (by port name)
  CHECK(rig.channelFor(other) == 0);   // GM and friends: not fixed
  rig.setPortChannel(other, 14);
  CHECK(rig.channelFor(other) == 14);
  rig.setPortChannel(td25, 9);         // the user's setting wins over the list's
  CHECK(rig.channelFor(td25) == 9);
  rig.setPortChannel(td25, 0);         // back to the list's
  CHECK(rig.channelFor(td25) == 10);

  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->portChannel(other) == 14);
  CHECK(back->portChannel(td25) == 0);

  // A profile file keeps its channel.
  InstrumentProfile p;
  p.id = "x";
  p.name = "X";
  p.channel = 14;
  auto again = profileFromJson(profileToJson(p));
  REQUIRE(again);
  CHECK(again->channel == 14);
}

TEST_CASE("port names: per direction, saved, and used for display") {
  Rig rig;
  const PortRef a{"MIDISPORT 1 A", 0, 0x123000};
  rig.setPortName(Direction::Out, a, "U-110");
  rig.setPortName(Direction::In, a, "TD-25 pads");
  CHECK(rig.displayName(Direction::Out, a) == "U-110");
  CHECK(rig.displayName(Direction::In, a) == "TD-25 pads");
  CHECK(rig.displayName(Direction::Out, {"INTEGRA-7", 0, 0}) == "INTEGRA-7");
  rig.setPortName(Direction::Out, a, "JV-1080");  // rename replaces
  CHECK(rig.portNames.size() == 2);
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->portName(Direction::Out, a) == "JV-1080");
  CHECK(back->portName(Direction::In, a) == "TD-25 pads");
  rig.setPortName(Direction::In, a, "");  // "" removes
  CHECK(rig.portName(Direction::In, a).empty());
  CHECK(rig.portNames.size() == 1);
}

TEST_CASE("Cubase Port Setup.xml") {
  // Shaped like Cubase 15's file (macOS), including an audio port to skip.
  const char* xml = R"(<?xml version="1.0" encoding="utf-8"?><PortSetup>   <list name="PortDescriptors" type="list">
      <item>         <string name="ID" value="O|626C746E|Built-in Audio 1"/>         <string name="Type" value="audio"/>
         <string name="UserName" value="1" wide="true"/>      </item>
      <item>         <string name="ID" value="I|MIDI System|837604492"/>         <string name="Type" value="midi"/>
         <string name="Subtype" value="system"/>         <string name="SysName" value="MIDISPORT 2x2 Anniv A " wide="true"/>
         <string name="UserName" value="U110" wide="true"/>      </item>
      <item>         <string name="ID" value="O|MIDI System|-1881898466"/>         <string name="Type" value="midi"/>
         <string name="SysName" value="Quantum HD 8 MIDI" wide="true"/>
         <string name="UserName" value="SE-02 &amp; friends" wide="true"/>         <int name="Hidden" value="1"/>      </item>
      <item>         <string name="ID" value="I|MIDI System|-238293546"/>         <string name="Type" value="midi"/>
         <string name="SysName" value="INTEGRA-7" wide="true"/>         <string name="UserName" value="" wide="true"/>      </item>
      <item>         <string name="ID" value="O|MIDI System|1496707415"/>         <string name="UserName" value="U-110" wide="true"/>      </item>
   </list></PortSetup>)";
  const auto names = parseCubasePortSetup(xml);
  REQUIRE(names.size() == 4);
  CHECK(names[3].userName == "U-110");  // Cubase 14's short form: only ID and UserName
  CHECK(names[3].direction == Direction::Out);
  CHECK(names[0].direction == Direction::In);
  CHECK(names[0].uniqueId == 837604492);
  CHECK(names[0].systemName == "MIDISPORT 2x2 Anniv A");
  CHECK(names[0].userName == "U110");
  CHECK(names[1].direction == Direction::Out);
  CHECK(names[1].uniqueId == -1881898466);
  CHECK(names[1].userName == "SE-02 & friends");
  CHECK(names[1].hidden);
  CHECK(names[2].userName.empty());

  // Matched by unique id, whatever the port is called now (renamed in Audio MIDI Setup).
  std::vector<PortInfo> ins{{{"MIDISPORT 1 A", 0, 5}, Direction::In, {}, {}, true, 837604492},
                            {{"INTEGRA-7", 0, 6}, Direction::In, {}, {}, true, -238293546}};
  std::vector<PortInfo> outs{{{"Quantum HD 8 MIDI", 0, 7}, Direction::Out, {}, {}, true, -1881898466}};
  Rig rig;
  CHECK(importCubaseNames(rig, names, ins, outs, false) == 2);
  CHECK(rig.portName(Direction::In, ins[0].ref) == "U110");
  CHECK(rig.portName(Direction::Out, outs[0].ref) == "SE-02 & friends");
  CHECK(rig.portName(Direction::In, ins[1].ref).empty());
  // Names the user set are kept unless replace is asked for.
  rig.setPortName(Direction::In, ins[0].ref, "My U-110");
  CHECK(importCubaseNames(rig, names, ins, outs, false) == 0);
  CHECK(rig.portName(Direction::In, ins[0].ref) == "My U-110");
  CHECK(importCubaseNames(rig, names, ins, outs, true) == 1);
  CHECK(rig.portName(Direction::In, ins[0].ref) == "U110");
}

TEST_CASE("Cubase Port Setup.xml: writing the rig's names back") {
  const std::string xml = R"(<?xml version="1.0" encoding="utf-8"?><PortSetup>   <list name="PortDescriptors" type="list">
      <item>         <string name="ID" value="O|626C746E|Built-in Audio 1"/>         <string name="Type" value="audio"/>
         <string name="UserName" value="1" wide="true"/>      </item>
      <item>         <string name="ID" value="I|MIDI System|837604492"/>         <string name="Type" value="midi"/>
         <string name="SysName" value="MIDISPORT 1 B " wide="true"/>
         <string name="UserName" value="MC-101" wide="true"/>         <int name="Hidden" value="1"/>      </item>
      <item>         <string name="ID" value="O|MIDI System|-1881898466"/>         <string name="Type" value="midi"/>
         <string name="SysName" value="Quantum HD 8 MIDI" wide="true"/>      </item>
      <item>         <string name="ID" value="I|MIDI System|-238293546"/>         <string name="Type" value="midi"/>
         <string name="SysName" value="INTEGRA-7" wide="true"/>         <string name="UserName" value="Integra" wide="true"/>      </item>
   </list></PortSetup>)";
  std::vector<PortInfo> ins{{{"MIDISPORT 1 B", 0, 5}, Direction::In, {}, {}, true, 837604492},
                            {{"INTEGRA-7", 0, 6}, Direction::In, {}, {}, true, -238293546},
                            {{"iRig MIDI 2", 0, 8}, Direction::In, {}, {}, true, 555}};
  std::vector<PortInfo> outs{{{"Quantum HD 8 MIDI", 0, 7}, Direction::Out, {}, {}, true, -1881898466}};
  Rig rig;
  rig.setPortName(Direction::In, ins[0].ref, "MidiVerb 4");
  rig.setPortName(Direction::Out, outs[0].ref, "SE-02 & co");
  rig.setPortName(Direction::In, ins[2].ref, "GX-700");  // Cubase hasn't seen it

  const auto ex = exportCubaseNames(xml, rig, ins, outs);
  CHECK(ex.changed == 2);
  // Renamed in place; the Hidden flag and everything around it stay.
  CHECK(ex.xml.find(R"(<string name="UserName" value="MidiVerb 4" wide="true"/>         <int name="Hidden" value="1"/>)") !=
        std::string::npos);
  // A port without a UserName gets one after its SysName, escaped.
  CHECK(ex.xml.find(R"(value="Quantum HD 8 MIDI" wide="true"/><string name="UserName" value="SE-02 &amp; co" wide="true"/>)") !=
        std::string::npos);
  // No name in the rig: Cubase's name stays; the audio port too.
  CHECK(ex.xml.find(R"(value="Integra")") != std::string::npos);
  CHECK(ex.xml.find(R"(value="O|626C746E|Built-in Audio 1"/>)") != std::string::npos);
  REQUIRE(ex.unknown.size() == 1);
  CHECK(ex.unknown[0] == "GX-700 (iRig MIDI 2, in)");
  // It reads back as written; writing again changes nothing.
  const auto back = parseCubasePortSetup(ex.xml);
  CHECK(back[0].userName == "MidiVerb 4");
  CHECK(back[0].hidden);
  CHECK(back[1].userName == "SE-02 & co");
  CHECK(exportCubaseNames(ex.xml, rig, ins, outs).changed == 0);
  // Only the two names differ from the original.
  CHECK(ex.xml.size() == xml.size() + std::string_view("MidiVerb 4").size() - std::string_view("MC-101").size() +
                             std::string_view(R"(<string name="UserName" value="SE-02 &amp; co" wide="true"/>)").size());
}

TEST_CASE("Cubase names: fallback by system name when the port got a new id") {
  std::vector<CubasePortName> names{
      {Direction::In, 111, "Quantum HD 8 MIDI", "SE-02", false},  // old id
      {Direction::In, 222, "Quantum HD 8 MIDI", "", false},       // the port's id now, unnamed
      {Direction::In, 333, "MIDISPORT A", "U110", false},         // twin: never by name
  };
  std::vector<PortInfo> ins{{{"Quantum HD 8 MIDI", 0, 1}, Direction::In, {}, {}, true, 222},
                            {{"MIDISPORT A", 0, 2}, Direction::In, {}, {}, true, 444},
                            {{"MIDISPORT A", 1, 3}, Direction::In, {}, {}, true, 555}};
  Rig rig;
  CHECK(importCubaseNames(rig, names, ins, {}, false) == 1);
  CHECK(rig.portName(Direction::In, ins[0].ref) == "SE-02");
  CHECK(rig.portName(Direction::In, ins[1].ref).empty());
  CHECK(rig.portName(Direction::In, ins[2].ref).empty());
  // When Cubase does name the current id, the old name is not used.
  names[1].userName = "Quantum";
  Rig rig2;
  importCubaseNames(rig2, names, ins, {}, false);
  CHECK(rig2.portName(Direction::In, ins[0].ref) == "Quantum");
}

TEST_CASE("Cubase Port Setup.xml on Windows: ports keyed by name") {
  // Shaped like Cubase 14's file on Windows: MIDI ports have only an ID, the system name.
  const std::string xml = R"(<?xml version="1.0" encoding="utf-8"?>
<PortSetup>
   <list name="Settings" type="list">
      <item>
         <string name="ID" value="O|INTEGRA-7|OUT"/>
         <string name="Role" value="left"/>
      </item>
      <item>
         <string name="ID" value="O|Windows MIDI|INTEGRA-7"/>
      </item>
      <item>
         <string name="ID" value="I|Windows MIDI|INTEGRA-7 CTRL"/>
         <string name="UserName" value="Integra ctrl" wide="true"/>
      </item>
      <item>
         <string name="ID" value="I|Windows MIDI|iRig MIDI 2"/>
      </item>
      <item>
         <string name="ID" value="I|Windows MIDI|MIDISPORT A"/>
         <string name="UserName" value="U110" wide="true"/>
      </item>
   </list>
</PortSetup>)";
  const auto names = parseCubasePortSetup(xml);
  REQUIRE(names.size() == 4);  // the audio port is skipped
  CHECK(names[0].direction == Direction::Out);
  CHECK(names[0].byName);
  CHECK(names[0].uniqueId == 0);
  CHECK(names[0].systemName == "INTEGRA-7");
  CHECK(names[1].systemName == "INTEGRA-7 CTRL");
  CHECK(names[1].userName == "Integra ctrl");

  // WinMM ports have no unique id; twins ("MIDISPORT A" twice) never match.
  std::vector<PortInfo> ins{{{"INTEGRA-7 CTRL", 0, 0}, Direction::In, {}, {}, true, 0},
                            {{"iRig MIDI 2", 0, 0}, Direction::In, {}, {}, true, 0},
                            {{"MIDISPORT A", 0, 0}, Direction::In, {}, {}, true, 0},
                            {{"MIDISPORT A", 1, 0}, Direction::In, {}, {}, true, 0},
                            {{"KeyLab mkII 61", 0, 0}, Direction::In, {}, {}, true, 0}};
  std::vector<PortInfo> outs{{{"INTEGRA-7", 0, 0}, Direction::Out, {}, {}, true, 0}};
  Rig rig;
  CHECK(importCubaseNames(rig, names, ins, outs, false) == 1);
  CHECK(rig.portName(Direction::In, ins[0].ref) == "Integra ctrl");
  CHECK(rig.portName(Direction::In, ins[2].ref).empty());
  CHECK(rig.portName(Direction::In, ins[3].ref).empty());

  // Writing back: a UserName goes in after the ID, or replaces Cubase's.
  rig.setPortName(Direction::Out, outs[0].ref, "INTEGRA-7 & co");
  rig.setPortName(Direction::In, ins[0].ref, "Integra");
  rig.setPortName(Direction::In, ins[2].ref, "MidiVerb");  // a twin: left alone
  rig.setPortName(Direction::In, ins[4].ref, "KeyLab");    // Cubase hasn't seen it
  const auto ex = exportCubaseNames(xml, rig, ins, outs);
  CHECK(ex.changed == 2);
  CHECK(ex.xml.find(R"(value="O|Windows MIDI|INTEGRA-7"/><string name="UserName" value="INTEGRA-7 &amp; co" wide="true"/>)") !=
        std::string::npos);
  CHECK(ex.xml.find(R"(<string name="UserName" value="Integra" wide="true"/>)") != std::string::npos);
  CHECK(ex.xml.find(R"(value="U110")") != std::string::npos);
  REQUIRE(ex.unknown.size() == 1);
  CHECK(ex.unknown[0] == "KeyLab (KeyLab mkII 61, in)");
  const auto back = parseCubasePortSetup(ex.xml);
  REQUIRE(back.size() == 4);
  CHECK(back[0].userName == "INTEGRA-7 & co");
  CHECK(back[1].userName == "Integra");
  CHECK(exportCubaseNames(ex.xml, rig, ins, outs).changed == 0);
}

TEST_CASE("device port names: as macOS shows them, from the names on Windows' USB MIDI pins") {
  // As this PC's devices name their ports (KSPROPERTY_PIN_NAME), and the Mac's names for them.
  CHECK(devicePortName("X-Touch", "X-TOUCH_INT") == "X-Touch INT");
  CHECK(devicePortName("X-Touch", "X-TOUCH_EXT") == "X-Touch EXT");
  CHECK(devicePortName("KeyLab mkII 88", "DAW") == "KeyLab mkII 88 DAW");
  CHECK(devicePortName("MPC Studio", "MPC Public") == "MPC Studio MPC Public");
  CHECK(devicePortName("MIDISPORT 2x2 Anniv", "A ") == "MIDISPORT 2x2 Anniv A ");  // trimmed when listed
  CHECK(devicePortName("X-Touch", " ").empty());
  CHECK(devicePortName("X-Touch", "X-Touch") == "X-Touch X-Touch");  // nothing after the device's name
}

TEST_CASE("Cubase on Windows: a port Tormix names after its device matches by WinMM's name") {
  const std::string xml = R"x(<PortSetup><list name="Settings" type="list">
      <item><string name="ID" value="I|Windows MIDI|MIDIIN2 (X-Touch)"/>
         <string name="UserName" value="X-Touch ext" wide="true"/></item>
      <item><string name="ID" value="O|Windows MIDI|MIDIOUT2 (X-Touch)"/></item>
   </list></PortSetup>)x";
  PortInfo in{{"X-Touch EXT", 0, 77}, Direction::In, {}, "X-Touch", true, 0, "MIDIIN2 (X-Touch)"};
  PortInfo out{{"X-Touch EXT", 0, 77}, Direction::Out, {}, "X-Touch", true, 0, "MIDIOUT2 (X-Touch)"};
  Rig rig;
  CHECK(importCubaseNames(rig, parseCubasePortSetup(xml), {in}, {out}, false) == 1);
  CHECK(rig.portName(Direction::In, in.ref) == "X-Touch ext");
  rig.setPortName(Direction::Out, out.ref, "DIN out");
  const auto ex = exportCubaseNames(xml, rig, {in}, {out});
  CHECK(ex.changed == 1);
  CHECK(ex.unknown.empty());
  CHECK(ex.xml.find(R"x(value="O|Windows MIDI|MIDIOUT2 (X-Touch)"/><string name="UserName" value="DIN out")x") != std::string::npos);
}

TEST_CASE("INTEGRA-7 expansions: every patch maps to its expansion") {
  Rig rig;
  const auto* p = rig.profile(kProfileIntegra7);
  REQUIRE(p);
  int expansionPatches = 0;
  for (const auto& patch : p->patches) {
    const auto* e = integra::expansionFor(patch);
    const bool fromExpansion = patch.group.starts_with("SRX") || patch.group.find("Expansion") != std::string::npos;
    CAPTURE(patch.group);
    CAPTURE(patch.name);
    CHECK(fromExpansion == (e != nullptr));
    if (e && patch.group.starts_with("SRX")) CHECK(patch.group.find(e->id) != std::string::npos);
    if (e) ++expansionPatches;
  }
  CHECK(expansionPatches > 3000);
  CHECK(integra::expansions().size() == 19);
}

TEST_CASE("INTEGRA-7 expansion probe request and reply") {
  const auto& srx05 = integra::expansions()[4];
  REQUIRE(srx05.id == "SRX-05");
  CHECK(integra::probeRequest(srx05).bytes ==
        std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x0F, 0x00, 0x04, 0x02, 93, 4, 0, 1, 0x7F, 0xF7});
  // Loaded: the reply carries the bank and the first patch's name.
  Message reply{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x12, 0x0F, 0x00, 0x04, 0x02, 93, 4, 0, 0x1B, 0x00};
  for (char c : std::string("SecretDancer    ")) reply.bytes.push_back(static_cast<std::uint8_t>(c));
  reply.bytes.push_back(0x00);
  reply.bytes.push_back(0xF7);
  CHECK(integra::probeReply(reply, srx05) == "SecretDancer");
  // Not loaded: zeros instead of the bank.
  reply.bytes[11] = 0;
  reply.bytes[12] = 0;
  CHECK_FALSE(integra::probeReply(reply, srx05));
  CHECK_FALSE(integra::probeReply(Message::noteOn(1, 60, 100), srx05));
}

TEST_CASE("INTEGRA-7 Studio Set: track setup loads it on the control channel") {
  Rig rig;
  const auto* p = rig.profile(kProfileIntegra7);
  REQUIRE(p);
  CHECK(p->scenes.name == "Studio Set");
  CHECK(p->scenes.channel == 16);
  CHECK(p->scenes.count == 64);
  Track t;
  t.out.port = {"INTEGRA-7", 0, 0};
  t.outChannel = 1;
  t.program = 10;  // ignored: the Studio Set's parts have their own tones
  t.bankMsb = 89;
  t.bankLsb = 64;
  t.volume = t.pan = -1;
  t.scene = 5;
  std::vector<Routed> out;
  Router::setup(t, p, out);
  CHECK(out == std::vector<Routed>{{t.out, Message::cc(16, 0, 85)},
                                   {t.out, Message::cc(16, 32, 0)},
                                   {t.out, Message::programChange(16, 5)}});
  // Without a Studio Set: the track's own patch on its channel.
  t.scene = -1;
  out.clear();
  Router::setup(t, p, out);
  CHECK(out.back() == Routed{t.out, Message::programChange(1, 10)});
  // A profile without scenes ignores it.
  t.scene = 5;
  out.clear();
  Router::setup(t, rig.profile("gs"), out);
  CHECK(out.back() == Routed{t.out, Message::programChange(1, 10)});
}

TEST_CASE("INTEGRA-7 Studio Set: changing it sends it again - saved in the rig") {
  Rig before;
  Track t;
  t.id = "a";
  t.out.port = {"INTEGRA-7", 0, 0};
  t.profile = std::string(kProfileIntegra7);
  t.volume = t.pan = -1;
  t.scene = 2;
  before.tracks.push_back(t);
  Rig after = before;
  after.tracks[0].scene = 7;
  Router r;
  std::vector<Routed> out;
  r.rigChanged(before, after, out);
  REQUIRE(out.size() == 3);
  CHECK(out.back().msg == Message::programChange(16, 7));
  out.clear();
  r.rigChanged(after, after, out);
  CHECK(out.empty());

  auto back = rigFromJson(rigToJson(after));
  REQUIRE(back);
  CHECK(back->tracks[0].scene == 7);
}

TEST_CASE("INTEGRA-7 Studio Set names and parts over sysex") {
  CHECK(integra::studioSetNamesRequest().bytes ==
        std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x0F, 0x00, 0x03, 0x02, 0x55, 0x00, 0x00, 0x40, 0x7F, 0xF7});
  Message name{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x12, 0x0F, 0x00, 0x03, 0x02, 0x55, 0x00, 12, 0x00, 0x00};
  for (char c : std::string("Grand + Strings ")) name.bytes.push_back(static_cast<std::uint8_t>(c));
  name.bytes.push_back(0x00);
  name.bytes.push_back(0xF7);
  auto n = integra::studioSetNameReply(name);
  REQUIRE(n);
  CHECK(n->index == 12);
  CHECK(n->name == "Grand + Strings");
  CHECK_FALSE(integra::studioSetNameReply(Message::noteOn(1, 60, 1)));

  // Part 3: RQ1 18 00 22 00, 10 bytes, Roland checksum.
  const auto req = integra::partRequest(3);
  CHECK(req.bytes == std::vector<std::uint8_t>{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x11, 0x18, 0x00, 0x22, 0x00,
                                               0x00, 0x00, 0x00, 0x0A, 0x3C, 0xF7});
  // Reply: listens on channel 2, on, SN-A Full Grand 1 (89/64/0), level 100.
  Message part{0xF0, 0x41, 0x10, 0x00, 0x00, 0x64, 0x12, 0x18, 0x00, 0x22, 0x00,
               0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 89, 64, 0, 100, 0x00, 0xF7};
  // A reply that came in damaged (its checksum doesn't add up) isn't taken.
  CHECK_FALSE(integra::partReply(part));
  part.bytes[part.bytes.size() - 2] = sysex::rolandChecksum(std::span(part.bytes).subspan(7, part.bytes.size() - 9));
  auto p = integra::partReply(part);
  REQUIRE(p);
  CHECK(p->number == 3);
  CHECK(p->channel == 2);
  CHECK(p->receive);
  CHECK(p->bankMsb == 89);
  CHECK(p->bankLsb == 64);
  CHECK(p->program == 0);
  CHECK(p->level == 100);

  const auto common = integra::studioSetCurrentNameRequest();
  CHECK(common.bytes[7] == 0x18);
  CHECK(common.bytes[14] == 16);
}

TEST_CASE("instrument files from before the rename still load") {
  const auto p = profileFromJson(R"({"format":"oqm-instrument","version":1,"id":"old","name":"Old","groups":[]})");
  REQUIRE(p);
  CHECK(p->id == "old");
  CHECK(profileToJson(*p).find("\"tormix-instrument\"") != std::string::npos);  // written in the new name
}

TEST_CASE("rig: the sound lists each output device offers") {
  Rig rig;
  const PortRef integra{"INTEGRA-7", 0, 0};
  const PortRef midisport{"MIDISPORT 2 A", 0, 0};
  const PortRef unknown{"Some Synth", 0, 0};

  // Not set up: the device's own list (by port name), else the general ones.
  auto list = rig.instrumentsFor(integra);
  REQUIRE(list.size() == 1);
  CHECK(list[0]->id == kProfileIntegra7);
  list = rig.instrumentsFor(unknown);
  REQUIRE(list.size() == 4);
  CHECK(list[0]->id == kProfileGm);

  // An imported profile meant for the user's name of a port.
  InstrumentProfile u110;
  u110.id = "u-110";
  u110.name = "Roland U-110";
  u110.ports = {"U110"};
  rig.profiles.push_back(u110);
  rig.setPortName(Direction::Out, midisport, "U110");
  list = rig.instrumentsFor(midisport);
  REQUIRE(list.size() == 1);
  CHECK(list[0]->id == "u-110");

  // A list named like the device, without a port named in it.
  rig.profiles[0].ports.clear();
  rig.setPortName(Direction::Out, midisport, "U-110");
  list = rig.instrumentsFor(midisport);
  REQUIRE(list.size() == 1);
  CHECK(list[0]->id == "u-110");

  // Set up by the user: exactly those, in order; unknown ids are skipped.
  rig.setInstruments(integra, {std::string(kProfileIntegra7), std::string(kProfileGm), "gone"});
  CHECK(rig.instrumentsSetUp(integra));
  list = rig.instrumentsFor(integra);
  REQUIRE(list.size() == 2);
  CHECK(list[1]->id == kProfileGm);

  // Saved with the rig.
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->instrumentsFor(integra).size() == 2);
  CHECK_FALSE(back->instrumentsSetUp(unknown));

  // Back to the defaults.
  rig.setInstruments(integra, {});
  CHECK_FALSE(rig.instrumentsSetUp(integra));
}

TEST_CASE("rig: software instruments in the file, ids and names") {
  Rig rig;
  SoftInstrument grand{"the-grand-3", "Grand", "0123456789ABCDEF0123456789ABCDEF", "The Grand 3", "Steinberg Media Technologies",
                       "/Library/Audio/Plug-Ins/VST3/Steinberg/The Grand 3.vst3", 2, "Instruments/the-grand-3.vstpreset",
                       "/Library/Audio/Presets/Steinberg Media Technologies/The Grand 3/01 Yamaha C7/Player/Recital.vstpreset"};
  rig.instruments.push_back(grand);
  Track t;
  t.id = "piano";
  t.out = Sink::toInstrument("the-grand-3");
  rig.tracks.push_back(t);
  Track hw;
  hw.id = "pad";
  hw.out.port = {"INTEGRA-7", 0, 7};
  rig.tracks.push_back(hw);

  const auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  REQUIRE(back->instruments.size() == 1);
  CHECK(back->instruments[0] == grand);
  CHECK(back->tracks[0].out == Sink::toInstrument("the-grand-3"));
  CHECK(back->tracks[1].out.port == PortRef{"INTEGRA-7", 0, 7});
  CHECK(rigToJson(*back).contains("\"outputPair\": 3"));  // 1-based in the file: 3 = outputs 3/4

  CHECK(rig.sinkName(rig.tracks[0].out) == "Grand");
  CHECK(rig.sinkName(Sink::toInstrument("gone")) == "gone (missing)");
  CHECK(rig.sinkName(Sink{}) == "No output");
  CHECK(instrumentId("The Grand 3", rig.instruments) == "the-grand-3-2");
  CHECK(instrumentId("CS-80 V4", rig.instruments) == "cs-80-v4");
  CHECK(instrumentId("!!", {}) == "instrument");

  // Connecting ports leaves instrument outputs alone.
  Rig moved = rig;
  CHECK(resolvePorts(moved, {}, {port("INTEGRA-7", 0, 9, Direction::Out)}));
  CHECK(moved.tracks[0].out == Sink::toInstrument("the-grand-3"));
  CHECK(moved.tracks[1].out.port.location == 9);
}

TEST_CASE("rig: audio settings in the file - older files get the defaults") {
  Rig rig;
  CHECK_FALSE(rigToJson(rig).contains("\"audio\""));  // defaults aren't written
  const auto old = rigFromJson(R"({"version": 1, "tracks": []})");
  REQUIRE(old);
  CHECK(old->audio == AudioSettings{});
  CHECK(old->audio.bufferFrames == 128);
  CHECK(old->audio.device.empty());

  rig.audio = {.device = "MacBook Pro Speakers", .bufferFrames = 256};
  auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->audio == rig.audio);
  rig.audio = {.device = "", .bufferFrames = 64};  // the mixer's interface, a smaller buffer
  back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->audio == rig.audio);
  const auto odd = rigFromJson(R"({"audio": {"buffer": 1}})");
  REQUIRE(odd);
  CHECK(odd->audio.bufferFrames == 16);
}

TEST_CASE("MIDI learn: what can be a trigger, and what presses and releases it") {
  const PortRef pedal{"MIDISPORT 1 A", 0, 42}, keys{"KeyLab mkII 88 MIDI", 0, 7};
  // Can be one: note on, a controller going up, a program change.
  auto t = triggerFrom(pedal, Message::cc(1, 64, 127));
  REQUIRE(t);
  CHECK(t->kind == MidiTrigger::Kind::Control);
  CHECK(t->channel == 1);
  CHECK(t->number == 64);
  CHECK(triggerFrom(pedal, Message::noteOn(10, 36, 100))->kind == MidiTrigger::Kind::Note);
  CHECK(triggerFrom(pedal, Message::programChange(2, 5))->kind == MidiTrigger::Kind::Program);
  // Can't: a controller going down, note off, clock, sysex, bend.
  CHECK_FALSE(triggerFrom(pedal, Message::cc(1, 64, 0)));
  CHECK_FALSE(triggerFrom(pedal, Message::noteOff(1, 36, 0)));
  CHECK_FALSE(triggerFrom(pedal, Message{0xF8}));
  CHECK_FALSE(triggerFrom(pedal, Message{0xF0, 0x7E, 0x7F, 0xF7}));
  CHECK_FALSE(triggerFrom(pedal, Message{0xE0, 0, 64}));

  t->command = "performance.next";
  CHECK(hit(*t, pedal, Message::cc(1, 64, 127)) == TriggerHit::Press);
  CHECK(hit(*t, pedal, Message::cc(1, 64, 0)) == TriggerHit::Release);
  CHECK(hit(*t, pedal, Message::cc(2, 64, 127)) == TriggerHit::None);  // another channel
  CHECK(hit(*t, keys, Message::cc(1, 64, 127)) == TriggerHit::None);   // the keyboard's sustain pedal
  CHECK(hit(*t, pedal, Message::cc(1, 65, 127)) == TriggerHit::None);
  CHECK(triggerText(*t, "Pedal") == "Pedal · ch 1 · CC 64");

  MidiTrigger n{"midi.panic", pedal, MidiTrigger::Kind::Note, 10, 36, {}};
  CHECK(hit(n, pedal, Message::noteOn(10, 36, 1)) == TriggerHit::Press);
  CHECK(hit(n, pedal, Message::noteOff(10, 36, 0)) == TriggerHit::Release);
  CHECK(triggerText(n, "Pads") == "Pads · ch 10 · note C2");  // middle C = C4, as on the keyboard
  CHECK(triggerText(n, "") == "C2 · ch 10");                   // short, for a table cell
  CHECK(triggerText(*t, "") == "CC 64 · ch 1");

  // Held with another button (the MPC's Shift + Stop): only the held button's message counts.
  MidiTrigger panic{"midi.panic", pedal, MidiTrigger::Kind::Note, 1, 81, {}};
  panic.with = MidiTrigger::Held{MidiTrigger::Kind::Note, 1, 49};
  CHECK(hit(panic, pedal, Message::noteOn(1, 81, 100)) == TriggerHit::Press);
  CHECK(heldHit(panic, pedal, Message::noteOn(1, 49, 100)) == TriggerHit::Press);
  CHECK(heldHit(panic, pedal, Message::noteOff(1, 49, 0)) == TriggerHit::Release);
  CHECK(heldHit(panic, pedal, Message::noteOn(1, 81, 100)) == TriggerHit::None);
  CHECK(heldHit(n, pedal, Message::noteOn(10, 36, 1)) == TriggerHit::None);  // none held with
  CHECK(triggerText(panic, "MPC") == "MPC · ch 1 · note C#3 held + note A5");

  // In the rig file.
  Rig rig;
  rig.triggers = {*t, n, panic};
  const auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->triggers == rig.triggers);
}

TEST_CASE("sound slots: 8 per track, saved with the track and with a performance") {
  Rig rig;
  Track piano;
  piano.id = "piano";
  piano.bankMsb = 87;
  piano.bankLsb = 64;
  piano.program = 12;
  CHECK(piano.sound().stored);
  piano.slots[2] = piano.sound();
  CHECK(piano.plays(piano.slots[2]));
  CHECK_FALSE(piano.plays(piano.slots[0]));  // empty never plays
  Track pad;
  pad.id = "pad";
  CHECK_FALSE(pad.sound().stored);  // no program, no scene: nothing to store
  pad.scene = 3;
  pad.slots[7] = pad.sound();
  rig.tracks = {piano, pad};
  rig.performances.push_back(rig.capture("Song"));
  rig.currentPerformance = 0;
  rig.tracks[0].slots[5] = rig.tracks[0].sound();
  CHECK(rig.performanceModified());  // a slot is part of the performance

  const auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->tracks == rig.tracks);
  CHECK(back->performances == rig.performances);
  CHECK(back->tracks[0].slots[2] == SoundSlot{.stored = true, .bankMsb = 87, .bankLsb = 64, .program = 12});
  CHECK_FALSE(back->tracks[0].slots[0].stored);
  CHECK(back->tracks[1].slots[7] == SoundSlot{.stored = true, .scene = 3});
}

TEST_CASE("sound slots: a software instrument's are snapshots - the files in use are known") {
  Rig rig;
  Track synth;
  synth.id = "synth";
  synth.out = Sink::toInstrument("phoscyon-2");
  synth.slots[0] = {.stored = true, .state = "Plugins/Slots/synth-1-100.vstpreset"};
  CHECK_FALSE(synth.plays(synth.slots[0]));  // a snapshot: the app knows what plays
  rig.tracks = {synth};
  rig.performances.push_back(rig.capture("Song"));
  rig.tracks[0].slots[0].state = "Plugins/Slots/synth-1-200.vstpreset";  // stored again: a new file
  CHECK(rig.slotStates() == std::set<std::string>{"Plugins/Slots/synth-1-100.vstpreset", "Plugins/Slots/synth-1-200.vstpreset"});
  const auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->tracks[0].slots[0] == rig.tracks[0].slots[0]);
  CHECK(back->performances[0].tracks[0].slots[0].state == "Plugins/Slots/synth-1-100.vstpreset");
}

TEST_CASE("sound slots: an older rig's slots for all tracks go to each track") {
  const auto rig = rigFromJson(R"({"tracks":[{"id":"piano","program":1},{"id":"pad"}],
      "performances":[{"name":"Song","tracks":[{"id":"piano"},{"id":"other"}]}],
      "soundSlots":[{"slot":3,"sounds":[{"track":"piano","bankMsb":87,"bankLsb":64,"program":12,"scene":-1},
                                        {"track":"pad","program":-1,"scene":3}]}]})");
  REQUIRE(rig);
  CHECK(rig->tracks[0].slots[2] == SoundSlot{.stored = true, .bankMsb = 87, .bankLsb = 64, .program = 12});
  CHECK(rig->tracks[1].slots[2] == SoundSlot{.stored = true, .scene = 3});
  CHECK(rig->performances[0].tracks[0].slots[2] == SoundSlot{.stored = true, .bankMsb = 87, .bankLsb = 64, .program = 12});
  CHECK_FALSE(rig->performances[0].tracks[1].slots[2].stored);
  CHECK_FALSE(rig->tracks[0].slots[0].stored);
}

TEST_CASE("rig: where hardware comes back (the master export), saved - set again replaces, empty forgets") {
  Rig rig;
  rig.setDeviceReturn({"INTEGRA-7", "in:quantum-1:5", "In 5/6"});
  rig.setDeviceReturn({"GR-55", "in:quantum-1:3", "In 3"});
  rig.setDeviceReturn({"GR-55", "in:quantum-1:4", "In 4"});
  REQUIRE(rig.deviceReturn("GR-55"));
  CHECK(rig.deviceReturn("GR-55")->input == "In 4");
  CHECK(rig.deviceReturns.size() == 2);
  const auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->deviceReturns == rig.deviceReturns);
  rig.setDeviceReturn({"INTEGRA-7", "", ""});
  CHECK(rig.deviceReturn("INTEGRA-7") == nullptr);
  CHECK(rig.deviceReturn("TD-25") == nullptr);
}

#include "tormix/midi/controllers.hpp"

TEST_CASE("controllers: the built-in MPC Studio Mk2 names its controls") {
  auto all = builtinControllers();
  const PortRef pub{"MPC Studio MPC Public", 0, 1};
  const auto* mpc = controllerFor(all, pub.name);
  REQUIRE(mpc);
  CHECK(mpc->shortName == "MPC");
  CHECK(mpc->verified);  // checked on a unit, 2026-12-01
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 1, 13, {}}) == "MPC: Track Select");
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 1, 82, {}}) == "MPC: Play");
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 10, 37, {}}) == "MPC: Pad 1");  // pads on channel 10
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 10, 82, {}}) == "MPC: Pad 4");  // not Play: another channel
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 1, 83, {}}) == "MPC: Play Start");
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 2, 13, {}}).empty());  // another channel
  CHECK(controlText(all, {"", {"MPC Studio MPC Private", 0, 1}, MidiTrigger::Kind::Note, 1, 13, {}}).empty());

  // The user's own names win over the built-in ones; the rest still come from it.
  ControllerProfile mine;
  mine.id = "mpc-mine";
  mine.name = "My MPC";
  mine.shortName = "MPC";
  mine.ports = {"MPC Studio MPC Public"};
  mine.verified = true;
  mine.controls = {{"Next song", "Mine", ControllerControl::Kind::Button, MidiTrigger::Kind::Note, 1, 13, "", 0}};
  all.push_back(mine);
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 1, 13, {}}) == "MPC: Next song");
  CHECK(controlText(all, {"", pub, MidiTrigger::Kind::Note, 1, 82, {}}) == "MPC: Play");

  const auto back = controllerFromJson(controllerToJson(mine));
  REQUIRE(back);
  CHECK(*back == mine);
}

TEST_CASE("controllers: light messages and suggestions from the profile") {
  const auto all = builtinControllers();
  const auto* mpc = controllerFor(all, "MPC Studio MPC Public");
  REQUIRE(mpc);
  const PortRef pub{"MPC Studio MPC Public", 0, 1};
  const auto* play = controlFor(all, {"", pub, MidiTrigger::Kind::Note, 1, 82, {}});
  REQUIRE(play);
  CHECK(lightMessage(*mpc, *play, Light::On, 0) == Message::cc(1, 82, 2));
  CHECK(lightMessage(*mpc, *play, Light::Dim, 0) == Message::cc(1, 82, 1));
  CHECK(lightMessage(*mpc, *play, Light::Off, 0) == Message::cc(1, 82, 0));
  const auto* pad4 = controlFor(all, {"", pub, MidiTrigger::Kind::Note, 10, 82, {}});
  REQUIRE(pad4);
  // Full red on pad 4 (index 3): 0..255 to 0..127.
  CHECK(lightMessage(*mpc, *pad4, Light::On, 0xFF0000) == Message{0xF0, 0x47, 0x47, 0x4A, 0x65, 0x00, 0x04, 0x03, 0x7F, 0x00, 0x00, 0xF7});
  CHECK(lightMessage(*mpc, *pad4, Light::Off, 0xFF0000) == Message{0xF0, 0x47, 0x47, 0x4A, 0x65, 0x00, 0x04, 0x03, 0x00, 0x00, 0x00, 0xF7});
  CHECK(std::ranges::contains(mpc->suggest, ControllerProfile::Suggestion{">>", "transport.forward", ""}));
  CHECK(std::ranges::contains(mpc->suggest, ControllerProfile::Suggestion{">", "performance.next", ""}));
  CHECK(std::ranges::contains(mpc->suggest, ControllerProfile::Suggestion{"Overdub", "transport.armed", ""}));
  CHECK(std::ranges::contains(mpc->suggest, ControllerProfile::Suggestion{"Stop", "transport.stop", ""}));
  CHECK(std::ranges::contains(mpc->suggest, ControllerProfile::Suggestion{"Stop", "midi.panic", "Shift"}));
}

TEST_CASE("controllers: the MPC's pad banks change what notes the pads play") {
  auto all = builtinControllers();
  const PortRef pub{"MPC Studio MPC Public", 0, 1}, keys{"KeyLab mkII 88 MIDI", 0, 7};
  const auto* mpc = controllerFor(all, pub.name);
  REQUIRE(mpc);
  REQUIRE(mpc->padBanks);
  CHECK(mpc->soundTurn == "Jog Wheel");  // its jog wheel browses sounds, its push loads one
  CHECK(mpc->soundPush == "Jog Wheel push");
  CHECK(mpc->padBanks->notes.size() == 8);
  // Every note 0-127 is on exactly one pad of one bank.
  std::vector<int> notes;
  for (const auto& b : mpc->padBanks->notes) notes.insert(notes.end(), b.begin(), b.end());
  std::ranges::sort(notes);
  std::vector<int> every(128);
  std::iota(every.begin(), every.end(), 0);
  CHECK(notes == every);

  auto in = padBankInput(*mpc, pub);
  REQUIRE(in);
  PadBanker banker;
  banker.set({*in});
  Message out;
  // Bank A: the pads' own notes (pad 1 = 37, pad 4 = 82), so nothing changes.
  CHECK(banker.process(pub, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Play);
  CHECK(out.note() == 37);
  CHECK(banker.process(pub, Message::noteOff(10, 37, 0), out) == PadBanker::Result::Play);
  // Pad Bank B/F (note 36 on channel 1): pad 1 plays 54.
  CHECK(banker.process(pub, Message::noteOn(1, 36, 127), out) == PadBanker::Result::Swallow);
  CHECK(banker.process(pub, Message::noteOff(1, 36, 0), out) == PadBanker::Result::Swallow);
  CHECK(banker.bank(pub) == 1);
  CHECK(banker.process(pub, Message::noteOn(10, 37, 90), out) == PadBanker::Result::Play);
  CHECK(out.note() == 54);
  CHECK(out.velocity() == 90);
  CHECK(out.channel() == 10);
  // Held while the bank changes: its note off is still 54.
  banker.process(pub, Message::noteOn(1, 37, 127), out);  // Pad Bank C/G
  CHECK(banker.bank(pub) == 2);
  CHECK(banker.process(pub, Message::noteOff(10, 37, 0), out) == PadBanker::Result::Play);
  CHECK(out.note() == 54);
  // Shift + Pad Bank D/H: bank H; Shift itself is left for other things (Shift + Stop).
  CHECK(banker.process(pub, Message::noteOn(1, 49, 127), out) == PadBanker::Result::Pass);
  banker.process(pub, Message::noteOn(1, 38, 127), out);
  banker.process(pub, Message::noteOff(1, 49, 0), out);
  CHECK(banker.bank(pub) == 7);
  banker.process(pub, Message::noteOn(10, 37, 100), out);
  CHECK(out.note() == 19);
  // Not pads: buttons, another channel, another port.
  CHECK(banker.process(pub, Message::noteOn(1, 82, 127), out) == PadBanker::Result::Pass);  // Play
  CHECK(banker.process(keys, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Pass);
  CHECK(banker.process(pub, Message::cc(1, 33, 64), out) == PadBanker::Result::Pass);  // the strip
  // Fewer banks now (another profile): bank H no longer there, the pads play bank A.
  auto fewer = banker.inputs();
  for (auto& f : fewer) f.notes.resize(2);
  banker.set(fewer);
  CHECK(banker.process(pub, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Play);
  CHECK(out.note() == 37);  // as bank A plays it (above)
}

TEST_CASE("ports: one device's ports with the same name stay apart") {
  const PortRef a{.name = "USB MIDI", .index = 0, .location = 0x14200000, .sibling = 0};
  const PortRef b{.name = "USB MIDI", .index = 1, .location = 0x14200000, .sibling = 1};
  CHECK(a != b);
  // A twin elsewhere unplugged: the index moves, the identity doesn't.
  auto moved = b;
  moved.index = 3;
  CHECK(moved == b);
}

TEST_CASE("help: what an input's message would do (learned, pad bank, free, the tracks it plays)") {
  const auto all = builtinControllers();
  const PortRef pub{"MPC Studio MPC Public", 0, 1}, keys{"KeyLab mkII 88 MIDI", 0, 7};
  Rig rig;
  rig.groups.push_back({std::string(kAllInputs), "All MIDI In", {keys, pub}});
  Track low, high;
  low.id = "bass", low.name = "Bass", low.highNote = 59, low.out = {{"INTEGRA-7", 0}, Sink::Kind::Port, {}};
  high.id = "piano", high.name = "Piano", high.lowNote = 60, high.out = low.out;
  rig.tracks = {low, high};
  // Stop on the MPC: learned (and Shift + Stop: panic).
  const auto* mpc = controllerFor(all, pub.name);
  REQUIRE(mpc);
  const auto ctl = [&](const std::string& name) { return *std::ranges::find(mpc->controls, name, &ControllerControl::name); };
  const auto press = [](const ControllerControl& c) {
    return c.message == MidiTrigger::Kind::Note ? Message::noteOn(c.channel, c.number, 127) : Message::cc(c.channel, c.number, 127);
  };
  const auto stopC = ctl("Stop"), shiftC = ctl("Shift");
  rig.triggers.push_back({"transport.stop", pub, stopC.message, stopC.channel, stopC.number, {}});
  rig.triggers.push_back({"midi.panic", pub, stopC.message, stopC.channel, stopC.number, MidiTrigger::Held{shiftC.message, shiftC.channel, shiftC.number}});
  auto h = explainInput(rig, all, pub, press(stopC), press(stopC), false);
  REQUIRE(h);
  CHECK(h->device == "MPC");
  CHECK(h->control == "Stop");
  CHECK(h->kind == InputHelp::Kind::Command);
  CHECK(h->command == "transport.stop");
  CHECK(h->heldCommand == "midi.panic");
  CHECK(h->heldWith == "Shift");
  CHECK_FALSE(h->heldFirst);
  CHECK(explainInput(rig, all, pub, press(stopC), press(stopC), true)->heldFirst);
  // Let go: nothing to say.
  CHECK_FALSE(explainInput(rig, all, pub, Message::noteOn(stopC.channel, stopC.number, 0), {}, false));
  // A pad bank button; a sound knob; a button with nothing on it.
  h = explainInput(rig, all, pub, press(ctl("Pad Bank B/F")), {}, false);
  REQUIRE(h);
  CHECK(h->kind == InputHelp::Kind::Own);
  CHECK(h->title == "Pad bank B");
  h = explainInput(rig, all, pub, press(ctl(mpc->soundPush)), {}, false);
  REQUIRE(h);
  CHECK(h->title == "Load the sound");
  h = explainInput(rig, all, pub, press(ctl("Play")), {}, false);
  REQUIRE(h);
  CHECK(h->kind == InputHelp::Kind::Free);
  // Keys: the track whose key range holds the note.
  h = explainInput(rig, all, keys, Message::noteOn(1, 48, 90), Message::noteOn(1, 48, 90), false);
  REQUIRE(h);
  CHECK(h->kind == InputHelp::Kind::Plays);
  CHECK(h->device == "KeyLab mkII 88 MIDI");
  CHECK(h->note == 48);
  CHECK(h->tracks == std::vector<std::string>{"bass"});
  h = explainInput(rig, all, keys, Message::noteOn(1, 72, 90), Message::noteOn(1, 72, 90), false);
  CHECK(h->tracks == std::vector<std::string>{"piano"});
  // A pad plays the note of its bank (what the engine passes as `played`).
  const auto pad = ctl("Pad 1");
  h = explainInput(rig, all, pub, press(pad), Message::noteOn(1, 64, 127), false);
  REQUIRE(h);
  CHECK(h->control == "Pad 1");
  CHECK(h->note == 64);
  CHECK(h->tracks == std::vector<std::string>{"piano"});
}

TEST_CASE("links: a performance names a mixer scene - Update keeps it") {
  Rig rig;
  Track piano;
  piano.id = "piano";
  rig.tracks = {piano};
  rig.performances.push_back(rig.capture("Song"));
  rig.performances[0].scene = "Band";
  rig.currentPerformance = 0;
  rig.tracks[0].volume = 90;
  rig.updatePerformance();
  CHECK(rig.performances[0].scene == "Band");
  CHECK(rig.performances[0].tracks[0].volume == 90);
  const auto back = rigFromJson(rigToJson(rig));
  REQUIRE(back);
  CHECK(back->performances[0].scene == "Band");
  CHECK(rigFromJson(R"({"performances":[{"name":"Old"}]})")->performances[0].scene.empty());
}

TEST_CASE("links: what a reel was recorded with, in its folder") {
  const auto dir = tormix::test::tempPath("tormix-test-recorded");
  std::filesystem::remove_all(dir);
  CHECK_FALSE(loadRecordedWith(dir));  // none yet
  RecordedWith w;
  w.performance = "Song";
  w.scene = "Band";
  Track piano;
  piano.id = "piano";
  piano.name = "Piano";
  piano.program = 4;
  w.tracks = {piano};
  w.mixDevice = "quantum-1";
  w.mix = {{"mix.main.input.1.level", 0.5f}, {"mix.main.input.1.mute", 1.0f}};
  w.sounds = {{"phoscyon-2", "Sounds/phoscyon-2.vstpreset"}};
  REQUIRE(saveRecordedWith(w, dir));
  const auto back = loadRecordedWith(dir);
  REQUIRE(back);
  CHECK(*back == w);
  std::filesystem::remove_all(dir);
}

TEST_CASE("rig file: a wrong-typed field, a non-object track or a repeated id costs only that, not the rig") {
  const auto rig = rigFromJson(R"({"tracks":[
      {"id":"track2","name":"A","volume":"100","pan":64},
      7,
      {"id":"track2","name":"B"},
      {"id":"track3","name":"C","in":{"port":{"name":5}}}],
    "playMode":3, "audio":{"buffer":"big"}})");
  REQUIRE(rig);
  REQUIRE(rig->tracks.size() == 3);
  CHECK(rig->tracks[0].id == "track2");
  CHECK(rig->tracks[0].volume == 100);  // the default for a value of the wrong type
  CHECK(rig->tracks[1].name == "B");
  CHECK(rig->tracks[1].id != rig->tracks[0].id);  // made unique, and still unique after
  CHECK(rig->tracks[2].id != rig->tracks[0].id);
  CHECK(rig->tracks[2].id != rig->tracks[1].id);
  CHECK(rig->tracks[2].in.port.name.empty());
  CHECK(rig->audio.bufferFrames == 128);
}

TEST_CASE("controller profile: lights and suggestions survive a round trip - wrong types are an error, not a crash") {
  ControllerProfile p;
  p.id = "pad";
  p.name = "Pad";
  p.ccOn = 127;
  p.rgbSysex = "F0 01 {pad} {r} {g} {b} F7";
  p.suggest = {{"Play", "play", ""}, {"Rec", "record", "Shift"}};
  const auto back = controllerFromJson(controllerToJson(p));
  REQUIRE(back);
  CHECK(back->ccOn == 127);
  CHECK(back->rgbSysex == p.rgbSysex);
  CHECK(back->suggest == p.suggest);
  CHECK_FALSE(controllerFromJson(R"({"id":"x","controls":[{"name":"a","channel":"one"}]})"));
  CHECK_FALSE(controllerFromJson(R"({"id":"x","padBanks":{"pads":["a"],"notes":[["c"]]}})"));
  CHECK_FALSE(controllerFromJson(R"({"id":5})"));
}

TEST_CASE("controllers: pad banks - a held pad's aftertouch and its Note On 0 follow its note, two MPCs bank on their own") {
  auto all = builtinControllers();
  const PortRef one{"MPC Studio MPC Public", 0, 1}, two{"MPC Studio MPC Public", 1, 2};
  const auto* mpc = controllerFor(all, one.name);
  REQUIRE(mpc);
  auto a = padBankInput(*mpc, one), b = padBankInput(*mpc, two);
  REQUIRE(a);
  REQUIRE(b);
  PadBanker banker;
  banker.set({*a, *b});
  Message out;
  banker.process(one, Message::noteOn(1, 36, 127), out);  // Pad Bank B/F on the first one only
  CHECK(banker.bank(one) == 1);
  CHECK(banker.bank(two) == 0);
  CHECK(banker.process(two, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Play);
  CHECK(out.note() == 37);
  CHECK(banker.process(one, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Play);
  CHECK(out.note() == 54);

  banker.process(one, Message::noteOn(1, 37, 127), out);  // Pad Bank C/G while pad 1 is held
  // Pressure on the held pad: still its note.
  Message pressure{0xA9, 37, 50};
  CHECK(banker.process(one, pressure, out) == PadBanker::Result::Play);
  CHECK(out.note() == 54);
  CHECK(out.bytes[2] == 50);
  // Released as Note On with velocity 0 (running status devices do that): the note it started.
  CHECK(banker.process(one, Message::noteOn(10, 37, 0), out) == PadBanker::Result::Play);
  CHECK(out.note() == 54);
  CHECK(out.type() == Type::NoteOff);
  // Pressed again: the new bank's note; the other MPC's pad 1 still plays bank A.
  CHECK(banker.process(one, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Play);
  CHECK(out.note() != 54);
  CHECK(banker.process(two, Message::noteOff(10, 37), out) == PadBanker::Result::Play);
  CHECK(out.note() == 37);
  // Nothing at all set: everything passes.
  banker.set({});
  CHECK(banker.process(one, Message::noteOn(10, 37, 100), out) == PadBanker::Result::Pass);
  CHECK(banker.bank(one) == 2);  // the bank chosen is kept per port
}
