#pragma once
// Port names from Cubase (or Nuendo): its Studio > MIDI Port Setup "Show As" names,
// stored in "Port Setup.xml" in its preferences folder; read, and written back. On macOS each MIDI port there is
// keyed by the CoreMIDI endpoint unique id ("I|MIDI System|837604492"), so twin interfaces match exactly; on
// Windows by the port's system name ("I|Windows MIDI|INTEGRA-7"), so twins (two ports of that name) don't match.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/ports.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::midi {

struct CubasePortName {
  Direction direction = Direction::In;
  std::int64_t uniqueId = 0;  // 0 on Windows
  std::string systemName;  // the port's name when Cubase saw it
  std::string userName;    // the name given in Cubase; may be empty
  bool hidden = false;     // "Visible" unticked in Cubase
  bool byName = false;     // Windows: Cubase keys the port by systemName, there is no id
};

struct CubaseSetup {
  std::string app;  // "Cubase 15"
  std::filesystem::path file;
};

// "Cubase 15" -> 15, "Cubase 9.5" -> 9: the major version, for sorting newest first.
int cubaseVersion(std::string_view app);
// Each Cubase/Nuendo version's own settings folder (macOS ~/Library/Preferences/Cubase 15,
// Windows %APPDATA%\Steinberg\Cubase 15_64), as {"Cubase 15", folder}; in no order.
std::vector<CubaseSetup> cubasePrefFolders();
// Installed Cubase/Nuendo versions with a Port Setup.xml, newest first.
std::vector<CubaseSetup> findCubaseSetups();

std::vector<CubasePortName> parseCubasePortSetup(std::string_view xml);
std::expected<std::vector<CubasePortName>, std::string> loadCubasePortSetup(const std::filesystem::path& file);

// Copies Cubase's names onto the rig's connected ports, matched by unique id (Windows: by the
// system name, when exactly one connected port has it). A name whose
// id isn't connected (macOS gave the port a new id, e.g. after a driver update) goes to the
// connected port with the same system name, but only when exactly one port has that name
// and Cubase has no name for that port's current id.
// `replace` also overwrites names the rig already has. Returns how many names were set.
int importCubaseNames(Rig& rig, const std::vector<CubasePortName>& names, const std::vector<PortInfo>& inputs,
                      const std::vector<PortInfo>& outputs, bool replace);

// Writing the rig's names back into Port Setup.xml. Only the UserName of MIDI ports that
// Cubase already lists and that are connected now with a name in the rig changes; the rest
// of the file (audio ports, hidden flags, other ports) stays byte for byte. Windows ports
// match by system name, and only when one connected port has that name. Ports Cubase
// has never seen are listed in `unknown`: Cubase adds them itself the next time it runs.
struct CubaseExport {
  std::string xml;                   // the new file
  int changed = 0;                   // names written
  std::vector<std::string> unknown;  // "MC-101 (MIDISPORT 2 B, out)": not in Cubase's file
};
[[nodiscard]] CubaseExport exportCubaseNames(std::string_view xml, const Rig& rig, const std::vector<PortInfo>& inputs,
                                             const std::vector<PortInfo>& outputs);
// Replaces the file in one step, after copying the old one to "<file>.tormix-backup".
// Cubase must not be running: it writes this file when it quits.
std::expected<void, std::string> writeCubasePortSetup(const std::filesystem::path& file, std::string_view xml);

}  // namespace tormix::midi
