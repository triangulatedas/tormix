#pragma once
// Any audio interface (docs/INTERFACES.md): the system's audio devices, their
// channels, latency and the controls their drivers offer (volume, mute).
//
// Names are the ones Output::open() takes ("Roland: INTEGRA-7 48kHz": maker and name, as
// RtAudio gives them). Everything here asks the system each time; call it off the audio
// thread, and not every frame.

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio {

struct SystemDevice {
  std::string name;          // "Roland: INTEGRA-7 48kHz" (as Output::Settings::device)
  std::string shortName;     // "INTEGRA-7 48kHz"
  std::string uid;           // the system's stable id for it
  std::vector<std::string> inputNames;   // one per input; "" where the driver names none
  std::vector<std::string> outputNames;  // one per output
  unsigned rate = 0;
  bool isDefaultOutput = false;
  [[nodiscard]] int inputs() const { return static_cast<int>(inputNames.size()); }
  [[nodiscard]] int outputs() const { return static_cast<int>(outputNames.size()); }
};
// Every audio device with inputs or outputs.
std::vector<SystemDevice> systemDevices();
// Names for a sound card's channels, read from the device by whoever can (a mixer backend:
// the Quantum's reads its USB descriptors), for a system that names none. Linux: PipeWire's Pro
// Audio calls them AUX0.., and `card` is udev's ID_ID, which its node names carry
// ("alsa_input.<card>.pro-input-0"); systemDevices() then gives these names, when their
// counts are the device's. Empty lists forget the card. Elsewhere the system's names stay.
void setCardChannelNames(const std::string& card, std::vector<std::string> inputs, std::vector<std::string> outputs);
// PipeWire's Pro Audio node of a card's playback (`output`) or capture side, `card` being
// udev's ID_ID: "alsa_output.<card>.pro-output-0".
[[nodiscard]] std::string proAudioNodeName(std::string_view card, bool output);
// Goes up each time setCardChannelNames() changes something: names read before are stale.
[[nodiscard]] unsigned cardChannelNamesVersion();
// Whether the audio device called `device` is the interface a mixer backend calls `name` with
// that serial: by name (matchDevice), or on Linux by the serial in its PipeWire node names
// ("alsa_input.usb-Focusrite_Scarlett_18i20_USB_02002675-00..."), as the names differ there
// ("Scarlett 18i20 USB Pro" for the mixer's "Scarlett 18i20 2nd Gen"). Asks the system.
[[nodiscard]] bool isInterface(std::string_view device, std::string_view name, std::string_view serial);
// Whether the device called `name` is the one a setting means: that name, or one containing
// it (case ignored; a setting may hold part of it, "INTEGRA-7" for "Roland: INTEGRA-7 48kHz").
// An ASIO driver (Windows) is named for a family: it matches a setting that holds its name
// without "ASIO" and "Driver" ("Quantum HD ASIO" for "Quantum HD 8"); Focusrite's for a
// Scarlett or Clarett. On Windows ASIO's devices come first in systemDevices().
// Linux: a setting from ALSA's days, "Card (Part)", means the device "Card" (PipeWire's name).
// Every place that looks a device up by its setting uses this, so they all find the same one.
bool matchDevice(std::string_view name, std::string_view setting);
// Devices of the same name told apart, in place, in the system's order: the first keeps its
// name, the next are "... #2", "... #3" (as twin MIDI ports are). Linux: two graphics cards
// both call their outputs "HDA NVidia (HDMI 0)".
void numberTwins(std::vector<std::string>& names);
// The device a setting means: the one of that very name, else the first matchDevice() finds.
std::optional<SystemDevice> findSystemDevice(std::string_view setting);
// Whether the system has an audio device a setting means (matchDevice), cheaply: names only,
// fine once a second (Core Audio devices; on Windows its active audio endpoints). Where
// the system can't tell, as on Linux: true.
bool systemDevicePresent(std::string_view setting);

// The time sound takes through a device, at `frames` per block: from a key press (or the
// moment Tormix makes it) until it leaves the outputs, and from an input to the outputs
// (both sides of the driver plus a block each way). Milliseconds; 0 when unknown.
struct Latency {
  double outputMs = 0;   // key to sound
  double inputMs = 0;    // input side only
  [[nodiscard]] double throughMs() const { return inputMs + outputMs; }  // input to output
};
Latency latencyOf(std::string_view device, unsigned frames);
// The device's Core Audio id, by the name RtAudio gives it; 0 when not found (or not macOS).
std::uint32_t coreAudioId(std::string_view device);

// A control the driver offers: the volume and mute of one channel (1-based) or of the
// whole device (channel 0), on its input or output side.
struct VolumeControl {
  int channel = 0;
  bool input = false;
  double minDb = 0, maxDb = 0;  // its range
  bool hasVolume = false, hasMute = false;
};
std::vector<VolumeControl> volumeControls(std::string_view device);
std::optional<double> volumeDb(std::string_view device, bool input, int channel);
bool setVolumeDb(std::string_view device, bool input, int channel, double db);
std::optional<bool> muted(std::string_view device, bool input, int channel);
bool setMuted(std::string_view device, bool input, int channel, bool on);

// A vendor control request from the computer to a USB device (found by its vendor and
// product id): for the settings some interfaces take only from their maker's app (the
// Soundcraft Notepad's USB source). macOS and Windows.
std::expected<void, std::string> usbVendorOut(std::uint16_t vendor, std::uint16_t product, std::uint8_t request,
                                              std::uint16_t value, std::uint16_t index, std::span<const std::uint8_t> data);

}  // namespace tormix::audio
