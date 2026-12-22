#pragma once
// The Quantum's own USB control protocol (QUANTUM_USB_PROTOCOL.md): the messages on its vendor
// interface's bulk pair, the status block, and what the USB descriptors tell about the device.
// Pure functions, no I/O, so everything here is unit-testable.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::quantum::usb {

// Makers whose Quantums speak this protocol: Fender (the Quantum HD) and PreSonus (earlier ones).
inline constexpr std::uint16_t kVendorFender = 0x1ed8;
inline constexpr std::uint16_t kVendorPreSonus = 0x194f;

// A four-letter code as the notes write it ("GetP"). On the wire it is this u32, little endian,
// so its bytes read backwards ("PteG").
[[nodiscard]] constexpr std::uint32_t fourcc(std::string_view s) {
  return s.size() == 4 ? (static_cast<std::uint32_t>(static_cast<unsigned char>(s[0])) << 24) |
                             (static_cast<std::uint32_t>(static_cast<unsigned char>(s[1])) << 16) |
                             (static_cast<std::uint32_t>(static_cast<unsigned char>(s[2])) << 8) |
                             static_cast<std::uint32_t>(static_cast<unsigned char>(s[3]))
                       : 0;
}
[[nodiscard]] std::string fourccText(std::uint32_t code);

inline constexpr std::uint32_t kGet = fourcc("GetP");
inline constexpr std::uint32_t kSet = fourcc("SetP");
inline constexpr std::uint32_t kReply = fourcc("Rply");
inline constexpr std::uint32_t kAppl = fourcc("Appl");
inline constexpr std::uint32_t kStatus = fourcc("QUSt");
inline constexpr std::uint32_t kInt = fourcc("Pari");
inline constexpr std::uint32_t kFloat = fourcc("Para");
inline constexpr std::uint32_t kName = fourcc("St32");
inline constexpr std::uint32_t kGains = fourcc("mprm");

inline constexpr std::uint32_t kSectionGlobal = 0;
inline constexpr std::uint32_t kSectionInput = 1;

// The globals' setting ids (kSectionGlobal), as the status holds them and SetP takes them.
namespace global {
inline constexpr std::uint32_t kDimMute = 0;  // bits: 1 dim, 2 mute
inline constexpr std::uint32_t kMuteButton = 1;
inline constexpr std::uint32_t kMainOut = 2;  // dB
inline constexpr std::uint32_t kDimAmount = 3;  // dB
inline constexpr std::uint32_t kMainEncoder = 4;  // the outputs the main volume knob sets
inline constexpr std::uint32_t kSpeakerMode = 5;  // kSpeakerModes
inline constexpr std::uint32_t kSpeakers = 6;     // bits: 1 A, 2 B
inline constexpr std::uint32_t kPhones1 = 7;      // dB
inline constexpr std::uint32_t kPhones1Source = 8;  // a mix
inline constexpr std::uint32_t kPhones2 = 9;
inline constexpr std::uint32_t kPhones2Source = 10;
inline constexpr std::uint32_t kSpdifSource = 11;  // a mix, or kSpdifOwnSource
inline constexpr std::uint32_t kMixerMode = 14;    // StatusLayout::mixerModes' values
inline constexpr std::uint32_t kLedBrightness = 15;  // percent
}  // namespace global

// An input's setting ids (kSectionInput, by channel).
namespace input {
inline constexpr std::uint32_t kName = 0;
inline constexpr std::uint32_t kLink = 1;  // the pair, sent for both its channels
inline constexpr std::uint32_t kGain = 2;  // dB
inline constexpr std::uint32_t kTrim = 3;  // dB
inline constexpr std::uint32_t kHpf = 4;
inline constexpr std::uint32_t kPad = 5;
inline constexpr std::uint32_t kAutoGain = 6;  // 1 starts it; it ends by itself
inline constexpr std::uint32_t kPhantom = 10;
}  // namespace input

// The choices of the globals that are one, in the device's order, as Universal Control
// names them; speaker switching's values in the order of its labels.
inline constexpr std::array<std::string_view, 2> kMuteButtonLabels{"Mute", "Dim"};
inline constexpr std::array<std::string_view, 3> kSpeakerModeLabels{"Off", "A - B", "A - A + B"};
inline constexpr std::array<std::int32_t, 3> kSpeakerModes{0, 26, 30};
// The S/PDIF output's source that is no mix: the S/PDIF input passed through.
inline constexpr std::int32_t kSpdifOwnSource = 15;
inline constexpr std::string_view kSpdifOwnLabel = "S/PDIF Out";

