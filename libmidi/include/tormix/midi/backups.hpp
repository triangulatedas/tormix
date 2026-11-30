#pragma once
// Device backups and firmware files (SysEx): pure helpers, tested.
//
// Backups: what a device sent (a dump), saved as a .syx file per device in a folder of its
// own, named by date: <dir>/<device>/2026-11-30 18-20-05.syx. Restoring sends it back.
//
// Firmware: files that update a device over SysEx. A known kind says which device it is
// for, how to put the device into update mode, the port it then shows, and the pace it
// needs. Sending firmware is risky: a broken update can leave a device that doesn't start.

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/message.hpp"

namespace tormix::midi::backups {

struct Backup {
  std::filesystem::path file;
  std::string device;  // the folder's name
  std::filesystem::file_time_type saved;
  std::string when;    // "2026-11-30 18-20-05", from the file name
};

// A folder name for a device: its name without characters files can't have.
std::string folderName(std::string_view device);

// Saves `messages` as <dir>/<device>/<now>.syx (the folder is made); returns the file.
std::expected<std::filesystem::path, std::string> save(const std::filesystem::path& dir, std::string_view device,
                                                       std::span<const Message> messages);
// The device's backups, newest first.
std::vector<Backup> list(const std::filesystem::path& dir, std::string_view device);
// All devices with backups (folder names), sorted.
std::vector<std::string> devices(const std::filesystem::path& dir);
// Reads a .syx file into its messages.
std::expected<std::vector<Message>, std::string> load(const std::filesystem::path& file);

// ---- Firmware ---------------------------------------------------------------------------
struct Firmware {
  std::string device;     // "Behringer X-Touch"
  std::string what;       // "firmware and boot loader, 897 messages"
  std::string steps;      // how to put the device into update mode
  std::string port;       // the MIDI port it shows in update mode ("X-Touch UPDATE"); "" = any
  int gapMs = 100;        // pause between messages
  bool restartsItself = true;
};
// What a firmware file is for, if Tormix knows it.
std::optional<Firmware> recogniseFirmware(std::span<const Message> messages);
// How long sending takes at `gapMs` (31250 baud on DIN plus the pauses), in seconds.
double sendSeconds(std::span<const Message> messages, int gapMs);

}  // namespace tormix::midi::backups
