#pragma once
// The Quantum over its own USB control interface (usb.hpp) as an IMixerBackend: Linux, where
// Universal Control's service doesn't exist. Same parameter ids as the UCNET backend
// (model.hpp), so the app and surfaces work alike on both.
//
// Its I/O thread opens the first Quantum and reads its status about 30 times a second: the
// levels (MetersEvent) and the settings in it (ValueChangedEvent when one changed, from the
// front panel or another program). Unplugged or lost -> DisconnectedEvent, and it keeps
// looking every 2 s.
//
// Read-only for now: every parameter is readOnly and set() refuses. What the device can't be
// asked for (the mixer mode, input names, the mix) isn't in the model: Tormix is to keep those
// itself, with the writes.

#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "tormix/mixer/backend.hpp"
#include "tormix/quantum/usb.hpp"

namespace tormix::quantum {

// How the backend finds the device; usb::openUsb() unless a test passes its own.
using UsbOpener = std::function<std::expected<usb::Device, std::string>()>;

[[nodiscard]] std::unique_ptr<IMixerBackend> createQuantumUsbBackend(BackendOptions options, UsbOpener open = {});

// The model of a connected device: its names, and the parameters its status holds with their
// values. Pure, for tests.
[[nodiscard]] DeviceModel usbDeviceModel(const usb::Device& device, const usb::StatusLayout& layout,
                                         const usb::Status& status);
// Just the values (normalized, as in the model), to compare one status with the next.
[[nodiscard]] std::vector<std::pair<std::string, ParamValue>> usbValues(const usb::Device& device,
                                                                        const usb::StatusLayout& layout,
                                                                        const usb::Status& status);
// "input.N" in the layout's input order; the output meters as "x.meter.<index>" until their
// order is known.
[[nodiscard]] std::vector<MeterLevel> usbMeters(const usb::Status& status);

}  // namespace tormix::quantum