// One message. An ack (the device's answer to a SetP) is the 8-byte header alone: op == 0.
struct Message {
  bool fromDevice = false;  // direction byte 0x81; 0x01 from the host
  std::uint32_t seq = 0;
  std::uint32_t op = 0;
  std::uint32_t target = 0;
  std::uint32_t section = 0;
  std::uint32_t kind = 0;
  std::vector<std::uint8_t> body;  // after the kind and size fields
};
[[nodiscard]] inline bool isAck(const Message& m) { return m.op == 0; }

[[nodiscard]] std::vector<std::uint8_t> encode(const Message& m);
[[nodiscard]] std::expected<Message, std::string> decode(std::span<const std::uint8_t> bytes);

// The status read: GetP Appl QUSt with `statusSize` zero bytes, which the answer fills.
[[nodiscard]] Message makeStatusRequest(std::uint32_t seq, std::size_t statusSize);

// Settings (SetP Appl): body ch | id | value.
[[nodiscard]] Message makeSetInt(std::uint32_t seq, std::uint32_t section, std::uint32_t ch, std::uint32_t id, std::int32_t v);
[[nodiscard]] Message makeSetFloat(std::uint32_t seq, std::uint32_t section, std::uint32_t ch, std::uint32_t id, float v);
[[nodiscard]] Message makeSetName(std::uint32_t seq, std::uint32_t section, std::uint32_t ch, std::uint32_t id,
                                  std::string_view name);  // cut to 31 bytes, NUL padded to 32

// One mixer gain: source -> one side of a mix, in dB (kGainOff = off).
struct Gain {
  std::uint8_t source = 0;
  std::uint8_t mix = 0;
  std::uint8_t side = 0;  // 0 left, 1 right
  float db = 0.0f;
  bool operator==(const Gain&) const = default;
};
inline constexpr float kGainOff = -145.0f;
inline constexpr std::size_t kGainsPerMessage = 60;
// SetP mprm, one message per kGainsPerMessage gains (the last one shorter).
[[nodiscard]] std::vector<Message> makeSetGains(std::uint32_t firstSeq, std::span<const Gain> gains);
[[nodiscard]] std::expected<std::vector<Gain>, std::string> parseGains(const Message& m);

// A setting from a SetP Appl message.
struct Setting {
  std::uint32_t section = 0;
  std::uint32_t ch = 0;
  std::uint32_t id = 0;
  std::uint32_t kind = 0;  // kInt, kFloat or kName
  std::int32_t i = 0;
  float f = 0.0f;
  std::string name;
};
[[nodiscard]] std::expected<Setting, std::string> parseSetting(const Message& m);

// ---- the status block ----

