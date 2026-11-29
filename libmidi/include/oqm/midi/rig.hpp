#pragma once
// The MIDI rig: input groups and DAW-style MIDI tracks. Plain data, edited by the UI
// and read by the router. Saved as rig.json (step 3).

#include <compare>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "oqm/midi/ports.hpp"
#include "oqm/midi/profiles.hpp"

namespace oqm::midi {

inline constexpr std::string_view kAllInputs = "all";  // id of the "All MIDI In" group

// A named set of input ports. "All MIDI In" is the group with id kAllInputs.
struct InputGroup {
  std::string id;
  std::string name;
  std::set<PortRef> members;
};

// Where a track takes its MIDI from: one port, or a group of ports.
struct Source {
  enum class Kind : std::uint8_t { Port, Group } kind = Kind::Group;
  PortRef port;                             // Kind::Port
  std::string groupId{kAllInputs};          // Kind::Group
  bool operator==(const Source&) const = default;
};

// Where a track sends its MIDI. A VST3 instrument will become a second kind here.
struct Sink {
  PortRef port;
  auto operator<=>(const Sink&) const = default;
};

// Which kinds of message a track lets through.
struct PassFilter {
  bool notes = true;
  bool cc = true;
  bool pitchBend = true;
  bool aftertouch = true;  // channel and poly
  bool program = true;
  bool sysex = false;
  bool realtime = false;   // clock, start/stop, song position and other system messages
  bool operator==(const PassFilter&) const = default;
};

struct Track {
  std::string id;
  std::string name;
  std::string color;  // "#RRGGBB" or empty

  Source in;
  int inChannel = 0;   // 0 = any, 1..16
  Sink out;
  int outChannel = 0;  // 0 = same as in, 1..16
  std::string profile; // instrument profile id; empty = generic (sends whatever is set)

  int volume = 100;    // CC7, 0..127; -1 = don't send
  int pan = 64;        // CC10, 0..127; -1 = don't send
  int program = -1;    // 0..127 (shown as 1..128); -1 = don't send
  int bankMsb = -1;    // CC0; -1 = don't send
  int bankLsb = -1;    // CC32; -1 = don't send

  int transpose = 0;   // semitones, -48..48
  int velScale = 100;  // percent
  int velOffset = 0;
  int lowNote = 0;     // key range on the input side, for splits
  int highNote = 127;

  PassFilter pass;
  bool enabled = true;
  bool mute = false;
  bool solo = false;

  std::optional<std::string> mixerChannel;  // link to a Quantum strip (step 5)

  bool operator==(const Track&) const = default;
};

// A name the user gives a port, e.g. "U-110" for "MIDISPORT 1 A". Inputs and outputs are
// named separately: one MIDI interface socket pair often has different gear on In and Out.
struct PortName {
  Direction direction = Direction::Out;
  PortRef port;
  std::string name;
};

struct Rig {
  std::vector<InputGroup> groups;
  std::vector<Track> tracks;
  std::vector<PortName> portNames;
  // Imported instrument profiles (step 5). Not saved in rig.json; the built-ins are always there.
  std::vector<InstrumentProfile> profiles;

  // An imported profile, else a built-in one; nullptr for "" or an unknown id.
  [[nodiscard]] const InstrumentProfile* profile(std::string_view id) const;

  // The user's name for a port, or "" when it has none.
  [[nodiscard]] std::string portName(Direction d, const PortRef& port) const;
  // Sets (or with "" removes) the user's name for a port.
  void setPortName(Direction d, const PortRef& port, std::string name);
  // What to show: the user's name, else the system's ("MIDISPORT 1 A #2").
  [[nodiscard]] std::string displayName(Direction d, const PortRef& port) const;

  [[nodiscard]] const InputGroup* group(std::string_view id) const;
  [[nodiscard]] const Track* track(std::string_view id) const;
  // True when the track's source includes the port.
  [[nodiscard]] bool sourceContains(const Source& s, const PortRef& port) const;
  // Enabled, not muted, and allowed by solo (when any enabled track is soloed, only soloed ones play).
  [[nodiscard]] bool plays(const Track& t) const;
};

// Ports that drive a DAW or a mixer rather than play notes: the KeyLab "DAW" port
// (Mackie Control), X-Touch, the Quantum "Control" port. Left out of All MIDI In by default.
bool isControlSurfacePort(std::string_view name);

// All MIDI In with every input except control-surface ports.
InputGroup defaultAllGroup(const std::vector<PortInfo>& inputs);

// Points the rig's port references at the ports that are connected now: a saved port
// whose device moved to another USB socket, or a file written without USB locations.
// Two identical devices are never swapped: when the saved socket is empty and the rig
// refers to more than one port of that name, the reference stays "not connected".
// Returns true if anything changed.
bool resolvePorts(Rig& rig, const std::vector<PortInfo>& inputs, const std::vector<PortInfo>& outputs);

// The channel a track's program/volume/pan go out on: its out channel, else its in
// channel, else 1.
int setupChannel(const Track& t);

}  // namespace oqm::midi
