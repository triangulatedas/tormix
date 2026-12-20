#pragma once
// A stream through PipeWire's JACK side (Linux, inside libaudio only), for Output.
//
// RtAudio's JACK stream stops processing the moment the graph's block changes size, and
// PipeWire changes it whenever a program asks for a smaller one (or the last one asking goes):
// Tormix fell silent. This one takes whatever block comes, up to PipeWire's limit.

#include <atomic>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include <jack/jack.h>

#include "rt_devices.hpp"

namespace tormix::audio::rt {

class JackStream {
 public:
  // One block, interleaved: `in` (nullptr without inputs) and `out` (zeroed), `frames` each.
  using Process = void (*)(const float* in, float* out, unsigned frames, void* user);

  JackStream() = default;
  JackStream(const JackStream&) = delete;
  JackStream& operator=(const JackStream&) = delete;
  ~JackStream() { close(); }

  // Plays `outputs` channels to the card's playback ports and records `inputs` from its capture
  // ports. `frames`: the block Tormix asks PipeWire for (the graph takes the smallest asked).
  // `device`: its name as devices() gives it. Every stream has two more inputs for Tormix's
  // output in PipeWire (computer_sound.hpp), connected while that is there for this device and
  // handed to `process` as detail::computerBlock (computer_block.hpp).
  std::expected<void, std::string> open(const std::string& device, const JackCard& card, int outputs, int inputs, unsigned frames,
                                        Process process, void* user);
  void close();
  // Tormix's output has come for that device: the open stream on it connects to it.
  static void connectComputer(const std::string& device);

  // Running, and the server still there.
  [[nodiscard]] bool running() const { return client_ && !gone_.load(std::memory_order_acquire); }
  [[nodiscard]] unsigned rate() const { return rate_; }
  // The block the graph runs at now.
  [[nodiscard]] unsigned frames() const { return frames_.load(std::memory_order_relaxed); }
  // Blocks PipeWire said came late, since it opened.
  [[nodiscard]] std::uint64_t xruns() const { return xruns_.load(std::memory_order_relaxed); }

 private:
  static int onProcess(jack_nframes_t n, void* self);
  static int onBlock(jack_nframes_t n, void* self);
  static int onXrun(void* self);
  static void onShutdown(void* self);
  void connectComputerHere();
  void linkDevice();

  jack_client_t* client_ = nullptr;
  std::string device_;
  JackCard card_;
  Relinker relinker_;
  std::vector<jack_port_t*> outs_, ins_, computer_;
  std::vector<float> outBuf_, inBuf_, computerBuf_;  // interleaved, for the largest block PipeWire runs
  unsigned capacity_ = 0;
  unsigned rate_ = 0;
  Process process_ = nullptr;
  void* user_ = nullptr;
  std::atomic<unsigned> frames_{0};
  std::atomic<std::uint64_t> xruns_{0};
  std::atomic<bool> gone_{false};
  std::atomic<bool> computerOn_{false};  // its computer inputs connected
  bool wantComputer_ = false;            // to connect when Tormix's output's monitor ports come (streamsMutex)
};

}  // namespace tormix::audio::rt
