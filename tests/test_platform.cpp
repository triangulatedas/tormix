#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "tormix/mock/mock_backend.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/processes.hpp"
#include "tormix/platform/text.hpp"
#include "temp_dir.hpp"

#if defined(_WIN32)
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

using namespace tormix;
using namespace tormix::platform;

TEST_CASE("listProcesses finds this test process") {
  const auto procs = listProcesses();
  const int self = static_cast<int>(getpid());
  CHECK(std::ranges::any_of(procs, [&](const ProcessInfo& p) { return p.pid == self; }));
}

TEST_CASE("process rules") {
  const std::vector<ProcessInfo> procs{
      {.pid = 1, .name = "ucdaemon", .path = "/Library/Application Support/Presonus/ucdaemon"},
      {.pid = 2, .name = "Focusrite Control 2", .path = "/Applications/Focusrite Control 2.app/Contents/MacOS/Focusrite Control 2"},
  };
  const std::vector<ProcessRule> rules{
      {.displayName = "ucdaemon", .patterns = {"UCDAEMON"}, .kind = RuleKind::Required, .reason = ""},
      {.displayName = "FC2", .patterns = {"focusrite control 2"}, .kind = RuleKind::Conflicting, .reason = ""},
      {.displayName = "absent", .patterns = {"nothing-like-this"}, .kind = RuleKind::Required, .reason = ""},
      {.displayName = "absent conflict", .patterns = {"nothing-like-this"}, .kind = RuleKind::Conflicting, .reason = ""},
  };
  const auto r = checkRules(rules, procs);
  REQUIRE(r.size() == 4);
  CHECK(r[0].ok);       // required + running
  CHECK_FALSE(r[1].ok); // conflicting + running
  CHECK_FALSE(r[2].ok); // required + missing
  CHECK(r[3].ok);       // conflicting + missing
}

TEST_CASE("mock backend confirms sets and rejects unknown params") {
  auto backend = mock::createMockBackend();
  REQUIRE(backend->start());
  std::vector<BackendEvent> ev;
  // The mock also sends moving meters on every poll; this test is about the other events.
  auto pollWithoutMeters = [&] {
    backend->poll(ev);
    std::erase_if(ev, [](const BackendEvent& e) {
      return std::holds_alternative<MetersEvent>(e) || std::holds_alternative<ScenesEvent>(e);
    });
  };
  pollWithoutMeters();
  REQUIRE(ev.size() == 1);
  REQUIRE(std::holds_alternative<ConnectedEvent>(ev[0]));
  const auto deviceId = std::get<ConnectedEvent>(ev[0]).model.info.id;

  ev.clear();
  REQUIRE(backend->set(deviceId, "input.3.phantom", 1.0f));
  CHECK_FALSE(backend->set(deviceId, "input.99.phantom", 1.0f));
  CHECK_FALSE(backend->set("other-device", "input.3.phantom", 1.0f));
  pollWithoutMeters();
  REQUIRE(ev.size() == 1);
  const auto& change = std::get<ValueChangedEvent>(ev[0]);
  CHECK(change.paramId == "input.3.phantom");
  CHECK(std::get<float>(change.value) == 1.0f);
}

TEST_CASE("mock backend stores, recalls and deletes scenes") {
  auto backend = mock::createMockBackend();
  REQUIRE(backend->start());
  std::vector<BackendEvent> ev;
  backend->poll(ev);
  const auto deviceId = std::get<ConnectedEvent>(ev[0]).model.info.id;
  REQUIRE(backend->set(deviceId, "input.3.phantom", 0.0f));
  REQUIRE(backend->storeScene("Test"));
  REQUIRE(backend->set(deviceId, "input.3.phantom", 1.0f));
  ev.clear();
  REQUIRE(backend->recallScene("Test"));
  backend->poll(ev);
  bool restored = false;
  for (const auto& e : ev)
    if (const auto* c = std::get_if<ValueChangedEvent>(&e); c && c->paramId == "input.3.phantom")
      restored = std::get<float>(c->value) == 0.0f;
  CHECK(restored);
  REQUIRE(backend->deleteScene("Test"));
  CHECK_FALSE(backend->recallScene("Test"));
}

