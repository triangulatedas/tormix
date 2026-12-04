#pragma once
// The Focusrite Scarlett (2nd gen) as an IMixerBackend: direct USB, no driver or app.
//
// Its own I/O thread opens the first supported Scarlett, reads its state and then:
// levels about 20 times a second (MetersEvent), clock/routing/standalone every 2 s
// (ValueChangedEvent when something changed, e.g. from the front panel). set() queues a
// change; the thread sends it, reads the device back and confirms the real value, also
// when the change failed. Unplugged -> DisconnectedEvent, and it keeps looking.
//
// While a program in `conflicting` runs (Focusrite Control), it lets go of the device
// and takes it back when that program quits. See device_model.hpp for the parameters.

#include <expected>
#include <functional>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "tormix/mixer/backend.hpp"
#include "tormix/platform/processes.hpp"
#include "tormix/scarlett2/client.hpp"

namespace tormix::scarlett2 {

// How the backend finds the device; openUsb() unless a test passes its own.
using UsbOpener = std::function<std::expected<UsbDevice, std::string>()>;

// `saveDelay`: how long after the last change the device saves its settings (tests shorten it).
[[nodiscard]] std::unique_ptr<IMixerBackend> createScarlett2Backend(
    BackendOptions options, std::vector<platform::ProcessRule> conflicting = {}, UsbOpener open = {},
    std::chrono::milliseconds saveDelay = std::chrono::seconds(2));

}  // namespace tormix::scarlett2
