// Files Tormix reads that are broken (cut short, hand-edited, another version's): every loader
// answers with an error or skips the bad part, never throws or crashes. And saving where it
// can't write is an error that leaves the old file as it was.
#include <doctest/doctest.h>

#include <algorithm>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "tormix/audio/plugins.hpp"
#include "tormix/midi/controllers.hpp"
#include "tormix/midi/reel.hpp"
#include "tormix/midi/profiles.hpp"
#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/rig_transfer.hpp"
#include "tormix/midi/sound_files.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "tormix/surface/layout.hpp"
#include "temp_dir.hpp"

using namespace tormix::midi;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& file, const std::string& text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
}

// Not JSON, or JSON of the wrong shape at the top: always an error.
const std::vector<std::string> kNotADocument{
    "", " ", "{", "{\"tracks\": [", "[]", "null", "42", "\"text\"", "true", "{\"a\":1}}", std::string("\0\x01\x02", 3),
    "\xEF\xBB\xBF", "{\"a\": \"\xFF\xFE\"}",
};

// An object, but fields of the wrong type or shape: an error or a partial result, never a throw.
const std::vector<std::string> kWrongTypes{
    R"({"version": "two"})",
    R"({"version": 1e400})",
    R"({"tracks": 5})",
    R"({"tracks": [1, "x", null, [], {"id": 7}]})",
    R"({"tracks": [{"id": "t", "takes": 3}]})",
    R"({"tracks": [{"id": "t", "takes": [{"id": "x", "begin": "a"}]}]})",
    R"({"tracks": [{"id": "t", "takes": [null, 1, {"events": {}}]}]})",
    R"({"tracks": [{"id": "t", "in": {"kind": 99}, "out": "nowhere", "volume": "loud", "transpose": 1e9}]})",
    R"({"groups": {"id": "all"}, "portNames": [{"port": 5}], "triggers": [{"port": []}]})",
    R"({"groups": [{"id": "all", "members": [1, {"name": 2}, null]}]})",
    R"({"instruments": [{"id": null}], "performances": [{"name": 1, "slots": "x"}]})",
    R"({"markers": [], "master": "loud", "tempo": {"bpm": "fast", "changes": [1, {"bar": "x"}]}})",
    R"({"tempo": {"bpm": 0, "beats": 0, "unit": 0, "changes": [{"bar": -5, "bpm": -1, "unit": 0}]}})",
    R"({"id": "x", "ports": "MPC", "controls": [1, {"name": 5}], "padBanks": {"banks": "A"}, "suggest": [{}]})",
    R"({"id": "x", "controls": [{"name": "Pad", "kind": "nope", "channel": 99, "number": -4}]})",
    R"({"devices": [], "shortcuts": [], "controller": 5, "links": {}, "calibrations": [1]})",
};

}  // namespace

TEST_CASE("broken files: a rig file that isn't one is an error, not a crash") {
  const auto file = tormix::test::tempPath("tormix-test-broken-rig.json");
  for (const auto& text : kNotADocument) {
    CAPTURE(text);
    write(file, text);
    std::expected<Rig, std::string> r;
    CHECK_NOTHROW(r = loadRig(file));
    CHECK_FALSE(r);
  }
  for (const auto& text : kWrongTypes) {
    CAPTURE(text);
    write(file, text);
    CHECK_NOTHROW((void)loadRig(file));
  }
  CHECK_FALSE(loadRig(file.parent_path() / "tormix-test-no-such-rig.json"));
  fs::remove(file);
}

TEST_CASE("broken files: a controller profile that isn't one is an error - the folder's others still load") {
  for (const auto& text : kNotADocument) {
    CAPTURE(text);
    std::expected<ControllerProfile, std::string> p;
    CHECK_NOTHROW(p = controllerFromJson(text));
    CHECK_FALSE(p);
  }
  for (const auto& text : kWrongTypes) {
    CAPTURE(text);
    CHECK_NOTHROW((void)controllerFromJson(text));
  }

  const auto dir = tormix::test::tempPath("tormix-test-broken-controllers");
  fs::remove_all(dir);
  ControllerProfile good;
  good.id = "good";
  good.name = "Good";
  REQUIRE(saveController(dir, good));
  int n = 0;
  for (const auto& text : kNotADocument) write(dir / std::format("bad-{}.json", n++), text);
  for (const auto& text : kWrongTypes) write(dir / std::format("bad-{}.json", n++), text);
  fs::create_directories(dir / "folder.json");  // not a file
  std::vector<ControllerProfile> loaded;
  CHECK_NOTHROW(loaded = loadControllers(dir));
  CHECK(std::ranges::count(loaded, std::string("good"), &ControllerProfile::id) == 1);
  CHECK(loadControllers(dir / "missing").empty());
  fs::remove_all(dir);
}

