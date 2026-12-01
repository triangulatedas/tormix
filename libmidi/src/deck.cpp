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

void Deck::run() {
  std::vector<TapeOut> out;
  while (!stop_) {
    out.clear();
    {
      std::lock_guard lock(mutex_);
      tape_.advance(now(), out);
    }
    send(out);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void Deck::send(const std::vector<TapeOut>& out) {
  for (const auto& o : out) engine_.playOnTrack(o.track, o.msg);
}

}  // namespace tormix::midi
