#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/rig_transfer.hpp"
#include "tormix/platform/files.hpp"

using namespace tormix::midi;

namespace {

PortInfo port(Direction d, std::string name, std::string device, int index = 0) {
  PortInfo p;
  p.direction = d;
  p.ref.name = std::move(name);
  p.ref.index = index;
  p.device = std::move(device);
  p.hardware = true;
  return p;
}

// A rig as made on the Mac: the KeyLab into the INTEGRA-7 (on the ESI's third socket), the
// X-Touch, the MIDISPORT's B output named by the user.
RigTransfer macRig() {
  RigTransfer t;
  t.system = "macOS";
  t.exported = "2026-12-20T12:00:00Z";
  Track keys;
  keys.id = "t1";
  keys.name = "Piano";
  keys.in = {Source::Kind::Port, {"KeyLab mkII 88 MIDI", 0, 0x14110000, 0}, {}};
  keys.out.port = {"ESI M4U eX Port 3", 0, 0x14200000, 0};
  t.rig.tracks.push_back(keys);
  t.rig.groups.push_back({"all", "All MIDI In", {{"KeyLab mkII 88 MIDI", 0, 0x14110000, 0}, {"X-Touch INT", 0, 0x14120000, 0}}});
  t.rig.performances.push_back({"Song", {keys}, 0, {}, ""});
  t.rig.portNames.push_back({Direction::Out, {"MIDISPORT 1 B", 0, 0x14300000, 0}, "MidiVerb 4"});
  t.rig.portNames.push_back({Direction::Out, {"ESI M4U eX Port 3", 0, 0x14200000, 0}, "INTEGRA-7"});
  t.rig.portChannels.push_back({{"ESI M4U eX Port 8", 0, 0x14200000, 7}, 14});
  t.rig.clockOutputs.push_back({"Old Synth", 0, 0, 0});
  t.rig.deviceReturns.push_back({"ESI M4U eX Port 3", "in:quantum:5", "In 5/6"});
  // Connected when exported: the ESI's other outputs too, so its port order is the device's.
  t.ports = {port(Direction::In, "KeyLab mkII 88 MIDI", "KeyLab mkII 88"), port(Direction::In, "X-Touch INT", "X-Touch")};
  for (int i = 1; i <= 8; ++i) t.ports.push_back(port(Direction::Out, std::format("ESI M4U eX Port {}", i), "ESI M4U eX"));
  t.ports.push_back(port(Direction::Out, "MIDISPORT 1 A", "MIDISPORT 2x2 Anniv"));
  t.ports.push_back(port(Direction::Out, "MIDISPORT 1 B", "MIDISPORT 2x2 Anniv"));
  t.files["Instruments/u110.json"] = std::string("{\"name\":\"U-110\"}\0\xff", 18);
  t.devices.push_back(R"({"format":"Tormix device settings","version":1,"device":{"name":"Quantum HD 8"},"values":{"device.ledBrightness":0.6}})");
  return t;
}

// The same rig's devices on Linux.
std::vector<PortInfo> linuxInputs() {
  return {port(Direction::In, "KeyLab mkII 88 MIDI", "KeyLab mkII 88"), port(Direction::In, "X-Touch INT", "X-Touch")};
}
std::vector<PortInfo> linuxOutputs() {
  std::vector<PortInfo> out;
  for (int i = 1; i <= 8; ++i) out.push_back(port(Direction::Out, std::format("ESI M4U eX MIDI {}", i), "ESI M4U eX"));
  out.push_back(port(Direction::Out, "MIDISPORT 2x2 Anniv A", "MIDISPORT 2x2 Anniv"));
  out.push_back(port(Direction::Out, "MIDISPORT 2x2 Anniv B", "MIDISPORT 2x2 Anniv"));
  return out;
}

const PortMatch& match(const std::vector<PortMatch>& m, Direction d, std::string_view name) {
  for (const auto& x : m)
    if (x.direction == d && x.from.name == name) return x;
  FAIL("no match for " << name);
  return m.front();
}

}  // namespace

