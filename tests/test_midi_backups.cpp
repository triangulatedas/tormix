#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include "tormix/midi/backups.hpp"
#include "temp_dir.hpp"

using namespace tormix::midi;

namespace {
Message sx(std::vector<std::uint8_t> b) {
  Message m;
  m.bytes = std::move(b);
  return m;
}
}  // namespace

TEST_CASE("backups: saved per device by date, listed newest first, read back") {
  const auto dir = tormix::test::tempPath("tormix-test-backups");
  std::filesystem::remove_all(dir);
  CHECK(backups::folderName("MidiVerb 4") == "MidiVerb 4");
  CHECK(backups::folderName("A/B: C?") == "A-B- C-");
  CHECK(backups::list(dir, "MidiVerb 4").empty());

  const std::vector dump{sx({0xF0, 0x00, 0x00, 0x0E, 0x11, 0x0D, 0x03, 0x01, 0xF7}), sx({0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7})};
  auto a = backups::save(dir, "MidiVerb 4", dump);
  REQUIRE(a);
  auto b = backups::save(dir, "MidiVerb 4", dump);  // the same second: a second file, not overwritten
  REQUIRE(b);
  CHECK(*a != *b);
  const auto list = backups::list(dir, "MidiVerb 4");
  CHECK(list.size() == 2);
  CHECK(backups::devices(dir) == std::vector<std::string>{"MidiVerb 4"});
  auto back = backups::load(list.front().file);
  REQUIRE(back);
  CHECK(back->size() == 2);
  CHECK((*back)[0].bytes == dump[0].bytes);
  CHECK_FALSE(backups::save(dir, "X", {}));
  std::filesystem::remove_all(dir);
}

TEST_CASE("firmware: the Behringer X-Touch update file") {
  // Shaped like X-TOUCH_sysex_update_1-25_1-07.syx: data blocks (part 00 firmware, 20 boot
  // loader), then the closing message.
  std::vector<Message> fw;
  for (int i = 0; i < 3; ++i) fw.push_back(sx({0xF0, 0x00, 0x20, 0x32, 0x40, 0x46, 0x00, 0x06, static_cast<std::uint8_t>(i), 0x11, 0xF7}));
  fw.push_back(sx({0xF0, 0x00, 0x20, 0x32, 0x40, 0x46, 0x20, 0x06, 0x00, 0x22, 0xF7}));
  fw.push_back(sx({0xF0, 0x00, 0x20, 0x32, 0x40, 0x47, 0xF7}));
  const auto f = backups::recogniseFirmware(fw);
  REQUIRE(f);
  CHECK(f->device == "Behringer X-Touch");
  CHECK(f->what == "firmware and boot loader, 5 messages");
  CHECK(f->port == "X-Touch UPDATE");
  CHECK(f->gapMs == 100);
  // Without the closing message, or with foreign data: not this firmware.
  CHECK_FALSE(backups::recogniseFirmware(std::span(fw).first(4)));
  fw[1] = sx({0xF0, 0x41, 0x10, 0x00, 0xF7});
  CHECK_FALSE(backups::recogniseFirmware(fw));
  // 897 messages of 90 bytes at 100 ms: about 2 minutes on DIN.
  std::vector<Message> big(897, sx(std::vector<std::uint8_t>(90, 0)));
  CHECK(backups::sendSeconds(big, 100) == doctest::Approx(89.7 + 897 * 90 * 10.0 / 31250.0));
}
