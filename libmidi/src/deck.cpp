#include "tormix/midi/deck.hpp"

#include <chrono>

namespace tormix::midi {

double Deck::now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

Deck::Deck(Engine& engine) : engine_(engine) {
  engine_.setTrackTap([this](const std::string& track, const Message& m) {
    std::lock_guard lock(mutex_);
    tape_.input(track, m, now());
  });
  thread_ = std::thread([this] { run(); });
}

Deck::~Deck() {
  engine_.setTrackTap({});
  stop_ = true;
  if (thread_.joinable()) thread_.join();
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

void Deck::run() {
  std::vector<TapeOut> out;
  std::vector<Message> clock;
  std::vector<PortRef> to;
  while (!stop_) {
    out.clear();
    clock.clear();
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
                    tempo, out);
    }
    send(out);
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
