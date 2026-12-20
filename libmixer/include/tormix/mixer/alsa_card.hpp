#pragma once
// A sound card's ALSA controls, and how a card and its USB device find each other in sysfs:
// for backends that work with the Linux kernel's drivers (the Scarlett's mixer controls, the
// Quantum's clock). AlsaControls is an interface so a backend's logic can be tested with a
// fake card; the rest is Linux only.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::mixer {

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

#if defined(__linux__)

// The sound cards there are, by number (hw:N).
[[nodiscard]] std::vector<int> alsaCards();
// Card `card`'s controls through alsa-lib; nullptr when it can't be opened.
[[nodiscard]] std::unique_ptr<AlsaControls> openAlsaControls(int card);

// A sysfs attribute's value, its line ending dropped; "" when it can't be read.
[[nodiscard]] std::string sysfsValue(const std::filesystem::path& attribute);

struct UsbIds {
  std::uint16_t vendor = 0;
  std::uint16_t product = 0;
};
// The ids of the USB device at `usbDevice` (/sys/bus/usb/devices/1-2), from idVendor and
// idProduct; nullopt for anything else (a hub's port, an interface).
[[nodiscard]] std::optional<UsbIds> usbIds(const std::filesystem::path& usbDevice);
// The USB device (in sysfs) that sound card `card` belongs to; nullopt for a card that isn't
// on USB. The card hangs off one of the device's interfaces: <device>/<device>:<config>.<if>/sound/cardN.
[[nodiscard]] std::optional<std::filesystem::path> usbDeviceOfCard(int card);

struct CardOfUsb {
  int number = -1;               // hw:N
  std::filesystem::path sysfs;   // <interface>/sound/cardN, for its udev properties
};
// The sound card on interface `interfaceNumber` of the USB device at `usbDevice`.
[[nodiscard]] std::optional<CardOfUsb> cardOfUsbInterface(const std::filesystem::path& usbDevice, int interfaceNumber);

#endif

}  // namespace tormix::mixer
