#pragma once
// The Focusrite Scarlett (2nd gen) as an IMixerBackend: direct USB on macOS and Windows (no
// driver or app), the kernel driver's ALSA controls on Linux (connection.hpp).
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
#include "tormix/scarlett2/connection.hpp"

namespace tormix::scarlett2 {

// How the backend finds the device: openConnection() unless a test passes its own.
using ConnectionOpener = std::function<std::expected<std::unique_ptr<Connection>, std::string>()>;
// A USB device to connect to over the Scarlett 2 protocol (tests pass a simulated one).
using UsbOpener = std::function<std::expected<UsbDevice, std::string>()>;

// `saveDelay`: how long after the last change the device saves its settings (tests shorten it).
[[nodiscard]] std::unique_ptr<IMixerBackend> createScarlett2Backend(
    BackendOptions options, std::vector<platform::ProcessRule> conflicting = {}, UsbOpener open = {},
    std::chrono::milliseconds saveDelay = std::chrono::seconds(2));
[[nodiscard]] std::unique_ptr<IMixerBackend> createScarlett2Backend(BackendOptions options,
                                                                    std::vector<platform::ProcessRule> conflicting,
                                                                    ConnectionOpener open,
                                                                    std::chrono::milliseconds saveDelay);

}  // namespace tormix::scarlett2
