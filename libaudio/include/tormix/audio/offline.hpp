#pragma once
// Rendering an instrument offline, faster than real time (docs/EXPORT_PLAN.md, step 3: the
// master). The instrument is played as on the tape: each message at its own sample (the block
// is split there), then on past the end until it has fallen silent (a release, a reverb).

#include <functional>
#include <span>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/midi_queue.hpp"

namespace tormix::audio {

struct TimedMessage {
  double time = 0;  // seconds from the start of the render
  ShortMessage msg;
};

// What plays: `send` takes a message for the next block; `process` adds `frames` stereo frames
// (interleaved) into its buffer. An Instrument loaded with offline = true is both:
//   {[&](ShortMessage m) { ... i.send(bytes) }, [&](float* o, int n) { i.process(o, 2, n, 0); }}
struct OfflinePlayer {
  std::function<void(const ShortMessage&)> send;
  std::function<void(float* out, int frames)> process;
};

// Stereo at `rate` from 0 to `to` (events sorted by time; those past `to` are left out), then up
// to `tail` seconds more until a tenth of a second stays below -80 dBFS. `stop` (may be null)
// is checked now and then: true ends it early (what was rendered so far is returned).
Sound renderOffline(const OfflinePlayer& player, std::span<const TimedMessage> events, unsigned rate, double to,
                    double tail = 10, const std::function<bool()>& stop = {});

// The same for a loaded Instrument (loaded with offline = true): channel messages only.
class Instrument;
Sound renderOffline(Instrument& instrument, std::span<const TimedMessage> events, unsigned rate, double to,
                    double tail = 10, const std::function<bool()>& stop = {});

// Adds `add` into `into` (both stereo at the same rate) times `gain`, from frame 0; `into` grows
// to hold it.
void mixInto(Sound& into, const Sound& add, float gain = 1.0f);

}  // namespace tormix::audio
