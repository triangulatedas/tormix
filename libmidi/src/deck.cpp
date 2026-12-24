#include "tormix/midi/deck.hpp"
#include "tormix/platform/clock.hpp"

#include <chrono>

namespace tormix::midi {

double Deck::now() { return platform::steadySeconds(); }

Deck::Deck(Engine& engine) : engine_(engine) {
  engine_.setTrackTap([this](const std::string& track, const Message& m) {
    std::lock_guard lock(mutex_);
    tape_.input(track, m, now());
  });
  thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

Deck::~Deck() {
  engine_.setTrackTap({});
  thread_.request_stop();
  thread_.join();
  std::vector<TapeOut> out;  // let go of what the tape was playing
  {
    std::lock_guard lock(mutex_);
    tape_.pause(now(), out);
  }
  send(out);
}

void Deck::setClockOutputs(std::vector<PortRef> outputs) {
  std::lock_guard lock(clockMutex_);
  clockOutputs_ = std::move(outputs);
}

void Deck::run(std::stop_token stop) {
  std::vector<TapeOut> out;
  std::vector<Message> clock;
  std::vector<PortRef> to;
  while (!stop.stop_requested()) {
    out.clear();
    clock.clear();
    std::unique_lock order(sendMutex_);
    {
      std::lock_guard lock(mutex_);
      const double t = now();
      tape_.advance(t, out);
      const auto& tempo = tape_.tempo();
      clock_.update(tape_.playing(), tape_.position(t), tempo, clock);
      // The MIDI click: with the tape, or on its own clock while listening (the tape stopped).
      const bool preview = tape_.clickPreview() && !tape_.playing();
      if (preview && !previewing_) previewStart_ = t;
      previewing_ = preview;
      click_.update((tempo.click && tape_.playing()) || preview, preview ? t - previewStart_ : tape_.position(t), t,
                    tempo, out, preview ? 0.0 : tape_.startPosition());
    }
    send(out);
    order.unlock();
    if (!clock.empty()) {
      {
        std::lock_guard lock(clockMutex_);
        to = clockOutputs_;
      }
      for (const auto& m : clock)
        for (const auto& port : to) engine_.sendTo(port, m);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void Deck::send(const std::vector<TapeOut>& out) {
  for (const auto& o : out) engine_.playOnTrack(o.track, o.msg);
}

}  // namespace tormix::midi
