#pragma once
// Windows: the names USB MIDI devices give their ports. WinMM numbers a device's ports instead
// ("X-Touch", "MIDIIN2 (X-Touch)", "MIDIOUT2 (X-Touch)"); the device's own names ("X-TOUCH_INT",
// "X-TOUCH_EXT") are on the pins of its USB MIDI driver, and each WinMM port's device record
// says which device, direction and number it is. Internal to libmidi.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tormix::midi::detail {

struct WinmmPort {
  std::string name;            // as the Mac shows it: "X-Touch INT" (devicePortName())
  std::string device;          // "X-Touch"
  std::uint64_t location = 0;  // the same device: the same number while it stays on its USB port
};

// For WinMM's inputs (or outputs) called `winmmNames`, those of USB MIDI devices that name
// their ports, keyed by WinMM's name. Asks the system again only when the names change or
// after a few seconds. Empty elsewhere than Windows.
std::map<std::string, WinmmPort> winmmPortNames(bool inputs, const std::vector<std::string>& winmmNames);

}  // namespace tormix::midi::detail
