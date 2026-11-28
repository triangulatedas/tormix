#pragma once
// Abstract interface every mixer hardware backend implements.
//
// Threading: a backend runs its own I/O thread. Surfaces call set() from any
// thread and drain events with poll() on their own (UI/core) thread.

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "oqm/mixer/types.hpp"

namespace oqm {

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
// (dBFS = 20*log10(level)). Ids: "input.N" (pre-fader), "mix.main.l"/"mix.main.r";
// meters whose meaning is not known yet use "x.meter.<index>".
struct MeterLevel {
  std::string id;
  float level = 0.0f;
};
struct MetersEvent {
  std::string deviceId;
  std::vector<MeterLevel> levels;
};

using BackendEvent = std::variant<ConnectedEvent, ValueChangedEvent, DisconnectedEvent, LogEvent, MetersEvent>;

struct BackendOptions {
  std::string host = "127.0.0.1";
  std::uint16_t port = 0;  // 0 = backend default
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
};

}  // namespace oqm
