#pragma once
// The audio interface's output stream: software instruments play into it (docs/PLUGINS.md).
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

// The names the system gives a device's inputs ("Mic / Line 3", "ADAT In 5"), in order; empty
// when it doesn't name them (or on systems where this isn't asked yet). `device` as in
// Output::Settings.
std::vector<std::string> inputNames(std::string_view device);
// Which inputs (0-based) carry a mixer channel, by its hardware label: "In 3", "ADAT 5",
// "S/PDIF L", "In 5/6" (two). Matched against the input names; without names, "In n" is
// input n. Empty when nothing matches.
std::vector<int> inputsFor(const std::vector<std::string>& names, std::string_view hardwareLabel);

// Called on the audio thread for each block: `in` holds `inChannels` interleaved inputs (null
// when there are none); add into `out` (`frames` frames of `channels` interleaved floats,
// zeroed before). Realtime: no locks, no allocation, no files.
using Render = std::function<void(const float* in, int inChannels, float* out, int channels, int frames)>;

class Output {
 public:
  struct Settings {
    std::string device;          // its name, or part of it ("Quantum"); "" = the system output
    unsigned bufferFrames = 128;
    // Its inputs too (the recorder's audio tracks). Off unless needed: macOS asks the user
    // for microphone access the first time an app opens inputs.
    bool inputs = false;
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
  // Also one whose device went away: until close(), a last block may still be running.
  [[nodiscard]] bool hasStream() const;

  [[nodiscard]] const std::string& device() const;
  [[nodiscard]] unsigned rate() const;
  [[nodiscard]] unsigned bufferFrames() const;  // as the device granted it
  [[nodiscard]] int channels() const;
  [[nodiscard]] int inputChannels() const;  // 0 when the device has none
  // From a key press to the sound leaving the interface, in milliseconds: the driver's
  // latency and safety offset, the converters and a block (latencyOf()).
  [[nodiscard]] double latencyMs() const;
  // From an input to the outputs (both sides): what a recording is late by against what plays.
  [[nodiscard]] double throughMs() const;
  // Blocks the audio thread didn't deliver in time (clicks), since open(): the ones the device
  // reported, and the ones whose rendering took longer than they last.
  [[nodiscard]] std::uint64_t underruns() const;
  // How busy the audio thread is: the time spent rendering a block over the time the block
  // lasts (1 = all of it; above that it clicks). Averaged over about a second; and the
  // highest single block since the last takePeakLoad().
  [[nodiscard]] float load() const;
  float takePeakLoad();
  // Each output channel's peak (linear, 0..1+) of what Tormix played since the last call, the
  // first kMaxPeakChannels channels; zeros while closed. For meters of Tormix's own sound where
  // the interface can't meter it (a Scarlett's playback that no output takes).
  static constexpr int kMaxPeakChannels = 64;
  [[nodiscard]] std::vector<float> takeChannelPeaks() const;  // resets them (they live in the stream, not in this object)

 private:
  struct Impl;
  // Opens the device of that very name through one of RtAudio's APIs (an RtAudio::Api).
  std::expected<void, std::string> openOne(int api, const std::string& name, const Settings& settings, const Render& render);
  std::unique_ptr<Impl> impl_;
};

}  // namespace tormix::audio
