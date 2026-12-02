#include "tormix/audio/offline.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "tormix/audio/instrument.hpp"

namespace tormix::audio {

Sound renderOffline(const OfflinePlayer& player, std::span<const TimedMessage> events, unsigned rate, double to, double tail,
                    const std::function<bool()>& stop) {
  Sound s;
  s.channels = 2;
  s.rate = rate;
  const auto frameOf = [rate](double t) { return static_cast<std::size_t>(std::max(0.0, std::round(t * rate))); };
  const std::size_t end = frameOf(to);
  s.samples.assign(end * 2, 0.0f);
  constexpr std::size_t kBlock = 512;
  std::size_t pos = 0, next = 0, checked = 0;
  auto halted = [&] {
    if (!stop || pos - checked < static_cast<std::size_t>(rate)) return false;  // about once a second of sound
    checked = pos;
    return stop();
  };
  while (pos < end) {
    // The messages due now go into the next block; it runs up to the next message (or a block).
    while (next < events.size() && frameOf(events[next].time) <= pos) {
      if (events[next].time <= to) player.send(events[next].msg);
      ++next;
    }
    std::size_t until = std::min(end, pos + kBlock);
    if (next < events.size()) until = std::min(until, std::max(pos + 1, frameOf(events[next].time)));
    player.process(s.samples.data() + pos * 2, static_cast<int>(until - pos));
    pos = until;
    if (halted()) return s;
  }
  // What is due at the very end (the last notes' releases) goes into the tail's first block.
  for (; next < events.size() && events[next].time <= to; ++next) player.send(events[next].msg);
  // The tail: on in tenths of a second until one is silent.
  const auto step = std::max<std::size_t>(1, rate / 10);
  const std::size_t limit = end + frameOf(std::max(0.0, tail));
  while (pos < limit) {
    const std::size_t n = std::min(step, limit - pos);
    s.samples.resize((pos + n) * 2, 0.0f);
    player.process(s.samples.data() + pos * 2, static_cast<int>(n));
    float peak = 0;
    for (std::size_t i = pos * 2; i < (pos + n) * 2; ++i) peak = std::max(peak, std::fabs(s.samples[i]));
    pos += n;
    if (peak < 1e-4f) break;
  }
  return s;
}

Sound renderOffline(Instrument& instrument, std::span<const TimedMessage> events, unsigned rate, double to, double tail,
                    const std::function<bool()>& stop) {
  const OfflinePlayer player{
      [&](const ShortMessage& m) {
        const std::array<std::uint8_t, 3> bytes{m.status, m.data1, m.data2};
        const std::size_t n = (m.status & 0xF0) == 0xC0 || (m.status & 0xF0) == 0xD0 ? 2 : 3;
        instrument.send(std::span(bytes.data(), n));
      },
      [&](float* out, int frames) { instrument.process(out, 2, frames, 0); }};
  return renderOffline(player, events, rate, to, tail, stop);
}

void mixInto(Sound& into, const Sound& add, float gain) {
  if (into.samples.size() < add.samples.size()) into.samples.resize(add.samples.size(), 0.0f);
  for (std::size_t i = 0; i < add.samples.size(); ++i) into.samples[i] += add.samples[i] * gain;
}

}  // namespace tormix::audio
