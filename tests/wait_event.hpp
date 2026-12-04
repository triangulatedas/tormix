#pragma once
// Waiting for a backend's events in tests that run one for real (its own thread).

#include <chrono>
#include <functional>
#include <optional>
#include <thread>
#include <variant>
#include <vector>

#include "tormix/mixer/backend.hpp"

namespace tormix::test {

// Polls the backend until an event of type E that `match` takes arrives, or `timeout`. Events
// that don't match stay in `seen` for later calls; the one returned is taken out.
template <class E>
std::optional<E> waitEvent(IMixerBackend& b, std::vector<BackendEvent>& seen, const std::function<bool(const E&)>& match,
                           std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  const auto until = std::chrono::steady_clock::now() + timeout;
  while (true) {
    for (auto it = seen.begin(); it != seen.end(); ++it)
      if (const auto* e = std::get_if<E>(&*it); e && match(*e)) {
        E found = *e;
        seen.erase(it);
        return found;
      }
    if (std::chrono::steady_clock::now() >= until) return std::nullopt;
    b.poll(seen);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

template <class E>
std::optional<E> waitEvent(IMixerBackend& b, std::vector<BackendEvent>& seen,
                           std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  return waitEvent<E>(b, seen, [](const E&) { return true; }, timeout);
}

}  // namespace tormix::test
