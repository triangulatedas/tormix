#pragma once
// A Scarlett as Tormix's device-independent mixer model (DeviceModel), and back. Pure.
//
// Channels (inputs): what the routing can send anywhere, as "input.1".. in device order:
// Analogue in 1-8 ("In 1"..), S/PDIF in 1-2 ("S/PDIF 1"..), ADAT in 1-8 ("ADAT 1"..),
// then the computer's playback channels ("Playback 1"..; kind Playback).
//
// Parameters:
//   route.<dest>.<n>       Enum, what feeds a destination; labels: "Off", then every source
//                          by name ("In 1", "Mix A", "Playback 3", ...). A channel is named
//                          exactly like its hardwareLabel. One source may feed any number of
//                          destinations; a mix can't feed a mixer input (enumBlocked says so,
//                          set() refuses it). <dest>: line, spdif, adat, mixer, usb; n 1-based.
//   mix.<m>.input.<N>.level  Fader: channel N's level in mix m ("a".."j", Mix A..J). The
//                          mixer mixes its 18 mixer inputs, not channels: this is the gain of
//                          the first mixer input channel N is routed to. Setting it for a
//                          channel that isn't in the mixer routes it to a free mixer input.
//   input.<N>.mixer        Toggle "In the mixer": routed to a mixer input. Off frees them.
//   output.<p>.volume      Volume (0 dB top): line out pair p (1 = line 1/2, "Monitor"; 4 =
//                          "Headphones 1" ...). Both lines get the value. Refused while the pair
//                          follows the monitor knob (it then shows the knob).
//   output.<p>.mute        Toggle.
//   output.<p>.knob        Toggle: the pair follows the front-panel monitor knob.
//   device.mute, .dim      Toggles: mute / dim the outputs that follow the knob.
//   device.monitorKnob     Volume, read-only: the front-panel monitor knob.
//   device.standalone      Toggle: keep routing without a computer (saved in the device).
//   device.clock.locked    Toggle, read-only: the sample clock is locked.
//
// Meters (MetersEvent ids, linear 0..1): "input.N" per channel that feeds something, and
// "route.<dest>.<n>" per destination: the level of whatever feeds it.

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/mixer/backend.hpp"
#include "tormix/scarlett2/protocol.hpp"

namespace tormix::scarlett2 {

// What the device reports (or the backend has read) at one moment. Empty vectors: not read.
struct DeviceState {
  std::vector<int> routing;  // source flat index per destination (decodeRouting)
  bool standalone = false;
  bool locked = false;
  // The clock's choices as the connection names them ("Internal", "S/PDIF", "ADAT") and the
  // one in use; none when the connection can't set the clock (direct USB: the driver of the
  // system's audio does).
  std::vector<std::string> clockSources;
  int clockSource = -1;
  // Monitor section and line outputs, per line out in device order.
  std::vector<int> lineVolume;  // dB, -127..0
  std::vector<bool> lineMute;
  std::vector<bool> lineKnob;   // follows the front-panel knob
  bool mute = false;
  bool dim = false;
  int knobDb = kLineOutMinDb;   // the front-panel monitor knob
  std::vector<std::vector<std::uint16_t>> mixes;  // gain per mixer input, per mix
};

[[nodiscard]] std::string deviceIdFor(std::string_view serial);  // "scarlett2-<serial>"

// "route.adat.3" for a destination flat index, and back (nullopt for other ids).
[[nodiscard]] std::string routeParamId(const Model& m, int destination);
[[nodiscard]] std::optional<int> routeDestination(const Model& m, std::string_view paramId);

// The channel number (1-based) of a source, if it is a channel (input or playback).
[[nodiscard]] std::optional<int> inputNumber(const Model& m, int source);
// The source flat index of channel N, or -1.
[[nodiscard]] int channelSource(const Model& m, int channel);
[[nodiscard]] int channelCount(const Model& m);
[[nodiscard]] int outputPairCount(const Model& m);
// "Monitor", "Line 3/4", "Headphones 1" for line out pair p (1-based).
[[nodiscard]] std::string outputPairName(const Model& m, int pair);

// The full model: device info, channels, mixes, parameters with their current values.
[[nodiscard]] DeviceModel makeDeviceModel(const Model& m, std::string_view serial, std::uint32_t firmware,
                                          const DeviceState& state);

// Every parameter's value for `state`, in a stable order (for diffing two reads).
[[nodiscard]] std::vector<std::pair<std::string, ParamValue>> stateValues(const Model& m, const DeviceState& state);

// Meter readings (GET_METER, in meter order) as MeterLevels: per channel and per destination.
[[nodiscard]] std::vector<MeterLevel> meterLevels(const Model& m, std::span<const int> routing,
                                                  std::span<const std::uint32_t> meters);

// A change asked for through set(): one of these is set.
struct Change {
  std::optional<std::pair<int, int>> route;  // destination, source (flat indexes)
  std::optional<bool> standalone;
  std::optional<float> clockSource;  // the parameter's value: a choice of DeviceState::clockSources
  struct Output {
    enum class What : std::uint8_t { Volume, Mute, Knob };
    int pair = 1;
    What what = What::Volume;
    int db = 0;       // Volume: -127..0
    bool on = false;  // Mute, Knob
  };
  std::optional<Output> output;
  std::optional<bool> monitorMute;
  std::optional<bool> monitorDim;
  struct Send {
    int mix = 0;
    int channel = 1;
    double db = kMixMinDb;  // at or below kMixMinDb: off
  };
  std::optional<Send> send;
  struct InMixer {
    int channel = 1;
    bool on = false;
  };
  std::optional<InMixer> inMixer;
};
// Validates a set(paramId, value) and turns it into a Change; errors are readable.
[[nodiscard]] std::expected<Change, std::string> changeFor(const Model& m, std::string_view paramId,
                                                           const ParamValue& value);

// What to send for a batch of changes, on top of `state` (with a fresh routing).
struct Plan {
  std::optional<std::vector<int>> routing;  // the whole routing, when it changes
  std::vector<std::pair<int, std::vector<std::uint16_t>>> mixes;  // mix, all its gains
  struct Config {
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t value = 0;
    std::uint32_t activate = 0;
  };
  std::vector<Config> configs;  // in order
  std::optional<bool> standalone;
  std::optional<int> clockSource;   // index into DeviceState::clockSources
  bool save = false;                // settings changed: keep them over power-off (later)
  std::vector<std::string> errors;  // changes that can't be made, readable
};
[[nodiscard]] Plan planChanges(const Model& m, const DeviceState& state, std::span<const Change> changes);

}  // namespace tormix::scarlett2
