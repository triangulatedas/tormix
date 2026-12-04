#pragma once
// MixerSession: one backend + the live DeviceModel, for any surface (UI, web,
// controller). Applies backend events on the caller's thread and handles
// "edit ownership": while a surface holds a control (fader drag, touched motor
// fader), echoes from the device for that parameter are ignored so the control
// does not jump back to stale values.

#include <chrono>
#include <deque>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/backend.hpp"

namespace tormix {

class MixerSession {
 public:
  explicit MixerSession(std::unique_ptr<IMixerBackend> backend);
  ~MixerSession();
  MixerSession(const MixerSession&) = delete;
  MixerSession& operator=(const MixerSession&) = delete;

  std::expected<void, Error> start();
  void stop();

  // Drain and apply backend events. Returns the events for callers that want them.
  std::vector<BackendEvent> update();

  [[nodiscard]] const std::optional<DeviceModel>& model() const { return model_; }
  [[nodiscard]] bool connected() const { return model_.has_value(); }
  [[nodiscard]] std::string_view backendName() const { return backend_->name(); }

  [[nodiscard]] const Param* param(std::string_view id) const;
  [[nodiscard]] std::optional<float> getFloat(std::string_view id) const;
  // Latest peak meter level (linear 0..1) or nullopt if the device has no such meter.
  [[nodiscard]] std::optional<float> meter(std::string_view id) const;

  // Optimistically updates the local model and sends the change.
  std::expected<void, Error> set(std::string_view id, ParamValue value);

  // Scenes on the device (empty if the backend has none). The list refreshes after a store.
  [[nodiscard]] const std::vector<std::string>& scenes() const { return scenes_; }
  [[nodiscard]] const std::string& lastScene() const { return lastScene_; }  // last stored/recalled this session
  std::expected<void, Error> requestScenes() { return backend_->requestScenes(); }
  std::expected<void, Error> storeScene(std::string_view name);
  std::expected<void, Error> recallScene(std::string_view name);
  std::expected<void, Error> deleteScene(std::string_view name);

  // Edit ownership: echoes for held params are ignored until endEdit().
  void beginEdit(std::string_view id);
  void endEdit(std::string_view id);

  struct LogLine {
    LogEvent::Level level;
    std::string text;
  };
  [[nodiscard]] const std::deque<LogLine>& log() const { return log_; }

 private:
  void addLog(LogEvent::Level level, std::string text);

  std::unique_ptr<IMixerBackend> backend_;
  std::optional<DeviceModel> model_;
  std::set<std::string, std::less<>> held_;
  std::map<std::string, float, std::less<>> meters_;
  std::vector<std::string> scenes_;
  std::string lastScene_;
  std::string lastDevice_;  // the device last connected (lastScene_ belongs to it)
  std::deque<LogLine> log_;
};

}  // namespace tormix
