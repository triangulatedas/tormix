#pragma once
// MIDI port discovery, hotplug and opening, on top of libremidi (CoreMIDI on macOS; WinMM on
// Windows, which Windows 11's MIDI service makes multi-client).
// libremidi stays inside libmidi: nothing here exposes its types.

#include <compare>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "tormix/midi/message.hpp"

namespace tormix::midi {

// A port as it is saved: by name, because the system's port ids change between restarts.
// Ports with the same name (two identical MIDI interfaces) are told apart by the USB
// location of their device (which socket it is plugged into) when the system reports one,
// otherwise by index: 0 = the first port with that name, numbered in USB-location order.
struct PortRef {
  std::string name;
  int index = 0;
  std::uint64_t location = 0;  // USB location; 0 = unknown
  int sibling = 0;  // among ports of one device with the same name (same location): 0 = the first

  // Identity: with a location, the index adds nothing (it changes when a twin is unplugged);
  // ports of one device with the same name are told apart by `sibling`.
  [[nodiscard]] std::tuple<std::string_view, std::uint64_t, int> key() const {
    return {name, location, location ? sibling : index};
  }
  bool operator==(const PortRef& o) const { return key() == o.key(); }
  std::strong_ordering operator<=>(const PortRef& o) const { return key() <=> o.key(); }
  [[nodiscard]] std::string label() const;  // "Name", or "Name #2" for index 1
};

enum class Direction : std::uint8_t { In, Out };

struct PortInfo {
  PortRef ref;
  Direction direction = Direction::In;
  std::string manufacturer;
  std::string device;     // model / device name, when the system knows it
  bool hardware = false;  // a real device (USB, DIN interface) rather than a virtual port
  std::int64_t uniqueId = 0;  // CoreMIDI endpoint unique id (stable on this Mac); 0 = unknown
  // Windows: WinMM's own name when ref.name is the device's ("MIDIIN2 (X-Touch)" for
  // "X-Touch EXT"); Cubase knows the port by it. "" = ref.name.
  std::string systemName{};
};

// A USB MIDI port's name as macOS shows it, from its device's name and the port's own
// ("X-Touch" + "X-TOUCH_INT" -> "X-Touch INT", "KeyLab mkII 88" + "DAW" -> "KeyLab mkII 88 DAW").
// Used on Windows, where WinMM numbers the ports instead. "" when the port has no name.
[[nodiscard]] std::string devicePortName(std::string_view device, std::string_view port);

struct PortEvent {
  enum class Kind : std::uint8_t { Added, Removed } kind;
  PortInfo port;
};

struct InputOptions {
  bool sysex = true;
  bool clock = false;          // MIDI clock and other timing messages (F8 etc.)
  bool activeSensing = false;  // FE, sent every 300 ms by many keyboards
};

// An open input. The callback runs on the system's MIDI thread, not the caller's.
class Input {
 public:
  virtual ~Input() = default;
  [[nodiscard]] virtual const PortRef& port() const = 0;
};

// An open output. send() is safe to call from one thread at a time, including the MIDI thread.
class Output {
 public:
  virtual ~Output() = default;
  [[nodiscard]] virtual const PortRef& port() const = 0;
  virtual bool send(const Message& m) = 0;
};

using MessageCallback = std::function<void(const Message&)>;

// Lists ports and reports ports appearing and disappearing.
// On macOS, create it and call poll() on the main thread: CoreMIDI delivers its
// change notifications through the run loop of the thread that created the client.
class Ports {
 public:
  Ports();
  ~Ports();
  Ports(const Ports&) = delete;
  Ports& operator=(const Ports&) = delete;

  [[nodiscard]] std::vector<PortInfo> inputs() const;
  [[nodiscard]] std::vector<PortInfo> outputs() const;

  // Re-reads the port lists and appends what changed since the last call (the first
  // call reports every port as Added). Cheap enough to call a few times a second.
  void poll(std::vector<PortEvent>& events);

  std::expected<std::unique_ptr<Input>, std::string> openInput(const PortRef& port, InputOptions options,
                                                               MessageCallback callback);
  std::expected<std::unique_ptr<Output>, std::string> openOutput(const PortRef& port);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace tormix::midi
