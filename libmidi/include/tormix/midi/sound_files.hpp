#pragma once
// Sound lists from files, to add devices Tormix doesn't know: pure readers, tested.
//
//   Cubase/Nuendo patch name scripts (.txt): the format Cubase documents in its
//   "script documentation.txt". Cubase ships about 150 of them (Roland, Korg, Yamaha, E-mu,
//   Alesis ...), and users write their own; cubaseLibrary() lists both.
//   CSV: one sound per line, "bank msb, bank lsb, program, name, group" with a header line
//   naming the columns (any order; comma, semicolon or tab). Programs are read as 0-127,
//   or 1-128 when the list has no program 0.

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/profiles.hpp"

namespace tormix::midi::soundfiles {

// A patch name script found on this computer.
struct Script {
  std::string maker;   // [device manufacturer]
  std::string device;  // [device name]
  std::string app;     // "Cubase 15" (shipped with it), or "Cubase 15 (yours)"
  std::filesystem::path file;
};
// Cubase's own scripts (inactive ones too) and the user's, newest Cubase first; each device
// once (the newest Cubase's). Sorted by maker, then device.
std::vector<Script> cubaseLibrary();

// A profile id for a new device: "roland-jv-1080" (letters, digits and dashes).
std::string profileId(std::string_view maker, std::string_view device);

std::expected<InstrumentProfile, std::string> readCubaseScript(std::string_view text);
// `name`: the device's name (a CSV file doesn't say), e.g. from the file name.
std::expected<InstrumentProfile, std::string> readCsv(std::string_view text, std::string_view name);
// By the file's contents: a Cubase script, else CSV (named after the file).
std::expected<InstrumentProfile, std::string> readFile(const std::filesystem::path& file);

}  // namespace tormix::midi::soundfiles