TEST_CASE("settings move across the rename once, and never overwrite") {
  namespace fs = std::filesystem;
  const auto root = tormix::test::tempPath("tormix_test_migrate");
  fs::remove_all(root);
  const auto oldDir = root / "OpenQuantumMixer" / "oqm", newDir = root / "Tormix";
  fs::create_directories(oldDir / "instruments");
  std::ofstream(oldDir / "rig.json") << "{\"version\":1}";
  std::ofstream(oldDir / "layout.json") << "{}";
  std::ofstream(oldDir / "instruments" / "d05.json") << "{}";

  std::string error;
  CHECK(tormix::platform::migratePrefs(oldDir, newDir, &error) == 3);
  CHECK(error.empty());
  CHECK(fs::exists(newDir / "rig.json"));
  CHECK(fs::exists(newDir / "instruments" / "d05.json"));
  CHECK(fs::exists(oldDir / "rig.json"));  // the old folder stays, as a backup

  // Once the new folder exists, nothing is copied again (a later edit is never undone).
  std::ofstream(newDir / "rig.json") << "{\"version\":1,\"changed\":true}";
  CHECK(tormix::platform::migratePrefs(oldDir, newDir) == 0);
  std::ifstream in(newDir / "rig.json");
  std::string text((std::istreambuf_iterator<char>(in)), {});
  in.close();  // Windows can't remove a folder with an open file in it
  CHECK(text.find("changed") != std::string::npos);
  // No old folder: nothing to do.
  CHECK(tormix::platform::migratePrefs(root / "missing", root / "other") == 0);
  fs::remove_all(root);
}

TEST_CASE("platform: writeFileAtomic replaces the file, readFile reads it back, keepAside moves it") {
  namespace fs = std::filesystem;
  const auto dir = tormix::test::tempPath("tormix-test-files");
  fs::remove_all(dir);
  const auto file = dir / "sub" / "a.json";
  REQUIRE(tormix::platform::writeFileAtomic(file, "one"));  // creates the folders
  CHECK(*tormix::platform::readFile(file) == "one");
  REQUIRE(tormix::platform::writeFileAtomic(file, "two"));
  CHECK(*tormix::platform::readFile(file) == "two");
  CHECK_FALSE(fs::exists(fs::path(file).concat(".tmp")));
  // A folder in the way: fails, the old file stays, no temporary file is left behind.
  CHECK_FALSE(tormix::platform::writeFileAtomic(dir / "sub", "x"));
  CHECK_FALSE(fs::exists(dir / "sub.tmp"));
  CHECK_FALSE(tormix::platform::readFile(dir / "missing"));
  const auto bad = tormix::platform::keepAside(file);
  CHECK(bad == fs::path(file).concat(".bad"));
  CHECK_FALSE(fs::exists(file));
  CHECK(*tormix::platform::readFile(bad) == "two");
  fs::remove_all(dir);
}

TEST_CASE("platform: text helpers") {
  using namespace tormix::platform;
  CHECK(lower("KeyLab mkII ÄB") == "keylab mkii Äb");
  CHECK(trim("  \t a b \r\n") == "a b");
  CHECK(trim("   ").empty());
  CHECK(containsNoCase("Quantum HD 8", "hd 8"));
  CHECK(containsNoCase("x", ""));
  CHECK_FALSE(containsNoCase("Quantum", "scarlett"));
  CHECK(equalsNoCase("Cubase", "CUBASE"));
  CHECK_FALSE(equalsNoCase("Cubase", "Cubase 15"));
  CHECK(slug("KeyLab mkII 61") == "keylab-mkii-61");
  CHECK(slug("A/B: \xC3\x84") == "a-b----");
  CHECK(slug("").empty());
  CHECK(parseUnsigned("0210", 16) == 0x210u);
  CHECK(parseUnsigned("1ed8", 16) == 0x1ed8u);
  CHECK(parseUnsigned("003") == 3u);
  CHECK_FALSE(parseUnsigned(""));
  CHECK_FALSE(parseUnsigned("12x"));
  CHECK_FALSE(parseUnsigned("+1"));
  CHECK_FALSE(parseUnsigned(" 1"));
  CHECK_FALSE(parseUnsigned("99999999999999999999999"));
}

