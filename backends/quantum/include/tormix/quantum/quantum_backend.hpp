#pragma once
// PreSonus/Fender Quantum backend: talks UCNET to ucdaemon (Universal Control's
// background service), which owns the USB connection to the interface.

#include <memory>

#include "tormix/mixer/backend.hpp"

namespace tormix::quantum {

[[nodiscard]] std::unique_ptr<IMixerBackend> createQuantumBackend(BackendOptions options);

}  // namespace tormix::quantum
