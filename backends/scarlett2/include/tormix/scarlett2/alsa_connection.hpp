#pragma once
// A Scarlett through the Linux kernel driver's ALSA controls (sound/usb/mixer_scarlett2.c),
// which hold what Tormix reads and writes over USB elsewhere:
//   routing     "Analogue Output 01 Playback Enum", "S/PDIF Output 1 ...", "ADAT Output 1 ...",
//               "Mixer Input 01 Capture Enum", "PCM 01 Capture Enum": a choice per destination,
//               its items the sources by name ("Off", "Analogue 1", "S/PDIF 1", "ADAT 1",
//               "Mix A", "PCM 1")
//   mixes       "Mix A Input 01 Playback Volume", with dB information (-80 .. +12)
//   line outs   "Line 01 (Monitor L) Playback Volume" (dB; read-only while it follows the
//               knob), "Line 01 Mute Playback Switch", "Line Out 01 Volume Control Playback
//               Enum" ("SW", "HW": follows the knob)
//   monitor     "Mute Playback Switch", "Dim Playback Switch", "Master HW Playback Volume"
//   device      "Standalone Switch", "Sync Status" ("Unlocked", "Locked"), "Firmware Version"
//   clock       the USB clock selector, "Clock Source Clock Source" on the 18i20 (its choices
//               as the device names them: "Internal", "S/PDIF", "ADAT"); optional
//   levels      "Level Meter": one per destination, in destination order
// The driver keeps settings over power-off itself, a while after the last change.

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/scarlett2/connection.hpp"

namespace tormix::scarlett2 {

// One sound card's controls, by name.
class AlsaControls {
 public:
  virtual ~AlsaControls() = default;
  [[nodiscard]] virtual std::vector<std::string> names() = 0;
  // Every value of a control: integers, a choice's index, 0/1 for a switch.
  virtual std::expected<std::vector<long>, std::string> read(std::string_view name) = 0;
  // Sets a control's (every) value.
  virtual std::expected<void, std::string> write(std::string_view name, long value) = 0;
  // A choice's items; empty for other controls.
  [[nodiscard]] virtual std::vector<std::string> items(std::string_view name) = 0;
  // A volume's value in dB, and the value nearest a dB; nullopt without dB information.
  [[nodiscard]] virtual std::optional<double> toDb(std::string_view name, long value) = 0;
  [[nodiscard]] virtual std::optional<long> fromDb(std::string_view name, double db) = 0;
};

// Checks that the controls are the driver's for `model` (it has them all) and reads the
// firmware; fails with a readable reason.
[[nodiscard]] std::expected<std::unique_ptr<Connection>, std::string> connectAlsa(std::unique_ptr<AlsaControls> controls,
                                                                                const Model& model, std::string serial);

// The first sound card that is a supported Scarlett with the driver's controls (Linux).
[[nodiscard]] std::expected<std::unique_ptr<Connection>, std::string> openAlsa();

}  // namespace tormix::scarlett2