// Where things sit in a model's status block. Only these offsets are tied to a model; they were
// read from captures (QUANTUM_USB_PROTOCOL.md, "Status"), so a model without a layout is read
// for what its descriptors tell, not for its status.
struct StatusLayout {
  std::uint16_t productId = 0;
  std::size_t size = 0;  // the status body's length
  std::size_t inputMeterCount = 0;
  // Where each input's meter is, for a model whose meters leave gaps; empty: one after the other.
  std::vector<std::uint8_t> inputMeterPlaces;
  std::size_t outputMeterOffset = 0;
  std::size_t outputMeterCount = 0;
  struct Global {
    std::uint32_t id = 0;
    std::size_t offset = 0;
    bool isFloat = false;
  };
  std::vector<Global> globals;
  std::size_t firmwareOffset = 0;
  std::size_t firmwareLength = 0;
  std::size_t inputOffset = 0;  // packed blocks, one per input with preamp settings
  std::size_t inputStride = 0;
  std::size_t inputCount = 0;
  // A channel of the device, by its place in Device::captureChannels (to the computer) or
  // playbackChannels (from it); its name is the device's own.
  struct ChannelRef {
    bool capture = false;
    std::uint8_t index = 0;
  };
  // The mixes in the device's order: the first of the channel pair each one feeds. Elsewhere in
  // this table a mix is its place in this list.
  std::vector<ChannelRef> mixes;
  // Each mix's number on the wire (mprm's mix byte, the phones' and S/PDIF's source). A model
  // with fewer outputs leaves gaps in the numbers.
  std::vector<std::uint8_t> mixNumbers;
  // What the main encoder (global 4) can control: the values this model takes, in their order.
  struct Choice {
    std::int32_t value = 0;
    std::string label;
  };
  std::vector<Choice> mainEncoder;
  // The mixer's inputs in section 1's order, which is also the input meters' order: the
  // channel each one is. Only the order is kept here, not names or counts of the device's own.
  enum class Source : std::uint8_t { Analog, Digital, Computer };
  struct Input {
    ChannelRef channel;
    Source kind = Source::Analog;
    std::string defaultName;    // the name Universal Control gives it ("In  1": its spacing)
    std::uint8_t mixSource = 0;  // its number in the gain matrix (Gain::source), in another order
    bool fixedPair = false;      // always a stereo pair with its neighbour (no link setting)
  };
  std::vector<Input> inputs;
  // The mix Universal Control starts from: these inputs at 0 dB into these mixes (by number),
  // every other level at the fader's floor, masters at 0 dB, pairs panned apart, the rest
  // centred.
  struct DefaultSend {
    std::size_t input = 0;  // in `inputs`
    std::uint8_t mix = 0;
  };
  std::vector<DefaultSend> defaultSends;
  // The output meters, a left/right pair each, in the status's order: a mix's output (by number)
  // or the S/PDIF output (0 while it plays its own channels, not a mix).
  struct MeterPair {
    bool spdif = false;
    std::uint8_t mix = 0;  // kNoMix: a mix this model doesn't have
  };
  static constexpr std::uint8_t kNoMix = 0xff;
  std::vector<MeterPair> outputMeterPairs;
  // The mixer modes (global 14) in the order Universal Control lists them. The device doesn't
  // report its mode, but its output meters show it: those without audio read 0 in the bypass mode, and in a mode
  // with `silentMixes` those mixes' meters read 0 while the others play.
  struct MixerMode {
    std::int32_t value = 0;
    std::string label;
    bool bypass = false;
    std::vector<std::uint8_t> silentMixes;
  };
  std::vector<MixerMode> mixerModes;
  // Channels the device turns off above a sample rate (seen in Universal Control).
  struct RateLimit {
    unsigned aboveHz = 0;
    std::vector<ChannelRef> off;
  };
  std::vector<RateLimit> rateLimits;
  // Settings the device ignores while another one is on (seen in Universal Control, which greys
  // them out): global `setting` while global `when` isn't `whenOff`.
  struct SettingRule {
    std::uint32_t setting = 0;
    std::uint32_t when = 0;
    std::int32_t whenOff = 0;
    std::string why;
  };
  std::vector<SettingRule> settingRules;
};
[[nodiscard]] const StatusLayout* findLayout(std::uint16_t productId);
// Where the mix with this number is in layout.mixes, and the main encoder's choice with this
// value in layout.mainEncoder; -1 when the model has none.
[[nodiscard]] std::int32_t mixIndex(const StatusLayout& layout, std::int32_t number);
[[nodiscard]] std::int32_t mainEncoderIndex(const StatusLayout& layout, std::int32_t value);

struct InputState {
  float gain = 0.0f;  // dB
  float trim = 0.0f;  // dB
  bool phantom = false;
  bool hpf = false;
  bool pad = false;
  bool link = false;
  bool autoGain = false;
  std::uint8_t autoGainState = 0;  // 0 idle, 1 measuring, 3 done
  // Byte +8: a jack in the combo socket, so the preamp's gain is out of the path and the trim
  // works (Universal Control shows "Trim"; with an XLR, "Gain"). It follows the cable.
  bool trimInput = false;
};
struct GlobalValue {
  std::uint32_t id = 0;
  bool isFloat = false;
  std::int32_t i = 0;
  float f = 0.0f;
};
struct Status {
  std::vector<float> inputMeters;   // linear, 1.0 = full scale
  std::vector<float> outputMeters;  // the mixes' outputs; all 0 while the mixer is bypassed
  std::vector<GlobalValue> globals;
  std::string firmware;
  std::vector<InputState> inputs;
};
[[nodiscard]] std::expected<Status, std::string> parseStatus(std::span<const std::uint8_t> body, const StatusLayout& layout);
// The mixer modes (indexes into layout.mixerModes) the status's output meters fit, the likeliest
// first: bypass when at least half of the mixes every other mode feeds read exactly 0, then the
// modes whose silent mixes are all silent, the most specific first. A mix with every source off
// reads 0 too, and audio plays in bypass, so more than one can fit; none but bypass when all are 0.
[[nodiscard]] std::vector<std::size_t> mixerModesFromMeters(const StatusLayout& layout, const Status& status);

