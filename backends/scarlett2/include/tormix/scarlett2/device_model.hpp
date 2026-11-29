#pragma once
// A Scarlett as Tormix's device-independent mixer model (DeviceModel), and back. Pure.
//
// Channels (inputs): its physical inputs, "input.1".. in device order: Analogue in 1-8
// ("In 1"..), S/PDIF in 1-2 ("S/PDIF 1"..), ADAT in 1-8 ("ADAT 1"..).
//
// Parameters:
//   route.<dest>.<n>     Enum, what feeds a destination; labels: "Off", then every source
//                        by name ("In 1", "Mix A", "Playback 3", ...). A physical input is
//                        named exactly like its channel's hardwareLabel. One source may feed
//                        any number of destinations; a mix can't feed a mixer input
//                        (enumBlocked says so, set() refuses it).
//                        <dest>: line (line outs), spdif, adat, mixer (mixer inputs),
//                        usb (recording channels to the computer). n is 1-based.
//   device.standalone    Toggle: keep routing without a computer (saved in the device).
//   device.clock.locked  Toggle, read-only: the sample clock is locked.
//
// Meters (MetersEvent ids, linear 0..1): "input.N" per input that feeds something, and
// "route.<dest>.<n>" per destination: the level of whatever feeds it.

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

// What the device reports (or the backend has read) at one moment.
struct DeviceState {
  std::vector<int> routing;  // source flat index per destination (decodeRouting)
  bool standalone = false;
  bool locked = false;
};

[[nodiscard]] std::string deviceIdFor(std::string_view serial);  // "scarlett2-<serial>"

// "route.adat.3" for a destination flat index, and back (nullopt for other ids).
[[nodiscard]] std::string routeParamId(const Model& m, int destination);
[[nodiscard]] std::optional<int> routeDestination(const Model& m, std::string_view paramId);

// The input channel number (1-based) of a source, if it is a physical input.
[[nodiscard]] std::optional<int> inputNumber(const Model& m, int source);

// The full model: device info, input channels, parameters with their current values.
[[nodiscard]] DeviceModel makeDeviceModel(const Model& m, std::string_view serial, std::uint32_t firmware,
                                          const DeviceState& state);

// Every parameter's value for `state`, in a stable order (for diffing two reads).
[[nodiscard]] std::vector<std::pair<std::string, ParamValue>> stateValues(const Model& m, const DeviceState& state);

// Meter readings (GET_METER, in meter order) as MeterLevels: per input and per destination.
[[nodiscard]] std::vector<MeterLevel> meterLevels(const Model& m, std::span<const int> routing,
                                                  std::span<const std::uint32_t> meters);

// A change asked for through set(): what to send.
struct Change {
  std::optional<std::pair<int, int>> route;  // destination, source (flat indexes)
  std::optional<bool> standalone;
};
// Validates a set(paramId, value) and turns it into a Change; errors are readable.
[[nodiscard]] std::expected<Change, std::string> changeFor(const Model& m, std::string_view paramId,
                                                           const ParamValue& value);

}  // namespace tormix::scarlett2