TEST_CASE("broken files: a reel.json that isn't one is an error - a broken MIDI file is a problem, not a crash") {
  const auto dir = tormix::test::tempPath("tormix-test-broken-reel");
  fs::remove_all(dir);
  for (const auto& text : kNotADocument) {
    CAPTURE(text);
    write(dir / "reel.json", text);
    std::expected<Reel, std::string> r;
    CHECK_NOTHROW(r = loadReel(dir));
    CHECK_FALSE(r);
  }
  for (const auto& text : kWrongTypes) {
    CAPTURE(text);
    write(dir / "reel.json", text);
    CHECK_NOTHROW((void)loadReel(dir));
  }

  // A good reel whose MIDI file is garbage (or cut short): loads, the take's file is a problem.
  std::vector<TapeTrack> tracks(1);
  tracks[0].id = "t1";
  tracks[0].takes = {{1, 1.0, 2.0, 1.0, {{1.0, Message::noteOn(1, 60, 100)}, {1.5, Message::noteOff(1, 60)}}}};
  flatten(tracks[0]);
  fs::remove_all(dir);
  REQUIRE(saveReel(dir, tracks, [](const std::string&) { return std::string("Piano"); }));
  std::vector<fs::path> mids;
  for (const auto& e : fs::directory_iterator(dir))
    if (e.path().extension() == ".mid") mids.push_back(e.path());
  REQUIRE_FALSE(mids.empty());
  for (const std::string& garbage : {std::string("MThd"), std::string("MThd\0\0\0\x06\0\x01\0\x01\x01\xF4MTrk\0\0\xFF\xFF", 22),
                                    std::string(1000, '\xFF')}) {
    for (const auto& m : mids) write(m, garbage);
    std::expected<Reel, std::string> r;
    CHECK_NOTHROW(r = loadReel(dir));
    if (r) CHECK_FALSE(r->problems.empty());
  }
  CHECK_FALSE(loadReel(dir / "missing"));
  fs::remove_all(dir);
}

TEST_CASE("broken files: readSmf on bytes that aren't a MIDI file is an error") {
  const std::vector<std::vector<std::uint8_t>> cases{
      {},
      {'M', 'T', 'h', 'd'},
      {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 1, 0x01, 0xF4},                                  // no track
      {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 1, 0x01, 0xF4, 'M', 'T', 'r', 'k', 0x7F, 0, 0, 0},  // track longer than the file
      {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xF4, 'M', 'T', 'r', 'k', 0, 0, 0, 4, 0x00, 0x90, 60},  // cut off
      {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xF4, 'M', 'T', 'r', 'k', 0, 0, 0, 6, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},  // endless delta
      {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xF4, 'M', 'T', 'r', 'k', 0, 0, 0, 2, 0x00, 0xFF},  // a meta event's last byte
  };
  for (const auto& bytes : cases) {
    CAPTURE(bytes.size());
    CHECK_NOTHROW((void)readSmf(bytes));
  }
  CHECK_FALSE(readSmf(cases[0]));
  // A note number with its top bit set.
  std::vector<std::uint8_t> file{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 1, 0xE0, 'M', 'T', 'r', 'k', 0, 0, 0, 8, 0, 0x90, 60, 100, 0, 0xFF, 0x2F, 0};
  CHECK(readSmf(file));
  file[24] = 0xBC;
  CHECK_FALSE(readSmf(file));
  CHECK_FALSE(readSmf(cases[1]));
  CHECK_FALSE(readSmf(cases[3]));  // cut short: an error, not the events that are left
  CHECK(readSmf(cases[6]));        // a meta event with no room left ends the track
}

TEST_CASE("layout store: saving where it can't write is an error - the file there stays as it was") {
  using tormix::surface::LayoutStore;
  const auto dir = tormix::test::tempPath("tormix-test-layout-save");
  fs::remove_all(dir);
  fs::create_directories(dir);
  LayoutStore store;
  store.view = tormix::surface::AppView::Midi;

  // Its folder is a file.
  write(dir / "file", "x");
  CHECK_FALSE(store.save(dir / "file" / "layout.json"));

  // A read-only folder (on Windows a read-only file: a folder's read-only flag doesn't stop
  // writing in it): the old file stays whole.
  const auto file = dir / "ro" / "layout.json";
  LayoutStore old;
  old.view = tormix::surface::AppView::Mixer;
  fs::create_directories(file.parent_path());
  REQUIRE(old.save(file));
#if defined(_WIN32)
  const auto locked = file;
#else
  const auto locked = file.parent_path();
#endif
  fs::permissions(locked, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                  fs::perm_options::remove);
  const auto r = store.save(file);
  fs::permissions(locked, fs::perms::owner_write, fs::perm_options::add);
  CHECK_FALSE(r);
  if (!r) CHECK(r.error().code == tormix::Error::Code::Io);
  const auto back = LayoutStore::load(file);
  REQUIRE(back);
  CHECK(back->view == tormix::surface::AppView::Mixer);
  CHECK(std::ranges::distance(fs::directory_iterator(file.parent_path()), fs::directory_iterator{}) == 1);  // no temp file left

  // A broken file there: loading it is an error, not a crash or an empty store taken for it.
  for (const auto& text : kNotADocument) {
    CAPTURE(text);
    write(file, text);
    std::expected<LayoutStore, tormix::Error> l;
    CHECK_NOTHROW(l = LayoutStore::load(file));
    CHECK_FALSE(l);
  }
  for (const auto& text : kWrongTypes) {
    CAPTURE(text);
    write(file, text);
    CHECK_NOTHROW((void)LayoutStore::load(file));
  }
  fs::remove_all(dir);
}