TEST_CASE("rig transfer: the file keeps the rig, its ports, files and devices") {
  const auto t = macRig();
  const auto text = rigTransferJson(t);
  CHECK(text.find("\"format\": \"Tormix rig\"") != std::string::npos);
  auto back = parseRigTransfer(text);
  REQUIRE(back);
  CHECK_FALSE(back->bare);
  CHECK(back->system == "macOS");
  CHECK(back->exported == t.exported);
  CHECK(back->rig.tracks == t.rig.tracks);
  CHECK(back->rig.performances == t.rig.performances);
  CHECK(back->rig.deviceReturns == t.rig.deviceReturns);
  REQUIRE(back->ports.size() == t.ports.size());
  CHECK(back->ports[2].ref.name == "ESI M4U eX Port 1");
  CHECK(back->ports[2].device == "ESI M4U eX");
  CHECK(back->ports[2].direction == Direction::Out);
  CHECK(back->files == t.files);  // binary bytes too
  REQUIRE(back->devices.size() == 1);
  CHECK(back->devices[0].find("ledBrightness") != std::string::npos);
}

TEST_CASE("rig transfer: made here, stamped, with this system's name, its files and ports") {
  const auto dir = std::filesystem::temp_directory_path() / std::format("tormix-rigmake-{}", std::rand());
  std::filesystem::create_directories(dir);
  auto rig = macRig().rig;
  const auto t = makeRigTransfer(rig, dir, {port(Direction::In, "X-Touch INT", "X-Touch")},
                                 {port(Direction::Out, "X-Touch INT", "X-Touch"), port(Direction::Out, "INTEGRA-7", "INTEGRA-7")});
  CHECK(t.system == systemName());
  REQUIRE(t.exported.size() == 20);  // "2026-12-20T14:02:23Z"
  CHECK(t.exported[10] == 'T');
  CHECK(t.exported.back() == 'Z');
  CHECK(t.rig.tracks.size() == rig.tracks.size());
  CHECK(t.files == rigFiles(rig, dir));
  REQUIRE(t.ports.size() == 3);
  CHECK(t.ports[0].direction == Direction::In);
  CHECK(t.ports[2].ref.name == "INTEGRA-7");
  CHECK(t.devices.empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("rig transfer: a bare rig.json, and files that aren't rigs") {
  const auto bare = parseRigTransfer(rigToJson(macRig().rig));
  REQUIRE(bare);
  CHECK(bare->bare);
  CHECK(bare->rig.tracks.size() == 1);
  CHECK(bare->ports.empty());
  CHECK_FALSE(parseRigTransfer("not json"));
  CHECK_FALSE(parseRigTransfer(R"({"format":"Tormix device settings","values":{}})"));
  CHECK_FALSE(parseRigTransfer(R"({"format":"Tormix rig","version":99,"rig":{}})"));
  CHECK_FALSE(parseRigTransfer(R"({"format":"Tormix rig","version":1,"rig":{},"files":{"a":"!!!"}})"));
}

TEST_CASE("rig transfer: the Mac's ports matched to Linux's") {
  const auto t = macRig();
  const auto m = matchPorts(t, linuxInputs(), linuxOutputs());
  // Same name.
  CHECK(match(m, Direction::In, "KeyLab mkII 88 MIDI").how == PortMatch::How::Same);
  CHECK(match(m, Direction::In, "X-Touch INT").to->name == "X-Touch INT");
  // "Port 3" and "MIDI 3": the same words.
  const auto& esi3 = match(m, Direction::Out, "ESI M4U eX Port 3");
  CHECK(esi3.how == PortMatch::How::Similar);
  CHECK(esi3.to->name == "ESI M4U eX MIDI 3");
  CHECK(match(m, Direction::Out, "ESI M4U eX Port 8").to->name == "ESI M4U eX MIDI 8");
  // Renamed on the Mac ("MIDISPORT 1 B"): the second output of the MIDISPORT 2x2 Anniv.
  const auto& b = match(m, Direction::Out, "MIDISPORT 1 B");
  CHECK(b.how == PortMatch::How::Similar);
  CHECK(b.to->name == "MIDISPORT 2x2 Anniv B");
  // Nothing like it here: not mapped.
  const auto& old = match(m, Direction::Out, "Old Synth");
  CHECK(old.how == PortMatch::How::None);
  CHECK_FALSE(old.to);
  // Each port the rig refers to, once.
  CHECK(m.size() == 6);
}

TEST_CASE("rig transfer: matched ports take the file's places in the rig") {
  const auto t = macRig();
  auto m = matchPorts(t, linuxInputs(), linuxOutputs());
  // The user maps the ESI's port 8 elsewhere by hand, and leaves another unmapped.
  for (auto& x : m) {
    if (x.from.name == "ESI M4U eX Port 8") x.to = PortRef{"ESI M4U eX MIDI 7"};
    if (x.from.name == "X-Touch INT") x.to.reset();
  }
  Rig rig = t.rig;
  applyPortMatches(rig, m);
  CHECK(rig.tracks[0].in.port == PortRef{"KeyLab mkII 88 MIDI"});
  CHECK(rig.tracks[0].out.port == PortRef{"ESI M4U eX MIDI 3"});
  CHECK(rig.performances[0].tracks[0].out.port == PortRef{"ESI M4U eX MIDI 3"});
  CHECK(rig.displayName(Direction::Out, PortRef{"ESI M4U eX MIDI 3"}) == "INTEGRA-7");
  CHECK(rig.displayName(Direction::Out, PortRef{"MIDISPORT 2x2 Anniv B"}) == "MidiVerb 4");
  CHECK(rig.portChannel(PortRef{"ESI M4U eX MIDI 7"}) == 14);
  CHECK(rig.deviceReturns[0].port == "ESI M4U eX MIDI 3");
  CHECK(rig.clockOutputs[0].name == "Old Synth");  // not mapped: as it was
  const auto& all = rig.groups[0].members;
  CHECK(all.contains(PortRef{"KeyLab mkII 88 MIDI"}));
  CHECK(std::ranges::any_of(all, [](const PortRef& p) { return p.name == "X-Touch INT"; }));
}

TEST_CASE("rig transfer: the rig's files, and none written outside its folder") {
  const auto dir = std::filesystem::temp_directory_path() / "tormix-rig-transfer-test";
  std::filesystem::remove_all(dir);
  Rig rig;
  SoftInstrument si;
  si.id = "grand";
  si.state = "Plugins/grand.vstpreset";
  rig.instruments.push_back(si);
  Track t;
  t.slots[0] = {true, -1, -1, -1, -1, "Plugins/Slots/a.vstpreset"};
  rig.tracks.push_back(t);
  REQUIRE(writeRigFiles({{"Plugins/grand.vstpreset", "G"}, {"Plugins/Slots/a.vstpreset", "A"}, {"Instruments/x.json", "X"},
                         {"Instruments/y.json", "Y"}},
                        dir));
  const auto files = rigFiles(rig, dir);
  CHECK(files.size() == 4);
  CHECK(files.at("Plugins/Slots/a.vstpreset") == "A");
  CHECK(files.at("Instruments/y.json") == "Y");
  CHECK_FALSE(writeRigFiles({{"../escape.txt", "x"}}, dir));
  CHECK_FALSE(writeRigFiles({{"/tmp/abs.txt", "x"}}, dir));
#if defined(_WIN32)
  for (const char* out : {"C:/abs.txt", "C:abs.txt", "\\abs.txt", "\\\\server\\share\\abs.txt", "..\\escape.txt"}) CHECK_FALSE(writeRigFiles({{out, "x"}}, dir));
#endif
  CHECK_FALSE(std::filesystem::exists(dir.parent_path() / "escape.txt"));
  std::filesystem::remove_all(dir);
}
