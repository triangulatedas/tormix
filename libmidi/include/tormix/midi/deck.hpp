#pragma once
// The recorder's tape machine: the Tape (tape.hpp) on a thread of its own, fed by the
// engine's track tap and playing through the engine. The thread wakes every millisecond, so
// playback timing doesn't depend on the screen's frame rate.
//
// Locks: the engine calls the tap with its own lock let go, and the tap takes the deck's (mutex_).
// The deck calls the engine without mutex_; only sendMutex_ is held then, which the tap never takes.

#include <atomic>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

#include "tormix/midi/engine.hpp"
#include "tormix/midi/midi_clock.hpp"
#include "tormix/midi/tape.hpp"

namespace tormix::midi {

class Deck {
 public:
  explicit Deck(Engine& engine);
  ~Deck();
  Deck(const Deck&) = delete;
  Deck& operator=(const Deck&) = delete;

  // MIDI clock out (midi_clock.hpp) to these outputs while the tape runs; none = no clock.
  void setClockOutputs(std::vector<PortRef> outputs);

  // Seconds on the clock the tape runs by.
  static double now();
  // Runs `f(tape, now, out)` with the tape locked, then plays what it put in `out` (note-offs
  // when stopping, and so on). Returns what `f` returns.
  template <class F>
  auto edit(F&& f) {
    std::lock_guard order(sendMutex_);
    std::vector<TapeOut> out;
    if constexpr (std::is_void_v<decltype(f(tape_, 0.0, out))>) {
      {
        std::lock_guard lock(mutex_);
        f(tape_, now(), out);
      }
      send(out);
    } else {
      std::unique_lock lock(mutex_);
      auto r = f(tape_, now(), out);
      lock.unlock();
      send(out);
      return r;
    }
  }

 private:
  void run(std::stop_token stop);
  void send(const std::vector<TapeOut>& out);
  Engine& engine_;
  std::mutex sendMutex_;  // taken before mutex_, kept until what came out is sent: it goes out in order
  std::mutex mutex_;
  Tape tape_;
  std::mutex clockMutex_;  // the outputs; never held while taking mutex_
  std::vector<PortRef> clockOutputs_;
  MidiClock clock_;  // the deck thread's
  MidiClick click_;  // the deck thread's
  bool previewing_ = false;
  double previewStart_ = 0;
  std::jthread thread_;  // last: stopped and joined before the rest goes
};

}  // namespace tormix::midi
