#pragma once
// Instrument profiles: what a device on a track's output understands (program change,
// bank select, CC7/CC10) and its patch names. Built in: General MIDI, Roland GS,
// Yamaha XG, "Analog (notes only)", and the devices in libmidi/profiles/ (Roland
// INTEGRA-7 with all 6023 presets, MC-101, SE-02, TD-25).
// Imported ones (MIDNAM, .ins, CSV) come in step 5, converted to the same JSON format
// (see profileFromJson; libmidi/profiles/integra-7.json is an example).

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::midi {

struct Patch {
  int bankMsb = -1;  // -1 = not part of the selection
  int bankLsb = -1;
  int program = 0;   // 0..127 (shown as 1..128)
  std::string name;
  std::string category;
  std::string group;   // e.g. "SRX / SRX-07: Ultimate Keys"; empty for flat lists
  bool drums = false;  // a drum kit rather than a tone
};

struct InstrumentProfile {
  enum class Bank : std::uint8_t { None, Msb, Lsb, MsbLsb };

  std::string id;
  std::string name;
  std::string manufacturer;
  std::vector<std::string> ports;  // output port names this profile is the default for
  int channel = 0;  // the channel the device listens on (1..16: TD-25 10), for new tracks; 0 = not fixed
  bool volumeCc = true;       // responds to CC7
  bool panCc = true;          // responds to CC10
  bool programChange = true;
  Bank bank = Bank::MsbLsb;   // which bank select messages it understands
  std::vector<Patch> patches;

  // The patch with that bank and program, null when there is none.
  [[nodiscard]] const Patch* patch(int bankMsb, int bankLsb, int program) const;
  std::map<int, std::string> drumNotes;  // note -> name, for the drum channel
  std::map<int, std::string> ccNames;    // e.g. 74 = "Cutoff", for later knob mapping

  // Whole-module setups the device can recall, such as the INTEGRA-7's Studio Sets or the
  // U-110's patches: a program change (with bank select) on one control channel loads all
  // its parts at once. count 0 = the device has none.
  struct Scenes {
    std::string name;   // "Studio Set", "Patch"
    int channel = 16;   // 1..16
    int bankMsb = -1;   // -1 = don't send
    int bankLsb = -1;
    int count = 0;
    std::vector<std::string> names;  // by number, when known (imported); else read from the device or numbered
    bool operator==(const Scenes&) const = default;
  } scenes;

  [[nodiscard]] bool sendsBankMsb() const { return bank == Bank::Msb || bank == Bank::MsbLsb; }
  [[nodiscard]] bool sendsBankLsb() const { return bank == Bank::Lsb || bank == Bank::MsbLsb; }
};

inline constexpr std::string_view kProfileGm = "gm";
inline constexpr std::string_view kProfileGs = "gs";
inline constexpr std::string_view kProfileXg = "xg";
inline constexpr std::string_view kProfileAnalog = "analog";
inline constexpr std::string_view kProfileIntegra7 = "integra-7";

const std::vector<InstrumentProfile>& builtinProfiles();

// The profile meant for a device on this output port (its "ports" list names it):
// imported profiles first, then built-in ones. nullptr if none.
const InstrumentProfile* profileForPort(const std::vector<InstrumentProfile>& imported, std::string_view portName);

// The instrument profile file format ("format": "tormix-instrument").
std::expected<InstrumentProfile, std::string> profileFromJson(std::string_view text);
std::string profileToJson(const InstrumentProfile& profile);
std::expected<InstrumentProfile, std::string> loadProfile(const std::filesystem::path& file);

}  // namespace tormix::midi
