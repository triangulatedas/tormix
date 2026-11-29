#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>

#include "oqm/midi/rig_file.hpp"
#include "oqm/midi/router.hpp"

using namespace oqm::midi;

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
  a.out.port = {"INTEGRA-7", 0, 0x00123000};
  a.outChannel = 3;
  a.profile = "gs";
  a.volume = 90;
  a.pan = -1;
  a.program = 4;
  a.bankMsb = 87;
  a.bankLsb = 64;
  a.transpose = -12;
  a.velScale = 80;
  a.velOffset = 5;
  a.lowNote = 21;
  a.highNote = 59;
  a.pass.sysex = true;
  a.pass.cc = false;
  a.solo = true;
  a.mixerChannel = "input.9";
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
  REQUIRE(back->groups.size() == 1);
  CHECK(back->groups[0].id == "all");
  CHECK(back->groups[0].members == rig.groups[0].members);
  // USB locations survive too (they are not part of == when only one side has one).
  CHECK(back->tracks[0].out.port.location == 0x00123000);
}

TEST_CASE("rig file: save and load") {
  const auto file = std::filesystem::temp_directory_path() / "oqm_test_rig.json";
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
  CHECK(a.program == 0);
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
  CHECK_FALSE(profileFromJson(R"({"format": "oqm-instrument"})"));  // no id
  CHECK_FALSE(profileFromJson("nope"));
}

TEST_CASE("every embedded device profile loads") {
  Rig rig;
  for (auto id : {"integra-7", "mc-101", "se-02", "td-25"}) {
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
  CHECK(td25->patches[6].name == "Rock Stage");  // program 7
  CHECK(td25->patches[6].program == 6);
  CHECK(td25->patches[35].name == "User Kit (Electro 6)");
  CHECK(td25->patches[0].drums);

  const auto* mc101 = rig.profile("mc-101");
  REQUIRE(mc101);
  CHECK(mc101->patches.size() == 16);
  CHECK(mc101->bank == InstrumentProfile::Bank::None);
}
