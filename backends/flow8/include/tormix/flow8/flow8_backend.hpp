#pragma once
// The Behringer FLOW 8 as an IMixerBackend, over its USB MIDI port (FLOW8_MIDI.md).
//
// The FLOW 8 takes MIDI to set its mixer but sends nothing back: not its settings, not a
// change from its knobs or its phone app, not its meters. So the mix is Tormix's own: it keeps
// every value set from Tormix in BackendOptions::stateDir (<stateDir>/flow8.json) and sends
// those again whenever the FLOW 8 connects (plugged in, switched on, Tormix started). A value
// never set from Tormix isn't sent: the model shows the factory default for it, which the
// device may not have. A set() is confirmed at once (ValueChangedEvent) and sent in the
// background.
//
// The model: 7 input strips (Ch 1-4, Ch 5/6, Ch 7/8, USB/BT; the stereo channels are one strip
// each, as on the device), mixes Main, Mon 1, Mon 2, FX 1 and FX 2. Per input: gain (not
// USB/BT), 48V (Ch 1-2), a level in every mix, pan, mute and solo (in Main). On the strips
// (group "strip:<Section>"): per input low cut, compressor and EQ; per bus EQ, limiter and
// Main's balance; each effect on its FX bus. Under "Device" for the settings window: whether
// the FLOW app shows an input, the FX mute, loading one of the device's snapshots. Names are
// Tormix's only.
//
// Its I/O thread looks for the MIDI output every 2 s; while connected it checks every second
// that the port is still there, and DisconnectedEvent when it isn't.

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/backend.hpp"

namespace tormix::flow8 {

// One MIDI message to the FLOW 8: status, data bytes.
using Bytes = std::vector<std::uint8_t>;

// The device's MIDI output, open.
class Link {
 public:
  virtual ~Link() = default;
  virtual bool send(const Bytes& message) = 0;
  // Whether the port is still there (the FLOW 8 not unplugged or switched off).
  [[nodiscard]] virtual bool present() = 0;
};

// Opens the FLOW 8's MIDI output; an error when there is none. Tests pass their own.
using Opener = std::function<std::expected<std::unique_ptr<Link>, std::string>()>;

struct Timings {
  std::chrono::milliseconds retry{2000};   // looking for the device
  std::chrono::milliseconds check{1000};   // is it still there
  std::chrono::milliseconds save{1000};    // the copy is saved this long after the last change
  std::chrono::microseconds gap{1000};     // between two messages, so the device keeps up
};

[[nodiscard]] std::unique_ptr<IMixerBackend> createFlow8Backend(BackendOptions options, Opener open = {},
                                                               Timings timings = {});

// Whether a system audio device of that name is a FLOW 8 ("FLOW 8", "FLOW 8 0").
[[nodiscard]] bool isFlow8(std::string_view deviceName);

// The values Tormix has set, by parameter id: normalized numbers and texts (names).
using Values = std::map<std::string, ParamValue, std::less<>>;

// The model with factory defaults, then `values` in place of them. Pure, for tests.
[[nodiscard]] DeviceModel flow8Model(const Values& values = {});
// The MIDI messages that set `paramId` to `value` (normalized, as the model holds it): none for
// what stays in Tormix (names); an error for an unknown parameter.
[[nodiscard]] std::expected<std::vector<Bytes>, std::string> flow8Messages(std::string_view paramId,
                                                                          const ParamValue& value);
// A level on the fader's taper (dB) as the device takes it: 0 = off (below -70 dB), 1..127 =
// -70..+10 dB.
[[nodiscard]] std::uint8_t levelValue(float normalized);

}  // namespace tormix::flow8
