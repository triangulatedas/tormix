#pragma once
// The Quantum's USB control interface, driven directly (Linux, where no ucdaemon exists): find
// the device, open its vendor interface, and talk the protocol in usb_protocol.hpp. Read-only
// unless writes are allowed explicitly: Client::exchange refuses any message that would change
// the device.
//
// Everything about the device is read from it: the control interface and its endpoints, the
// channel and clock names, the product. Only the status block's layout comes from a table per
// product id (usb::findLayout).

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/alsa_card.hpp"
#include "tormix/quantum/usb_protocol.hpp"

namespace tormix::quantum::usb {

// The USB side, for one opened device with its control interface claimed.
class Link {
 public:
  virtual ~Link() = default;
  // A vendor IN request to the control interface (bmRequestType 0xC1, wIndex = the interface).
  virtual std::expected<std::vector<std::uint8_t>, std::string> vendorIn(std::uint8_t request, std::uint16_t value,
                                                                        std::uint16_t length) = 0;
  virtual std::expected<void, std::string> send(std::span<const std::uint8_t> data) = 0;
  // One bulk transfer from the device, at most `maxLength` bytes; an error after `timeout`.
  virtual std::expected<std::vector<std::uint8_t>, std::string> receive(std::size_t maxLength,
                                                                       std::chrono::milliseconds timeout) = 0;
};

// The device's class-compliant side, which the system's audio driver owns (snd-usb-audio on
// Linux): its clock and rate as that driver shows them. Read only; nothing here goes to the USB
// device from Tormix.
struct AudioState {
  std::vector<std::string> clocks;              // the clock selector's choices, in its order
  int clock = -1;                               // the one selected; -1 = not known
  std::vector<std::optional<bool>> clockValid;  // per choice: a valid signal there (nullopt = not shown)
  unsigned rate = 0;                            // Hz while audio runs; 0 = nothing open, not known
};
class AudioSide {
 public:
  virtual ~AudioSide() = default;
  virtual std::expected<AudioState, std::string> read() = 0;
};
// The clock as snd-usb-audio's controls show it: its selector ("<name> Clock Source", the
// items the clocks as the device names them) and each clock's "<clock> Validity". Not the rate.
[[nodiscard]] AudioState readClock(mixer::AlsaControls& controls);

struct ClockInfo {
  int selectorValue = 0;  // what the clock selector takes for it (1 = the first); 0 = no selector
  std::uint8_t id = 0;
  bool internal = false;
  std::string name;
};

struct Device {
  std::unique_ptr<Link> link;
  std::uint16_t vendorId = 0;
  std::uint16_t productId = 0;
  std::string product;  // as the device names itself ("Quantum HD 8")
  std::string serial;
  std::string path;       // the device node
  std::string sysfsPath;  // the device in sysfs (/sys/devices/...)
  std::string audioId;    // udev's ID_ID of its sound card ("usb-<maker>_<product>_<serial>-00"); PipeWire
                          // names the card's nodes after it. "" where not known.
  Interface control;      // number -1 when it has none (describeUsb only)
  std::vector<std::string> captureChannels;   // what the device sends to the computer, by name
  std::vector<std::string> playbackChannels;  // what it takes from the computer
  std::vector<ClockInfo> clocks;
  std::unique_ptr<AudioSide> audio;  // null when the system's audio side isn't found
  // Looks for it again (null: still not there). Its sound card can come after the control interface.
  std::function<std::unique_ptr<AudioSide>()> findAudio;
};

// Opens the first connected Fender or PreSonus device that has a control interface (a vendor
// interface with a bulk pair), claims that interface and selects its altsetting. The audio
// and MIDI interfaces stay with the system's driver. Fails with a readable reason (not
// connected, no permission, unsupported system).
[[nodiscard]] std::expected<Device, std::string> openUsb();
// What a connected device tells about itself (names, clocks, its sound card), read from its
// descriptors without opening its control interface, so a running Tormix keeps it: the first
// Fender or PreSonus device, or the one at `sysfsPath`. No link.
[[nodiscard]] std::expected<Device, std::string> describeUsb(std::string_view sysfsPath = {});

class Client {
 public:
  explicit Client(Link& link) : link_(link) {}

  // Off by default; turned on only around a write the user asked for.
  void allowWrites(bool on) { writes_ = on; }
  [[nodiscard]] bool writesAllowed() const { return writes_; }

  // What every host asks first (vendor requests 0 and 1): a version, and the largest message
  // each way.
  std::expected<void, std::string> open();
  [[nodiscard]] std::uint16_t version() const { return version_; }
  [[nodiscard]] std::uint32_t maxMessage() const { return maxMessage_; }

  // Sends one message (its seq is set here) and returns the device's answer to it.
  std::expected<Message, std::string> exchange(Message m);
  // One change the user asked for: writes on for this message alone, and the device's ack
  // checked ("no ack" when it answered something else).
  std::expected<void, std::string> write(Message m);

  std::expected<Status, std::string> readStatus(const StatusLayout& layout);
  // The status body as the device sent it, for a model without a layout.
  std::expected<std::vector<std::uint8_t>, std::string> readStatusRaw(std::size_t size);

 private:
  Link& link_;
  bool writes_ = false;
  std::uint32_t seq_ = 0;  // the last message's: 1..255, then 1 again
  std::uint16_t version_ = 0;
  std::uint32_t maxMessage_ = 2048;
};

}  // namespace tormix::quantum::usb
