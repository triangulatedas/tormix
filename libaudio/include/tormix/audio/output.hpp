#pragma once
// The audio interface's output stream: software instruments play into it (docs/VST3_PLAN.md).
//
// Tormix opens the interface at the rate it already runs at (never changes it: the Quantum's
// rate is the user's, set in Universal Control or by Cubase) and with all its outputs; what
// plays goes to stereo pairs of them ("1/2", "3/4": the USB playback channels the hardware
// mixer shows as strips). While a DAW runs Tormix closes the stream, so the DAW gets the
// interface to itself.

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio {

struct DeviceInfo {
  std::string name;
  int outputs = 0;
  int inputs = 0;
  unsigned rate = 0;             // what it runs at now
  std::vector<unsigned> rates;   // what it can run at
  bool isDefault = false;        // the system's default output
};
// Devices with outputs.
std::vector<DeviceInfo> outputDevices();

// A stereo pair by its first output (0-based): "1/2", "3/4" ...
std::string pairName(int first);
// The pairs of a device with `outputs` outputs: 0, 2, 4 ... (an odd last output is left out).
std::vector<int> pairs(int outputs);

// Called on the audio thread for each block: add into `out` (`frames` frames of `channels`
// interleaved floats, zeroed before). Realtime: no locks, no allocation, no files.
using Render = std::function<void(float* out, int channels, int frames)>;

class Output {
 public:
  struct Settings {
    std::string device;          // its name, or part of it ("Quantum"); "" = the system output
    unsigned bufferFrames = 128;
    bool operator==(const Settings&) const = default;
  };
  Output();
  ~Output();
  Output(const Output&) = delete;
  Output& operator=(const Output&) = delete;

  // Opens and starts the stream; `render` runs until close().
  std::expected<void, std::string> open(const Settings& settings, Render render);
  void close();
  [[nodiscard]] bool isOpen() const;

  [[nodiscard]] const std::string& device() const;
  [[nodiscard]] unsigned rate() const;
  [[nodiscard]] unsigned bufferFrames() const;  // as the device granted it
  [[nodiscard]] int channels() const;
  // From a key press to the sound leaving the interface, roughly: the buffer plus what the
  // device reports, in milliseconds.
  [[nodiscard]] double latencyMs() const;
  // Blocks the audio thread didn't deliver in time (clicks), since open(): the ones the device
  // reported, and the ones whose rendering took longer than they last.
  [[nodiscard]] std::uint64_t underruns() const;
  // How busy the audio thread is: the time spent rendering a block over the time the block
  // lasts (1 = all of it; above that it clicks). Averaged over about a second; and the
  // highest single block since the last takePeakLoad().
  [[nodiscard]] float load() const;
  float takePeakLoad();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace tormix::audio
