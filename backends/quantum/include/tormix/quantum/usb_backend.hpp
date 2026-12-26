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
// readOnly and set() refuses it.
//
// The mix: the device is a matrix of gains that can be written, not read (QUANTUM_USB_PROTOCOL.md
// "Mixer gains"). Tormix keeps the faders, pans, mutes, solos, sends and masters (UsbMix) and
// turns them into gains as Universal Control does; a change sends the gains it changed. Its copy
// is in the same file as the names ("mix"); with none, the model shows Universal Control's
// default (usb::StatusLayout::defaultSends) and nothing is written until the mix is changed or
// the mixer turned on, which write the whole matrix and make the copy. Once there is a copy, the
// whole matrix is written at every connect. While the mixer is bypassed no gains are sent (as
// Universal Control); turning it on sends the whole matrix.
//
// The mixer mode chosen in Tormix is kept in that file too ("mixerMode", the device's number for
// it): a device that comes up bypassed while the kept mode is on is turned on again at connect,
// and gets the whole matrix. A mode only seen in the meters isn't kept.

#include <expected>
#include <chrono>
#include <functional>
#include <map>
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

// The mix as Tormix keeps it, by parameter id: "mix.<main|auxK>.input.N.level" and
// "mix.<main|auxK>.level" in dB, "mix.main.input.N.pan" 0 (left) .. 1 (right),
// "mix.main.input.N.mute" / ".solo" 0 or 1.
using UsbMix = std::map<std::string, float, std::less<>>;

// How often the backend looks, and how long things must hold (tests shorten them).
struct UsbTimings {
  std::chrono::milliseconds poll{33};           // the status (levels and settings), about 30 times a second
  std::chrono::milliseconds retry{2000};        // looking for the device
  std::chrono::milliseconds audio{1000};        // the clock and rate, from the system's audio side
  std::chrono::milliseconds mixerModeHold{1000};  // how long the meters must show another mixer mode
  std::chrono::milliseconds mixSave{1000};      // the mix's copy is saved this long after its last change
};

[[nodiscard]] std::unique_ptr<IMixerBackend> createQuantumUsbBackend(BackendOptions options, UsbOpener open = {},
                                                                   UsbTimings timings = {});

// The model of a connected device: its names, the parameters its status holds, the clock and
// rate when its audio side was read (`audio`, with the last rate seen filled in), and the mixer
// mode its output meters show (usb::mixerModesFromMeters; the most specific where two fit), the
// inputs' names from Tormix's copy (`names`, by input; "" or missing = the name Universal
// Control gives it), and the mix: usbFullMix with Tormix's copy (`mix`). Pure, for tests.
[[nodiscard]] DeviceModel usbDeviceModel(const usb::Device& device, const usb::StatusLayout& layout,
                                         const usb::Status& status, const std::optional<usb::AudioState>& audio,
                                         const std::vector<std::string>& names = {}, const UsbMix& mix = {});
// Just the values (normalized, as in the model), to compare one read with the next.
[[nodiscard]] std::vector<std::pair<std::string, ParamValue>> usbValues(const usb::Device& device,
                                                                        const usb::StatusLayout& layout,
                                                                        const usb::Status& status,
                                                                        const std::optional<usb::AudioState>& audio);
// Whether Tormix writes a parameter to the Quantum: the settings in its status (the globals and
// the preamps) and the mixer mode. The model marks the others readOnly.
[[nodiscard]] bool usbWritable(std::string_view paramId);
// The moment's state, which an export of the settings leaves out: the volume knobs, mute, dim
// and auto gain.
[[nodiscard]] bool usbTransient(std::string_view paramId);
// The messages that set `paramId` to `value` (normalised, as the model holds it), built from the
// model's current values (the speakers' and dim/mute's bits are one value each); their seq is set
// when sent. An error says why not: unknown, read-only, greyed out (its "<id>.blocked"), a speaker
// the mode doesn't allow, auto gain turned off (it ends by itself).
[[nodiscard]] std::expected<std::vector<usb::Message>, std::string> usbWrite(const DeviceModel& model,
                                                                            const usb::StatusLayout& layout,
                                                                            std::string_view paramId, const ParamValue& value);
// Whether `paramId` is part of the mix.
[[nodiscard]] bool usbMixParam(std::string_view paramId);
// The whole mix for a model (its inputs, mixes and links): Universal Control's default, with
// what `copy` holds in place of it.
[[nodiscard]] UsbMix usbFullMix(const DeviceModel& model, const usb::StatusLayout& layout, const UsbMix& copy = {});
// The gains a mix makes, every mix x input x side, in that order. A fader's or send's level, the
// input's pan (constant power, −3 dB each side in the centre, as Universal Control), and the
// mix's master, added in dB; off (usb::kGainOff) for a muted input, for every input but the
// soloed ones in Main while any is soloed, and for the far side of a hard pan.
[[nodiscard]] std::vector<usb::Gain> usbMixGains(const DeviceModel& model, const usb::StatusLayout& layout,
                                                 const UsbMix& mix);
// A value of the mix as the model holds it (levels on the fader's taper) and back (levels to
// 0.0001 dB, pans clamped, mutes and solos 0 or 1).
[[nodiscard]] float usbMixToModel(std::string_view paramId, float value);
[[nodiscard]] float usbMixFromModel(std::string_view paramId, float normalized);

// "48 kHz", "44.1 kHz"; for 0, that it isn't known yet.
[[nodiscard]] std::string rateText(unsigned hz);
// "mix.<id>.blocked" for every mix: why the mixer doesn't feed it in mixer mode `mode` (an index
// into layout.mixerModes), or "" when it does. In Analog Out the ADAT Out mixes are silent;
// their sends are kept for when they play again.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> usbMixBlocked(const usb::StatusLayout& l,
                                                                           std::optional<std::size_t> mode);
// "input.N" in the layout's input order; the output meters as the layout names them:
// "mix.main.l"/".r", "mix.auxK.l"/".r", the S/PDIF output "output.spdif.l"/".r" (all 0 while the
// mixer is off), any the layout doesn't name "x.meter.<index>".
[[nodiscard]] std::vector<MeterLevel> usbMeters(const usb::StatusLayout& layout, const usb::Status& status);

}  // namespace tormix::quantum
