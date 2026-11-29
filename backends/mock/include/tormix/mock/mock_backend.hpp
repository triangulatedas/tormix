#pragma once
// In-memory backend: an 8-input device with a main mix and two aux mixes.
// Every set() is confirmed immediately. Used for UI/controller work and tests.

#include <memory>

#include "tormix/mixer/backend.hpp"

namespace tormix::mock {

[[nodiscard]] DeviceModel makeMockModel();
[[nodiscard]] std::unique_ptr<IMixerBackend> createMockBackend(BackendOptions options = {});

}  // namespace tormix::mock