TEST_CASE("broken files: a rig to import, device settings and the plug-in cache never throw") {
  auto texts = kNotADocument;
  texts.insert(texts.end(), kWrongTypes.begin(), kWrongTypes.end());
  for (const char* text : {
           R"({"format": 5})",
           R"({"format": "Tormix rig", "version": "x"})",
           R"({"format": "Tormix rig", "version": 1, "rig": {}, "exported": 7, "system": [], "ports": [{"name": 5}, 1]})",
           R"({"format": "Tormix rig", "version": 1, "rig": {"tracks": []}, "ports": [{"direction": 3}], "files": {"a": 4}})",
           R"({"format": "Tormix device settings", "version": [], "device": {"name": 1, "id": {}}, "exported": 2, "values": {}})",
           R"({"files": 5})",
           R"({"files": [1, {"file": 3}, {"file": "a.vst3", "modified": "x", "plugins": 7, "error": {}}]})",
           R"({"files": [{"file": "a.vst3", "plugins": [1, {"id": 2}, {"id": "x", "name": []}]}]})",
       })
    texts.emplace_back(text);
  for (const auto& text : texts) {
    CAPTURE(text);
    CHECK_NOTHROW((void)parseRigTransfer(text));
    CHECK_NOTHROW((void)tormix::parseSettings(text));
    CHECK_NOTHROW((void)tormix::audio::plugins::cacheFromJson(text));
    CHECK_NOTHROW((void)tormix::audio::plugins::pluginsFromJson(text));
  }
  // A wrong field costs that field: the rest of the file is read.
  const auto cache = tormix::audio::plugins::cacheFromJson(R"({"files": [1, {"file": "a.vst3", "modified": "x", "plugins": [{"id": "x", "name": 3}]}]})");
  REQUIRE(cache);
  REQUIRE(cache->files.size() == 1);
  CHECK(cache->files[0].plugins.size() == 1);
}

TEST_CASE("sound lists: a '>' in a name, and tags nested without end") {
  const std::string head = "<MIDINameDocument><MasterDeviceNames><Manufacturer>X</Manufacturer><Model>Y</Model>"
                           "<PatchNameList Name=\"P\"><Patch Number=\"1\" Name=\"";
  const auto list = soundfiles::readMidnam(head + "Pad > Lead\" ProgramChange=\"0\"/></PatchNameList></MasterDeviceNames></MIDINameDocument>", "f");
  REQUIRE(list);
  REQUIRE_FALSE(list->empty());
  REQUIRE_FALSE(list->front().patches.empty());
  CHECK(list->front().patches[0].name == "Pad > Lead");
  std::string deep;
  for (int i = 0; i < 300000; ++i) deep += "<a>";
  CHECK_FALSE(soundfiles::readMidnam(deep, "f"));
}

TEST_CASE("broken files: text that isn't UTF-8 is saved, not thrown on") {
  tormix::audio::plugins::Cache cache;
  cache.files.push_back({.file = "a.vst3", .modified = 1, .plugins = {}, .error = "Ger\xE4t fehlt"});
  std::string text;
  CHECK_NOTHROW(text = tormix::audio::plugins::toJson(cache));
  CHECK(tormix::audio::plugins::cacheFromJson(text));

  // An emoji in a sound's name, as a numeric entity.
  const auto list = soundfiles::readMidnam(
      R"(<MIDINameDocument><MasterDeviceNames><Manufacturer>A</Manufacturer><Model>B</Model><PatchNameList Name="L"><Patch Name="Keys &#127929;" ProgramChange="0"/><Patch Name="&#xD800;x" ProgramChange="1"/></PatchNameList></MasterDeviceNames></MIDINameDocument>)",
      "f");
  REQUIRE(list);
  REQUIRE(list->front().patches.size() == 2);
  CHECK(list->front().patches[0].name == "Keys \xF0\x9F\x8E\xB9");
  CHECK(list->front().patches[1].name == "&#xD800;x");  // half a character: left as it is
  std::string saved;
  CHECK_NOTHROW(saved = profileToJson(list->front()));
  const auto back = profileFromJson(saved);
  REQUIRE(back);
  CHECK(back->patches[0].name == list->front().patches[0].name);
}
