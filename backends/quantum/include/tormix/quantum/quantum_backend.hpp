#pragma once
// PreSonus/Fender Quantum backend: talks UCNET to ucdaemon (Universal Control's
// background service), which owns the USB connection to the interface.

#include <chrono>
#include <memory>

#include "tormix/mixer/backend.hpp"

namespace tormix::quantum {

// `announcementWait`: how long it listens for ucdaemon's announcement when ucdaemon isn't where it
// was (tests shorten it).
[[nodiscard]] std::unique_ptr<IMixerBackend> createQuantumBackend(BackendOptions options,
                                                                std::chrono::milliseconds announcementWait = std::chrono::seconds(4));

}  // namespace tormix::quantum
