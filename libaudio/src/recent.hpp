#pragma once
// A slow look at the system (PipeWire's graph, the JACK side's devices), kept for a moment:
// asks that come together (the system backend's check every second, a device list) take one
// look between them instead of a connection each. Inside libaudio only.

#include <chrono>
#include <mutex>
#include <optional>

namespace tormix::audio {

// How long a look is kept: shorter than the system backend's check (a second), so each check
// sees the system anew, and long enough that the asks within one share a look.
inline constexpr std::chrono::milliseconds kKeepLook{500};

template <class T>
class Recent {
 public:
  explicit Recent(std::chrono::milliseconds keep) : keep_(keep) {}

  // The last look, or a new one from `look` when that is older than `keep`. Callers in the
  // meantime wait for it, and take it.
  template <class Look>
  T get(Look&& look) {
    std::scoped_lock lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (!value_ || now - at_ >= keep_) {
      value_ = look();
      at_ = now;
    }
    return *value_;
  }

 private:
  const std::chrono::milliseconds keep_;
  std::mutex mutex_;
  std::optional<T> value_;
  std::chrono::steady_clock::time_point at_{};
};

}  // namespace tormix::audio
