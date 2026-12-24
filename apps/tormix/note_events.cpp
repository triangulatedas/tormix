#include "note_events.hpp"

#include <algorithm>
#include <cmath>

namespace tormix::desktop {

std::vector<midi::TapeEvent> noteEvents(const std::vector<audio::FoundNote>& notes, int channel, bool bend, double length) {
  using midi::Message;
  std::vector<midi::TapeEvent> out;
  int wheel = 0;
  double last = 0;
  auto turn = [&](double time, double keys) {
    const int to = std::clamp(static_cast<int>(std::lround(keys / kBendKeys * 8192)), -8192, 8191);
    if (to != wheel) out.push_back({time, Message::pitchBend(channel, to)});
    wheel = to;
  };
  for (const auto& n : notes) {
    // Events at one time play in this order: the bend first, so the note starts at its pitch.
    if (bend) turn(n.start, n.bend.empty() ? 0.0 : n.bend.front().keys);
    out.push_back({n.start, Message::noteOn(channel, n.key, n.velocity)});
    if (bend)
      for (const auto& b : n.bend) turn(std::clamp(b.time, n.start, n.end), b.keys);
    out.push_back({n.end, Message::noteOff(channel, n.key)});
    last = std::max(last, n.end);
  }
  // Once the last note has rung out, but within the take: a tape plays nothing from its end on.
  constexpr double kRingOut = 0.5, kBeforeEnd = 0.005;
  if (bend) turn(std::clamp(last + kRingOut, 0.0, std::max(0.0, length - kBeforeEnd)), 0);
  std::ranges::stable_sort(out, {}, &midi::TapeEvent::time);
  return out;
}

}  // namespace tormix::desktop