// A channel pair's name from its two channel names: "Main Left" + "Main Right" -> "Main",
// "Output 3" + "Output 4" -> "Output 3/4"; otherwise "a + b".
[[nodiscard]] std::string pairName(std::string_view left, std::string_view right);
// A channel's name ("" when the device has fewer).
[[nodiscard]] std::string channelName(const StatusLayout::ChannelRef& c, const std::vector<std::string>& capture,
                                      const std::vector<std::string>& playback);
// The mixes' names, in layout.mixes' order, from the device's channel names.
[[nodiscard]] std::vector<std::string> mixNames(const StatusLayout& layout, const std::vector<std::string>& capture,
                                                const std::vector<std::string>& playback);

// Names of the global settings by id (section 0), and of the input settings (section 1).
[[nodiscard]] std::string_view globalName(std::uint32_t id);
[[nodiscard]] std::string_view inputSettingName(std::uint32_t id);
// A global's value as text: a choice's label ("Analog + ADAT" for mixer mode 3), a level in
// dB, else the number. `mixNames` names layout.mixes (phones and S/PDIF sources are mixes);
// `layout` the mixes' numbers, the main encoder's choices and the mixer modes.
[[nodiscard]] std::string globalValueText(const GlobalValue& v, const std::vector<std::string>& mixNames,
                                          const StatusLayout& layout);

// ---- USB descriptors ----

struct Interface {
  int number = -1;
  int altSetting = 0;
  std::uint8_t interfaceClass = 0;
  std::uint8_t nameIndex = 0;   // iInterface
  std::uint8_t bulkIn = 0;      // endpoint address, 0 = none
  std::uint8_t bulkOut = 0;
  std::uint16_t bulkMaxPacket = 0;
};

// USB Audio Class 2 entities on the audio control interface.
struct ClockSource {
  std::uint8_t id = 0;
  bool internal = false;
  std::uint8_t nameIndex = 0;  // iClockSource
};
struct Terminal {
  std::uint8_t id = 0;
  std::uint16_t type = 0;      // 0x0101 USB streaming; others are the device's jacks
  bool input = false;          // an input terminal (sound comes in there)
  std::uint8_t channels = 0;
  std::uint8_t firstChannelName = 0;  // iChannelNames: the first channel's string; the others follow
};
struct AudioControl {
  int interfaceNumber = -1;
  std::vector<ClockSource> clocks;
  std::uint8_t clockSelector = 0;               // its id, 0 = none
  std::vector<std::uint8_t> clockSelectorInputs;  // clock source ids, selector value 1 = the first
  std::vector<Terminal> terminals;
};

struct Configuration {
  std::vector<Interface> interfaces;  // every altsetting
  AudioControl audio;
};
// `config` is a configuration descriptor with everything that follows it (wTotalLength bytes).
[[nodiscard]] std::expected<Configuration, std::string> parseConfiguration(std::span<const std::uint8_t> config);

// The control interface: vendor class (0xff), with a bulk IN and OUT endpoint in one altsetting.
[[nodiscard]] std::optional<Interface> findControlInterface(const Configuration& c);

// Where the channel names are: capture's on the input terminal of the device's jacks (sound
// that comes in and goes to the computer), playback's on the input terminal of the USB stream
// (sound from the computer, out through the jacks).
[[nodiscard]] std::optional<Terminal> captureTerminal(const AudioControl& a);
[[nodiscard]] std::optional<Terminal> playbackTerminal(const AudioControl& a);

// A string descriptor's text (UTF-16LE after the 2-byte header), as UTF-8.
[[nodiscard]] std::string stringDescriptorText(std::span<const std::uint8_t> descriptor);

}  // namespace tormix::quantum::usb
