#pragma once
// Device-independent mixer model shared by all backends and surfaces.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace tormix {

struct Error {
  enum class Code : std::uint8_t { NotConnected, Io, Protocol, NotFound, Unsupported, InvalidArgument };
  Code code = Code::Io;
  std::string message;
};

enum class ParamKind : std::uint8_t { Continuous, Toggle, Enum, Text, Color };
// Fader: channel/mix faders (+10 dB top). Volume: output level knobs (main out, phones; 0 dB top).
enum class Curve : std::uint8_t { Linear, Fader, Volume, Unknown };

// Static description of one parameter.
struct ParamInfo {
  std::string id;        // canonical, device-relative: "input.5.gain", "mix.aux3.input.5.level"
  std::string nativeId;  // backend's own path: "line/ch5/preampgain"
  ParamKind kind = ParamKind::Continuous;
  double min = 0.0;      // engineering range (for display)
  double max = 1.0;
  std::string units;     // "dB", "gain", ...
  Curve curve = Curve::Linear;
  std::vector<std::string> enumLabels;
  // Choices the device won't take here, with why: empty, or one entry per label ("" = fine).
  std::vector<std::string> enumBlocked;
  bool readOnly = false;
  std::string label;     // for generic lists (routing, settings): "ADAT out 3"; "" = not listed
  std::string group;     // the list it belongs in: "ADAT outputs"
  // group "strip:<Section>" (kStripGroup): drawn on the strip of the input or mix its id starts
  // with ("input.N." or "mix.<id>."), under a caption <Section>, with `label` as its short name
  // ("Low", "Comp"). In id order; sections in the order their first parameter comes.
  // The moment's state, not a setting to carry over (a volume knob, mute, auto gain running):
  // an export of the device's settings leaves it out.
  bool transient = false;
};

inline constexpr std::string_view kStripGroup = "strip:";

// Continuous/toggle/enum values travel normalized 0..1; text as string.
// Color values are strings too: "#RRGGBB", or "" when no color is set (see colorText).
using ParamValue = std::variant<float, std::string>;

struct Param {
  ParamInfo info;
  ParamValue value;
};

enum class ChannelKind : std::uint8_t { Analog, Digital, Playback, Other };

struct Channel {
  int number = 0;               // 1-based
  std::string id;               // "input.5"
  std::string hardwareLabel;    // "In 5"
  std::string userLabel;        // user-assigned name, may be empty
  ChannelKind kind = ChannelKind::Other;
  std::optional<int> stereoPartner;  // number of the linked channel, if linked
};

struct Mix {
  std::string id;             // "main", "aux3"
  std::string label;          // name set on the device ("Monitor"), else the hardware label
  std::string hardwareLabel;  // physical outputs: "Main L/R", "Out 3/4"
};

struct Capabilities {
  bool preamps = false;
  bool sends = false;
  bool routing = false;
  bool stereoLink = false;
  bool meters = false;
  bool scenes = false;
};

struct DeviceInfo {
  std::string id;        // stable id, e.g. "quantum-<serial>"
  std::string name;      // "Quantum HD 8"
  std::string serial;
  std::string firmware;
  std::string backend;   // "quantum", "mock", ...
  // The device's own names for the channels of its audio stream, in the stream's order, and
  // udev's id of its sound card: for systems that don't name them (Linux: PipeWire's Pro Audio
  // calls them AUX0..). Empty when the backend can't read them.
  std::string audioCard;
  std::vector<std::string> audioInputs, audioOutputs;
};

struct DeviceModel {
  DeviceInfo info;
  Capabilities caps;
  std::vector<Channel> inputs;
  std::vector<Mix> mixes;
  std::map<std::string, Param, std::less<>> params;

  [[nodiscard]] const Param* find(std::string_view id) const;
  [[nodiscard]] Param* find(std::string_view id);
  [[nodiscard]] const Channel* input(int number) const;

  // Recompute Channel::stereoPartner from the "input.N.link" parameters.
  // Pairs are odd/even neighbours (1/2, 3/4, ...), as on the Quantum.
  void refreshStereoPairs();

  // After "input.N.name" or "mix.<id>.name" changed: update Channel::userLabel / Mix::label.
  void refreshLabel(std::string_view paramId);

  // After "<id>.blockedChoices" changed (choices of <id> the device won't take now, a text with
  // one line per choice: the reason, or empty): update <id>'s enumBlocked. For limits that
  // change while connected (the sample rate); fixed ones are enumBlocked from the start.
  void refreshBlockedChoices(std::string_view paramId);
};

inline constexpr std::string_view kBlockedChoicesSuffix = ".blockedChoices";
// The text for a "<id>.blockedChoices" parameter: one reason per choice ("" = it can be chosen),
// "" when none is blocked.
[[nodiscard]] std::string blockedChoicesText(const std::vector<std::string>& reasons);

// Odd/even neighbour of a channel: 1<->2, 3<->4, ...
[[nodiscard]] constexpr int pairNeighbour(int channel) { return channel % 2 == 1 ? channel + 1 : channel - 1; }

// Enum values travel as index / (count - 1).
[[nodiscard]] float enumValue(std::size_t index, std::size_t count);
[[nodiscard]] std::optional<std::size_t> enumIndex(const Param& p);  // nullopt if not an enum value
[[nodiscard]] std::optional<std::size_t> enumIndex(float value, std::size_t count);

[[nodiscard]] std::string toString(const ParamValue& v);
// Normalized value -> engineering text ("+32.0 dB"), falls back to the normalized value.
[[nodiscard]] std::string formatValue(const Param& p);
// "input.N.link": it changes which channels are stereo pairs (DeviceModel::refreshStereoPairs).
[[nodiscard]] inline bool isLinkParam(std::string_view id) { return id.starts_with("input.") && id.ends_with(".link"); }
// The value is of the parameter's kind: text for Text and Color, a number for the others.
bool valueFits(const ParamInfo& info, const ParamValue& value);

// 0xAARRGGBB -> "#RRGGBB"; "" when alpha is 0 (no color set).
[[nodiscard]] std::string colorText(std::uint32_t argb);
// "#RRGGBB" -> 0xRRGGBB; nullopt for "" or anything else.
[[nodiscard]] std::optional<std::uint32_t> parseColor(std::string_view text);
[[nodiscard]] std::optional<std::uint32_t> colorOf(const Param* p);

}  // namespace tormix
