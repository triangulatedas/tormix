#pragma once
// The monotonic clock as plain numbers, for timestamps that are compared and subtracted.

#include <chrono>
#include <cstdint>

namespace tormix::platform {

// Seconds on the steady clock (its origin is arbitrary: only differences mean anything).
[[nodiscard]] inline double steadySeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// The same in nanoseconds.
[[nodiscard]] inline std::int64_t steadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace tormix::platform