TEST_CASE("platform: spaces and numbers in names and ids") {
  CHECK(collapseSpaces("  ADAT  13 ") == "ADAT 13");
  CHECK(collapseSpaces("   ").empty());
  CHECK(firstNumber("USB 3/4") == 3);
  CHECK(firstNumber("Mic") == 0);
  CHECK(trailingNumber("route.adat.10") == 10);
  CHECK(trailingNumber("route.adat") == 0);
  CHECK(trailingNumber("7") == 0);
}

TEST_CASE("platform: decodeXml") {
  CHECK(decodeXml("a &amp; b &lt;c&gt; &quot;d&apos;") == "a & b <c> \"d'");
  CHECK(decodeXml("&#228;&#xE4;") == "\xC3\xA4\xC3\xA4");
  CHECK(decodeXml("R&B &amp; soul") == "R&B & soul");  // a bare '&' doesn't hide the entity after it
  CHECK(decodeXml("&nope; &#0; &#12x; &#x110000; &") == "&nope; &#0; &#12x; &#x110000; &");
}

TEST_CASE("platform: replaceFile puts the new file in the old one's place, or takes it away") {
  const auto dir = tormix::test::tempPath("tormix-replace");
  std::filesystem::create_directories(dir);
  const auto file = dir / "a.wav", part = dir / "a.wav.part";
  REQUIRE(writeFileAtomic(file, "old"));
  REQUIRE(writeFileAtomic(part, "new"));
  REQUIRE(replaceFile(part, file));
  CHECK(readFile(file).value_or("") == "new");
  CHECK_FALSE(std::filesystem::exists(part));
  CHECK_FALSE(replaceFile(part, file));  // nothing written
  CHECK(readFile(file).value_or("") == "new");
  // It can't go there: the old stays, the new is removed.
  std::filesystem::create_directories(dir / "folder" / "in");
  REQUIRE(writeFileAtomic(part, "new"));
  CHECK_FALSE(replaceFile(part, dir / "folder"));
  CHECK_FALSE(std::filesystem::exists(part));
  std::filesystem::remove_all(dir);
}

TEST_CASE("platform: appendUtf8 writes one to four bytes, and nothing for what isn't a character") {
  std::string s;
  for (const std::uint32_t c : {0x41u, 0xF8u, 0x20ACu, 0x1F3B9u}) CHECK(tormix::platform::appendUtf8(s, c));
  CHECK(s == "A\xC3\xB8\xE2\x82\xAC\xF0\x9F\x8E\xB9");
  for (const std::uint32_t c : {0u, 0xD800u, 0xDFFFu, 0x110000u}) CHECK_FALSE(tormix::platform::appendUtf8(s, c));
  CHECK(s.size() == 10);
}

TEST_CASE("platform: tildePath shortens the home folder only at a path boundary") {
  const auto home = tormix::platform::homeDir();
  if (home.empty()) return;
  // The rest of the path keeps the system's separators (~\Music\x.wav on Windows).
  CHECK(tormix::platform::tildePath(home / "Music" / "x.wav") == (std::filesystem::path("~") / "Music" / "x.wav").string());
  CHECK(tormix::platform::tildePath(home.string() + "other") == home.string() + "other");
  CHECK(tormix::platform::tildePath("/tmp/x") == "/tmp/x");
}
