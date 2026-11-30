#pragma once
// MIDI from the MIDI thread to the audio thread (and parameter changes between the audio
// thread and the main thread): a fixed-size ring, one writer, one reader, no locks, no
// allocation (realtime-safe on both sides). Tested.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace tormix::audio {

struct ShortMessage {
  std::uint8_t status = 0, data1 = 0, data2 = 0;
};

template <class T, std::size_t N>  // N: a power of two
class Ring {
  static_assert(N >= 2 && (N & (N - 1)) == 0);

 public:
  // The writer's side. False when full (the message is dropped).
  bool push(const T& m) {
    const auto w = write_.load(std::memory_order_relaxed);
    if (w - read_.load(std::memory_order_acquire) >= N) return false;
    items_[w & (N - 1)] = m;
    write_.store(w + 1, std::memory_order_release);
    return true;
  }
  // The reader's side. False when empty.
  bool pop(T& m) {
    const auto r = read_.load(std::memory_order_relaxed);
    if (r == write_.load(std::memory_order_acquire)) return false;
    m = items_[r & (N - 1)];
    read_.store(r + 1, std::memory_order_release);
    return true;
  }

 private:
  std::array<T, N> items_{};
  alignas(64) std::atomic<std::size_t> write_{0};
  alignas(64) std::atomic<std::size_t> read_{0};
};

template <std::size_t N>
using MidiQueue = Ring<ShortMessage, N>;

}  // namespace tormix::audio
