#pragma once
// Tormix's software mixer for an interface without one of its own (docs/INTERFACES.md,
// "The software mixer"): the device's inputs and what Tormix plays (its "playback" channels, one per
// output) mixed into the device's output pairs, like a hardware mixer would.
//
// Strips (channels) are numbered 0..inputs-1 for the device's inputs, then inputs..inputs+
// outputs-1 for the playback channels. Mix k plays on outputs 2k and 2k+1 (mix 0 = outputs
// 1/2, the main mix).
//
// Threads: one control thread sets gains (any thread, but one at a time); process() runs on
// whichever audio stream hosts the mixer: the software instruments' stream when they play on
// this device (the Rack), else a stream of the device's own. Gains move smoothly over a block.

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio {

class SoftMixer {
 public:
  SoftMixer(int inputs, int outputs);

  [[nodiscard]] int inputs() const { return inputs_; }
  [[nodiscard]] int outputs() const { return outputs_; }
  [[nodiscard]] int channels() const { return inputs_ + outputs_; }
  [[nodiscard]] int mixes() const { return mixes_; }

  // Control. Linear gains, left and right side of the mix.
  void setGain(int mix, int channel, float left, float right);
  void setMixGain(int mix, float gain);
  // Off: no mixing; what Tormix plays goes straight to the outputs of the same number (as
  // without a mixer), and the inputs are only metered (and recorded).
  void setMixing(bool on) { mixing_.store(on, std::memory_order_relaxed); }
  [[nodiscard]] bool mixing() const { return mixing_.load(std::memory_order_relaxed); }
  // Off: the inputs aren't heard through Tormix (the latency is too high for that).
  void setMonitorInputs(bool on) { monitor_.store(on, std::memory_order_relaxed); }
  [[nodiscard]] bool monitorInputs() const { return monitor_.load(std::memory_order_relaxed); }

  // Audio thread. `in`: the device's inputs (`inChannels` interleaved; null when the stream
  // has none); `play`: what Tormix plays (`outChannels` interleaved; null = silence); `out`:
  // the device's outputs, written (not added to). False when another stream is inside it at
  // the moment (a host changing over): the caller then plays `play` as it is.
  bool process(const float* in, int inChannels, const float* play, float* out, int outChannels, int frames);

  // Peak levels (linear) since the last take: a strip's (pre-fader, after trim is not
  // applied) and a mix's outputs (side 0 = left, 1 = right).
  float takeChannelPeak(int channel);
  float takeMixPeak(int mix, int side);
  // The block size and rate of the stream that hosts it (0 = none yet).
  [[nodiscard]] int blockFrames() const { return frames_.load(std::memory_order_relaxed); }

  // Who hosts it: the software instruments' stream (true), or a stream of its own.
  std::atomic<bool> hostedByRack{false};

 private:
  [[nodiscard]] std::size_t at(int mix, int channel, int side) const {
    return (static_cast<std::size_t>(mix) * static_cast<std::size_t>(channels()) + static_cast<std::size_t>(channel)) * 2 +
           static_cast<std::size_t>(side);
  }
  int inputs_, outputs_, mixes_;
  std::vector<std::atomic<float>> target_;   // mix x channel x side
  std::vector<float> current_;               // audio thread
  std::vector<std::atomic<float>> mixTarget_;
  std::vector<float> mixCurrent_;
  std::vector<std::atomic<float>> channelPeak_, mixPeak_;
  std::vector<float> scratch_;               // one mix, interleaved stereo, audio thread
  std::vector<float> playWithComputer_;      // what Tormix plays and the computer's sound, audio thread
  std::atomic<bool> mixing_{true}, monitor_{true}, busy_{false};
  std::atomic<int> frames_{0};
};

// The mixers by device, for the stream that plays on that device to find (the Rack).
namespace mixers {
void attach(const std::string& device, std::shared_ptr<SoftMixer> mixer, bool isDefaultOutput);
void detach(const std::string& device);
[[nodiscard]] std::shared_ptr<SoftMixer> find(std::string_view device);
// Is there a mixing mixer on the device Output::open() would pick for this setting ("" =
// the system output, or a name or part of one)? Its stream then needs the inputs.
[[nodiscard]] bool wantsInputs(std::string_view setting);
// Changes each time a mixer comes or goes.
[[nodiscard]] unsigned generation();

// Settings > Audio: above this latency (key to sound, ms) software instruments and the
// mixers' inputs stop, unless the user lets that device play anyway. 0 = no limit.
void setLatencyLimit(double ms);
[[nodiscard]] double latencyLimit();
void setPlayAnyway(std::vector<std::string> devices);
[[nodiscard]] bool playAnyway(std::string_view device);
// The buffer the user chose, for a mixer's own stream.
void setBufferFrames(unsigned frames);
[[nodiscard]] unsigned bufferFrames();
}  // namespace mixers

}  // namespace tormix::audio
