#pragma once
// Abstract interface every mixer hardware backend implements.
//
// Threading: a backend runs its own I/O thread. Surfaces call set() from any
// thread and drain events with poll() on their own (UI/core) thread.
//
// The contract every backend keeps (the session and the apps rely on it):
//  - start() returns at once; the device is found in the background. It fails only when the
//    backend can't even begin. Calling it again while started does nothing.
//  - "Connected" is the time between a ConnectedEvent (a full snapshot of the model) and the
//    next DisconnectedEvent. A backend may connect again later (the device came back): the
//    new ConnectedEvent replaces everything known before; nothing carries over.
//  - While not connected, set() and the scene calls return Error::Code::NotConnected and
//    queue nothing. A device id other than the connected one (or "", meaning it) is
//    NotFound; an unknown parameter NotFound; a read-only one or a value of another kind
//    InvalidArgument. A backend without scenes returns Unsupported for those calls.
//  - stop() is idempotent and joins the backend's thread: no event is produced after it
//    returns (ones already queued stay for poll()). The destructor stops.
//  - Events about a device carry its id; ValueChangedEvent only for parameters in the
//    snapshot.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "tormix/mixer/types.hpp"

namespace tormix {

struct ConnectedEvent {
  DeviceModel model;  // full snapshot
};
struct ValueChangedEvent {
  std::string deviceId;
  std::string paramId;
  ParamValue value;
};
struct DisconnectedEvent {
  std::string deviceId;
  std::string reason;
};
struct LogEvent {
  enum class Level : std::uint8_t { Debug, Info, Warn, Error };
  Level level = Level::Info;
  std::string message;
};

// Peak meter levels since the previous MetersEvent, linear 0..1 of full scale
// (dBFS = 20*log10(level)). Ids: "input.N" (pre-fader), "mix.<id>.l"/"mix.<id>.r",
// "output.spdif.l"/".r" (an S/PDIF output not fed by a mix, the Quantum's);
// meters whose meaning is not known yet use "x.meter.<index>".
struct MeterLevel {
  std::string id;
  float level = 0.0f;
};
struct MetersEvent {
  std::string deviceId;
  std::vector<MeterLevel> levels;
};

// Scenes stored on the device (names without extension), in device order.
struct ScenesEvent {
  std::string deviceId;
  std::vector<std::string> scenes;
};
struct SceneEvent {
  enum class Kind : std::uint8_t { Stored, Recalled, Deleted };
  std::string deviceId;
  Kind kind = Kind::Recalled;
  std::string scene;
};

using BackendEvent =
    std::variant<ConnectedEvent, ValueChangedEvent, DisconnectedEvent, LogEvent, MetersEvent, ScenesEvent, SceneEvent>;

struct BackendOptions {
  std::string host = "127.0.0.1";
  std::uint16_t port = 0;  // 0 = backend default
  std::string device;               // which device, for a backend that serves any ("system")
  std::filesystem::path stateDir;   // where a backend keeps what the device can't store
};

class IMixerBackend {
 public:
  virtual ~IMixerBackend() = default;

  [[nodiscard]] virtual std::string_view name() const = 0;
  virtual std::expected<void, Error> start() = 0;
  virtual void stop() = 0;
  // Request a change; the confirmed value arrives later as ValueChangedEvent.
  virtual std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId,
                                         ParamValue value) = 0;
  // Move all pending events into `out` (appends).
  virtual void poll(std::vector<BackendEvent>& out) = 0;

  // Scenes (optional). Results arrive as ScenesEvent / SceneEvent.
  virtual std::expected<void, Error> requestScenes() { return unsupported(); }
  virtual std::expected<void, Error> storeScene(std::string_view /*name*/) { return unsupported(); }
  virtual std::expected<void, Error> recallScene(std::string_view /*name*/) { return unsupported(); }
  virtual std::expected<void, Error> deleteScene(std::string_view /*name*/) { return unsupported(); }

 protected:
  static std::expected<void, Error> unsupported() {
    return std::unexpected(Error{Error::Code::Unsupported, "scenes are not supported by this backend"});
  }
};

}  // namespace tormix
