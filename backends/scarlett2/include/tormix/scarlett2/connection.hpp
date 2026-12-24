#pragma once
// What the backend does with a Scarlett, however it reaches it: Tormix's own USB protocol
// (macOS, Windows), or the Linux kernel driver's ALSA controls (on Linux the driver holds the
// USB control interface; its controls carry the same routing, mixes and settings).

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "tormix/scarlett2/client.hpp"
#include "tormix/scarlett2/device_model.hpp"

namespace tormix::scarlett2 {

class Connection {
 public:
  virtual ~Connection() = default;
  [[nodiscard]] virtual const Model& model() const = 0;
  [[nodiscard]] virtual const std::string& serial() const = 0;
  [[nodiscard]] virtual std::uint32_t firmware() const = 0;

  // Clock, routing, standalone, the monitor section, the line outputs and the mixes.
  virtual std::expected<void, std::string> readState(DeviceState& state) = 0;
  virtual std::expected<std::vector<int>, std::string> readRouting() = 0;  // source per destination
  // In the device's meter order (meterDestination tells what each measures).
  virtual std::expected<std::vector<std::uint32_t>, std::string> readMeters() = 0;

  // Sends a plan (planChanges); stops at the first failure and says what failed.
  // The mixes' gains go before the routing: a source comes into the mixer at its own level, not at the
  // one its input had.
  virtual std::expected<void, std::string> apply(const Plan& plan) = 0;
  // Keeps the settings over power-off (the backend calls it a while after the last change).
  virtual std::expected<void, std::string> save() = 0;
};

// Over USB: runs the init sequence, then reads and writes with the Scarlett 2 protocol.
[[nodiscard]] std::expected<std::unique_ptr<Connection>, std::string> connectUsb(UsbDevice device);

// The first supported Scarlett, the way this system reaches it: the kernel driver's ALSA
// controls on Linux, direct USB elsewhere.
[[nodiscard]] std::expected<std::unique_ptr<Connection>, std::string> openConnection();

}  // namespace tormix::scarlett2
