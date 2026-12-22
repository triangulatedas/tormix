#pragma once
// PreSonus/Fender Quantum backend: talks UCNET to ucdaemon (Universal Control's
// background service), which owns the USB connection to the interface.

#include <chrono>
#include <functional>
#include <memory>
#include <string>

#include "tormix/mixer/backend.hpp"

namespace tormix::quantum {

// `announcementWait`: how long it listens for ucdaemon's announcement when ucdaemon isn't where it
// was (tests shorten it).
// `devicePresent`: whether the system has an audio device of that name now, which tells a Quantum
// that is switched off from one that is on; empty: audio::systemDevicePresent. Tests answer it
// themselves, as the machine they run on needn't have a Quantum.
[[nodiscard]] std::unique_ptr<IMixerBackend> createQuantumBackend(BackendOptions options,
                                                                std::chrono::milliseconds announcementWait = std::chrono::seconds(4),
                                                                std::function<bool(const std::string&)> devicePresent = {});

}  // namespace tormix::quantum
