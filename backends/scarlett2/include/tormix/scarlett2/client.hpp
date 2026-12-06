#pragma once
// Talks the Scarlett 2 protocol over a Transport. Read-only unless writes are allowed
// explicitly: request() refuses any command that would change the device.

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "tormix/scarlett2/protocol.hpp"

namespace tormix::scarlett2 {

// The USB side: class requests to the control interface and its interrupt endpoint.
class Transport {
 public:
  virtual ~Transport() = default;
  virtual std::expected<void, std::string> controlOut(std::uint8_t request, std::span<const std::uint8_t> data) = 0;
  virtual std::expected<std::vector<std::uint8_t>, std::string> controlIn(std::uint8_t request,
                                                                         std::uint16_t length) = 0;
  // The next notification word from the interrupt endpoint, or nullopt after `timeout`.
  virtual std::optional<std::uint32_t> waitNotification(std::chrono::milliseconds timeout) = 0;
};

struct UsbDevice {
  std::unique_ptr<Transport> transport;
  const Model* model = nullptr;
  std::string serial;
  int interfaceNumber = -1;
};

// Opens the first connected Focusrite device of a known model on its control interface.
// Fails with a readable reason (not connected, held by Focusrite Control, unsupported OS).
[[nodiscard]] std::expected<UsbDevice, std::string> openUsb();
#ifdef _WIN32
// Whether a Focusrite device of a known model is plugged in (cheap: the system's device list,
// nothing opened). On Windows its audio devices carry the driver's name ("Focusrite USB
// ASIO", "Speakers (Focusrite USB Audio)"), not the model's, so this tells which they are.
[[nodiscard]] bool knownModelPlugged();
#endif

class Client {
 public:
  Client(Transport& transport, const Model& model) : transport_(transport), model_(model) {}

  // Off by default; turned on only around a write the user asked for.
  void allowWrites(bool on) { writes_ = on; }
  [[nodiscard]] bool writesAllowed() const { return writes_; }

  // The init sequence every host (Focusrite Control, the Linux driver) runs first.
  std::expected<void, std::string> init();
  [[nodiscard]] std::uint32_t firmware() const { return firmware_; }

  std::expected<std::vector<std::uint8_t>, std::string> request(std::uint32_t command,
                                                               std::span<const std::uint8_t> payload,
                                                               std::size_t responseSize);

  std::expected<std::vector<std::uint8_t>, std::string> getData(std::uint32_t offset, std::uint32_t size);
  std::expected<bool, std::string> getSync();
  std::expected<std::vector<int>, std::string> getRouting();                  // source per destination
  std::expected<std::vector<std::uint16_t>, std::string> getMix(int mix);     // gain per mixer input
  std::expected<std::vector<std::uint32_t>, std::string> getMeters();         // in meter order

  // ---- writes (need allowWrites) ----
  // The whole routing (source per destination, complete), to all sample-rate tables.
  std::expected<void, std::string> setRouting(std::span<const int> routing);
  // Standalone: keep the routing when no computer is connected. Saved in the device.
  std::expected<void, std::string> setStandalone(bool on);
  // One mix's gains (one per mixer input, complete).
  std::expected<void, std::string> setMix(int mix, std::span<const std::uint16_t> gains);
  // One setting: SET_DATA (`size` bytes of `value` at `offset`), then DATA_CMD `activate` so
  // the device applies it. Not yet kept over power-off: see saveConfig().
  std::expected<void, std::string> setConfig(std::uint32_t offset, std::uint32_t size, std::uint32_t value,
                                             std::uint32_t activateValue);
  // Keeps the current settings over power-off (DATA_CMD 6). The Linux driver does this
  // 2 s after the last settings change; so does the backend.
  std::expected<void, std::string> saveConfig();

  // Notifications other than the ACK seen while waiting (monitor knob turned, ...).
  [[nodiscard]] std::uint32_t seenNotifications() const { return seen_; }

 private:
  Transport& transport_;
  const Model& model_;
  bool writes_ = false;
  std::uint16_t seq_ = 0;
  std::uint32_t firmware_ = 0;
  std::uint32_t seen_ = 0;
};

}  // namespace tormix::scarlett2
