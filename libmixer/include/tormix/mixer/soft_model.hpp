#pragma once
// For backends that keep the device model themselves (mock, system): building it, set()'s
// checks, what a linked pair does, and scenes kept as snapshots. One copy, so they agree.

#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/mixer/backend.hpp"
#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/types.hpp"

namespace tormix {

void addParam(DeviceModel& m, const std::string& id, ParamKind kind, ParamValue value, double min = 0, double max = 1,
              std::string units = {}, Curve curve = Curve::Linear, std::string label = {}, std::string group = {},
              bool readOnly = false);

// "mix.X.input.N.rest" / "input.N.rest" -> (prefix, N, rest)
struct InputParam {
  std::string prefix;
  int channel = 0;
  std::string rest;
};
[[nodiscard]] std::optional<InputParam> splitInputParam(std::string_view id);

// set()'s checks: the device and parameter exist, it isn't read-only, the value is of its
// kind. Returns the value to keep (a number clamped to 0..1).
[[nodiscard]] std::expected<ParamValue, Error> checkSet(const DeviceModel& m, std::string_view deviceId,
                                                        std::string_view paramId, ParamValue value);

// What else changes when `paramId` is set to `value`, as on the Quantum, in order:
// (un)linking an input links its neighbour too and pans the pair apart (unlinked: centred);
// with no neighbour of the same kind the link stays off. A linked pair's other channel
// follows every other setting except pan, name and colour. `linked` tells the caller to
// refreshStereoPairs() afterwards.
struct PairedChanges {
  std::vector<std::pair<std::string, ParamValue>> writes;
  bool linked = false;  // a link changed
};
[[nodiscard]] PairedChanges pairedChanges(const DeviceModel& m, std::string_view paramId, const ParamValue& value);

// Writes one value of the model, and tells about it.
using PutParam = std::function<void(const std::string& id, const ParamValue& value)>;

// A checked value (checkSet) set, with all that follows from it: the pair's other channel or
// link (pairedChanges), the channels' stereo partners and labels.
void setWithPair(DeviceModel& m, std::string_view paramId, const ParamValue& value, const PutParam& put);

// Scenes as snapshots of parameters, by name.
using Scenes = std::map<std::string, std::map<std::string, ParamValue>>;
[[nodiscard]] ScenesEvent scenesEvent(const std::string& deviceId, const Scenes& scenes);

// IMixerBackend's scene calls on such snapshots, their events into `events`. `keeps`: whether a
// scene holds that parameter.
namespace scenes {
void store(Scenes& all, std::string_view name, const DeviceModel& m, const std::function<bool(const Param&)>& keeps,
           EventQueue<BackendEvent>& events);
std::expected<void, Error> recall(const Scenes& all, std::string_view name, DeviceModel& m, const PutParam& put,
                                  EventQueue<BackendEvent>& events);
std::expected<void, Error> remove(Scenes& all, std::string_view name, const DeviceModel& m,
                                  EventQueue<BackendEvent>& events);
}  // namespace scenes

}  // namespace tormix
