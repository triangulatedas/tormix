#pragma once
// Port names from Cubase (or Nuendo): its Studio > MIDI Port Setup "Show As" names,
// stored in "Port Setup.xml" in its preferences folder. Each MIDI port there is keyed by
// the CoreMIDI endpoint unique id ("I|MIDI System|837604492"), so twin interfaces match exactly.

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
  std::int64_t uniqueId = 0;
  std::string systemName;  // the port's name when Cubase saw it
  std::string userName;    // the name given in Cubase; may be empty
  bool hidden = false;     // "Visible" unticked in Cubase
};

struct CubaseSetup {
  std::string app;  // "Cubase 15"
  std::filesystem::path file;
};

// Installed Cubase/Nuendo versions with a Port Setup.xml, newest first.
std::vector<CubaseSetup> findCubaseSetups();

std::vector<CubasePortName> parseCubasePortSetup(std::string_view xml);
std::expected<std::vector<CubasePortName>, std::string> loadCubasePortSetup(const std::filesystem::path& file);

// Copies Cubase's names onto the rig's connected ports, matched by unique id. A name whose
// id isn't connected (macOS gave the port a new id, e.g. after a driver update) goes to the
// connected port with the same system name, but only when exactly one port has that name
// and Cubase has no name for that port's current id.
// `replace` also overwrites names the rig already has. Returns how many names were set.
int importCubaseNames(Rig& rig, const std::vector<CubasePortName>& names, const std::vector<PortInfo>& inputs,
                      const std::vector<PortInfo>& outputs, bool replace);

}  // namespace tormix::midi
