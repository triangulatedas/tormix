// The Linux desktop's shared rules (libplatform/freedesktop): file URIs and the Trash.
#if defined(__linux__)
#include <doctest/doctest.h>

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>

#include "tormix/platform/files.hpp"
#include "tormix/platform/freedesktop.hpp"
#include "temp_dir.hpp"

namespace fs = std::filesystem;
using namespace tormix::platform;

namespace {

// $XDG_DATA_HOME for one test: the home Trash goes there.
struct DataHome {
  std::optional<std::string> before;
  explicit DataHome(const fs::path& dir) {
    if (const char* v = std::getenv("XDG_DATA_HOME")) before = v;
    setenv("XDG_DATA_HOME", dir.c_str(), 1);
  }
  ~DataHome() {
    if (before) setenv("XDG_DATA_HOME", before->c_str(), 1);
    else unsetenv("XDG_DATA_HOME");
  }
};

std::string text(const fs::path& file) { return readFile(file).value_or(""); }

}  // namespace

TEST_CASE("freedesktop: file URIs and back - spaces and letters beyond ASCII are escaped") {
  CHECK(fileUri("/home/a b/Søng #1.flac") == "file:///home/a%20b/S%C3%B8ng%20%231.flac");
  CHECK(uriToPath("file:///home/a%20b/S%C3%B8ng%20%231.flac") == "/home/a b/Søng #1.flac");
  CHECK(uriToPath("file:///x%2") == "/x%2");  // a broken escape stays as it is
  CHECK(uriToPath("https://example.com/x") == "");
}

TEST_CASE("freedesktop: the Trash keeps where an item came from - a second of the same name is numbered") {
  const auto root = tormix::test::tempPath("tormix-test-trash");
  fs::remove_all(root);
  fs::create_directories(root / "reels" / "Reel 1");
  { std::ofstream(root / "reels" / "Reel 1" / "reel.json") << "{}"; }
  DataHome home(root / "data");

  CHECK(moveToTrash(root / "reels" / "Reel 1") == "");
  CHECK_FALSE(fs::exists(root / "reels" / "Reel 1"));
  const auto trash = root / "data" / "Trash";
  CHECK(fs::exists(trash / "files" / "Reel 1" / "reel.json"));
  const auto info = text(trash / "info" / "Reel 1.trashinfo");
  CHECK(info.starts_with("[Trash Info]\n"));
  CHECK(info.contains(std::format("Path={}\n", percentEncodePath((root / "reels" / "Reel 1").string()))));
  CHECK(info.contains("DeletionDate="));

  // Another "Reel 1", deleted later: next to the first, not over it.
  fs::create_directories(root / "reels" / "Reel 1");
  CHECK(moveToTrash(root / "reels" / "Reel 1") == "");
  CHECK(fs::exists(trash / "files" / "Reel 1.2"));
  CHECK(fs::exists(trash / "info" / "Reel 1.2.trashinfo"));
  CHECK(fs::exists(trash / "files" / "Reel 1" / "reel.json"));

  CHECK_FALSE(moveToTrash(root / "reels" / "gone").empty());  // not there: says why
  fs::remove_all(root);
}

TEST_CASE("freedesktop: on another file system, the Trash at its top - paths relative to it") {
  // /dev/shm is a file system of its own on most systems; skipped where it isn't.
  const auto root = tormix::test::tempPath("tormix-test-trash-top");
  fs::remove_all(root);
  fs::create_directories(root);
  struct stat tmp {}, shm {};
  if (stat(root.c_str(), &tmp) != 0 || stat("/dev/shm", &shm) != 0 || tmp.st_dev == shm.st_dev) {
    MESSAGE("no second file system to try");
    fs::remove_all(root);
    return;
  }
  const auto item = fs::path("/dev/shm") / root.filename();
  fs::remove_all(item);
  { std::ofstream(item) << "take"; }
  DataHome home(root / "data");
  CHECK(moveToTrash(item) == "");
  CHECK_FALSE(fs::exists(item));
  const auto trash = fs::path("/dev/shm") / std::format(".Trash-{}", getuid());
  const auto name = item.filename().string();
  CHECK(fs::exists(trash / "files" / name));
  CHECK(text(trash / "info" / (name + ".trashinfo")).contains(std::format("Path={}\n", percentEncodePath(name))));
  CHECK(fs::status(trash).permissions() == fs::perms::owner_all);
  CHECK_FALSE(fs::exists(root / "data" / "Trash" / "files" / name));  // not copied home
  // Only what this test put there goes.
  fs::remove(trash / "files" / name);
  fs::remove(trash / "info" / (name + ".trashinfo"));
  std::error_code ec;
  fs::remove(trash / "files", ec);
  fs::remove(trash / "info", ec);
  fs::remove(trash, ec);
  fs::remove_all(root);
}
#endif
