#pragma once
// Any audio interface as a Tormix device (docs/AUDIO_DEVICES_PLAN.md): the "system" backend.
//
// One backend per device, named in BackendOptions::device (as audio::SystemDevice::name).
// Its channels are the device's inputs, by the names the driver gives them, then one
// "playback" channel per output: what Tormix plays there (software instruments, the tape).
// Tormix's software mixer (audio::SoftMixer) mixes them into the output pairs: Main on
// outputs 1/2, an aux mix on every further pair. The driver's own controls (volume, mute)
// are offered where it has them. What the device can't store itself (names, the mix,
// scenes) is kept in BackendOptions::stateDir.
//
// Its I/O thread: finds the device (and keeps looking when it goes), meters about 20 times a
// second, checks the latency and the driver's controls every second, and plays the mixer
// on a stream of its own unless the software instruments' stream hosts it.

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tormix/mixer/backend.hpp"

namespace tormix::system {

[[nodiscard]] std::unique_ptr<IMixerBackend> createSystemBackend(BackendOptions options);

// The model of a device as Tormix first shows it (exposed for tests).
struct DeviceShape {
  std::string name, shortName, uid;
  std::vector<std::string> inputNames, outputNames;
};
[[nodiscard]] DeviceModel makeSystemModel(const DeviceShape& device);
// A backend's id ("system-roland-integra-7-48khz") from the device's name.
[[nodiscard]] std::string systemDeviceId(const std::string& name);
// The mixer's linear gains for a model: per mix and channel, left and right; per mix its own.
struct Gains {
  std::vector<std::vector<std::pair<float, float>>> channel;  // [mix][channel]
  std::vector<float> mix;
  bool mixing = true;
};
[[nodiscard]] Gains gainsOf(const DeviceModel& m, int inputs);

}  // namespace tormix::system
