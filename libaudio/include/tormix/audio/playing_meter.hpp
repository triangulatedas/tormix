#pragma once
// What an audio device plays: Tormix and every other program together, metered. Linux only:
// PipeWire keeps a copy of everything an output plays (its "monitor" ports), and Tormix reads
// that. Elsewhere other programs' sound joins Tormix's in the driver, out of Tormix's sight,
// and open() says no.

#include <memory>
#include <string_view>

namespace tormix::audio {

class PlayingMeter {
 public:
  PlayingMeter();
  ~PlayingMeter();
  PlayingMeter(const PlayingMeter&) = delete;
  PlayingMeter& operator=(const PlayingMeter&) = delete;

  // The device of that name (as systemDevices() names it); false where it can't be metered.
  // `frames`: Tormix's block, asked of PipeWire (so the meter never holds the graph at more).
  bool open(std::string_view device, unsigned frames);
  void close();
  [[nodiscard]] bool isOpen() const;
  // Its channels (2 for a stereo output), 0 when closed.
  [[nodiscard]] int channels() const;
  // A channel's highest level (linear) since the last take.
  float takePeak(int channel);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace tormix::audio
