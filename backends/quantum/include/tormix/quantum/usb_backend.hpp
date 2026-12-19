#pragma once
// The Quantum over its own USB control interface (usb.hpp) as an IMixerBackend: Linux, where
// Universal Control's service doesn't exist. Same parameter ids as the UCNET backend
// (model.hpp), so the app and surfaces work alike on both.
//
// Its I/O thread opens the first Quantum and reads its status about 30 times a second: the
// levels (MetersEvent) and the settings in it (ValueChangedEvent when one changed, from the
// front panel or another program). Once a second it reads the clock and the sample rate from
// the system's audio side (usb::AudioSide): the clock source and whether it is locked, the
// rate, and the channels the device turns off at that rate (input.N.blocked). The device
// keeps its rate while no audio runs, so the last rate seen stays. The mixer mode, which the
// status doesn't hold, is read from the output meters on every read: when they show another mode
// for a second (shorter changes come with clock and rate changes), the model follows; where they
// fit more than one mode, the value it has stays if it is one of them; it isn't kept between
// connects. The inputs' names can't be read at all: Tormix keeps its copy in
// BackendOptions::stateDir and, once it has one (the first name set), writes it at every
// connect, as Universal Control writes its own. Unplugged or lost ->
// DisconnectedEvent, and it keeps looking every 2 s.
//
// Writes: the settings the status holds (usbWritable). set() builds the messages (usbWrite) and
// queues them; the I/O thread sends them, with writes on for each message alone, before its next
// status read, which confirms the values (a ValueChangedEvent, also when unchanged). The rest is
// readOnly and set() refuses it. What the device can't be
// asked for (the mixer mode, input names, the mix) isn't in the model: Tormix is to keep those
// itself, with the writes.

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/backend.hpp"
#include "tormix/quantum/usb.hpp"

namespace tormix::quantum {

// How the backend finds the device; usb::openUsb() unless a test passes its own.
using UsbOpener = std::function<std::expected<usb::Device, std::string>()>;

[[nodiscard]] std::unique_ptr<IMixerBackend> createQuantumUsbBackend(BackendOptions options, UsbOpener open = {});

// The model of a connected device: its names, the parameters its status holds, the clock and
// rate when its audio side was read (`audio`, with the last rate seen filled in), and the mixer
// mode its output meters show (usb::mixerModesFromMeters; the most specific where two fit), and
// the inputs' names from Tormix's copy (`names`, by input; "" or missing = the name Universal
// Control gives it). Pure, for tests.
[[nodiscard]] DeviceModel usbDeviceModel(const usb::Device& device, const usb::StatusLayout& layout,
                                         const usb::Status& status, const std::optional<usb::AudioState>& audio,
                                         const std::vector<std::string>& names = {});
// Just the values (normalized, as in the model), to compare one read with the next.
[[nodiscard]] std::vector<std::pair<std::string, ParamValue>> usbValues(const usb::Device& device,
                                                                        const usb::StatusLayout& layout,
                                                                        const usb::Status& status,
                                                                        const std::optional<usb::AudioState>& audio);
// Whether Tormix writes a parameter to the Quantum: the settings in its status (the globals and
// the preamps) and the mixer mode. The model marks the others readOnly.
[[nodiscard]] bool usbWritable(std::string_view paramId);
// The messages that set `paramId` to `value` (normalised, as the model holds it), built from the
// model's current values (the speakers' and dim/mute's bits are one value each); their seq is set
// when sent. An error says why not: unknown, read-only, greyed out (its "<id>.blocked"), a speaker
// the mode doesn't allow, auto gain turned off (it ends by itself).
[[nodiscard]] std::expected<std::vector<usb::Message>, std::string> usbWrite(const DeviceModel& model,
                                                                            const usb::StatusLayout& layout,
                                                                            std::string_view paramId, const ParamValue& value);
// "48 kHz", "44.1 kHz"; for 0, that it isn't known yet.
[[nodiscard]] std::string rateText(unsigned hz);
// "input.N" in the layout's input order; the output meters as the layout names them:
// "mix.main.l"/".r", "mix.auxK.l"/".r", the S/PDIF output "output.spdif.l"/".r" (all 0 while the
// mixer is off), any the layout doesn't name "x.meter.<index>".
[[nodiscard]] std::vector<MeterLevel> usbMeters(const usb::StatusLayout& layout, const usb::Status& status);

}  // namespace tormix::quantum
