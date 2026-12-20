#pragma once
// A whole rig in one file, to carry it to another computer (docs/RIG_TRANSFER.md): the MIDI
// rig, the files it refers to (software instruments' sounds, slot snapshots, imported sound
// lists), the ports that were connected, and each audio interface's settings.
//
// The same device's ports are named differently on each system ("X-Touch INT" on macOS,
// "ESI M4U eX MIDI 3" on Linux, where macOS may say "ESI M4U eX Port 3"), so an import first
// matches the file's ports to the ones here; the user corrects what was matched wrongly.
//
// A bare rig.json (copied from another computer's settings folder) imports too: without its
// files, ports and devices.

#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/ports.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::midi {

inline constexpr std::string_view kRigTransferFormat = "Tormix rig";
inline constexpr int kRigTransferVersion = 1;

struct RigTransfer {
  std::string exported;  // when, UTC ("2026-12-20T14:02:23Z"); "" if the file doesn't say
  std::string system;    // "macOS", "Linux", "Windows"; "" if the file doesn't say
  Rig rig;
  std::vector<PortInfo> ports;               // connected when exported, inputs and outputs
  std::map<std::string, std::string> files;  // rig-folder-relative path -> contents
  std::vector<std::string> devices;          // each audio interface's settings (device_settings.hpp JSON)
  bool bare = false;                         // read from a plain rig.json
};

// "macOS", "Linux" or "Windows": the system this runs on.
[[nodiscard]] std::string_view systemName();

// The rig as it is here, for a file: stamped now and with this system's name, its files from
// `rigFolder` (rigFiles), the connected ports inputs first. The audio interfaces' settings are
// the caller's to add (`devices`).
[[nodiscard]] RigTransfer makeRigTransfer(Rig rig, const std::filesystem::path& rigFolder, std::vector<PortInfo> inputs,
                                          const std::vector<PortInfo>& outputs);

[[nodiscard]] std::string rigTransferJson(const RigTransfer& t);
[[nodiscard]] std::expected<RigTransfer, std::string> parseRigTransfer(std::string_view text);

// The files of `rigFolder` the rig needs elsewhere: its software instruments' sounds, the
// sound slots' snapshots and the imported sound lists (Instruments/). Missing ones are left out.
[[nodiscard]] std::map<std::string, std::string> rigFiles(const Rig& rig, const std::filesystem::path& rigFolder);
// Writes them into `rigFolder`. Paths that would leave it (absolute, "..") are refused.
std::expected<void, std::string> writeRigFiles(const std::map<std::string, std::string>& files,
                                               const std::filesystem::path& rigFolder);

// Calls `f` for every port the rig refers to (groups, tracks, performances, names, sound lists,
// channels, clock, performance switch, MIDI learn), with its direction; `f` may change it.
void forEachPort(Rig& rig, const std::function<void(Direction, PortRef&)>& f);

// One of the file's ports and the port here it becomes.
struct PortMatch {
  Direction direction = Direction::In;
  PortRef from;
  std::string device;         // its device, as the other computer named it ("" = not known)
  std::optional<PortRef> to;  // the port here; nullopt = not mapped (the rig keeps the file's name)
  // Same: by its name; Similar: by a name that differs only in spelling ("Port 3" / "MIDI 3",
  // "X-TOUCH_INT" / "INT"), or the same position on a device of the same name; None: not found.
  enum class How : std::uint8_t { Same, Similar, None } how = How::None;
  bool operator==(const PortMatch&) const = default;
};

// Every port the file's rig refers to, matched to the connected `inputs` and `outputs`: each
// port here is given to one at most. Inputs first, then outputs, by name.
[[nodiscard]] std::vector<PortMatch> matchPorts(const RigTransfer& t, const std::vector<PortInfo>& inputs,
                                                const std::vector<PortInfo>& outputs);
// Puts the matched ports in the rig's place of the file's (the device returns too, which go
// by the output's name). Unmatched ones stay as they are.
void applyPortMatches(Rig& rig, const std::vector<PortMatch>& matches);

}  // namespace tormix::midi
