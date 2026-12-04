#pragma once
// The devices in use: a mixer session for each, the focused one (the one on screen, which the
// mixer view and the keyboard shortcuts work on), the one the control surfaces work on, and
// lookups by backend id or model id. Cables between devices (DeviceLinks) are resolved here.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/mixer/session.hpp"
#include "tormix/surface/layout.hpp"
#include "soft_synths.hpp"

namespace tormix::desktop {

class DeviceSet {
 public:
  struct Device {
    std::string backend;  // registry id
    std::unique_ptr<MixerSession> session;
    bool wasConnected = false;  // lost = was connected, isn't now
  };

  explicit DeviceSet(BackendOptions options) : options_(std::move(options)) {}

  // A session for each backend id in `wanted`: kept ones go on, new ones start, the others
  // stop. Ids without a backend are dropped from `wanted`; none left = the Quantum. The focus
  // stays on its device (with no devices yet: on `focusHint`), else the first. `stateDir`: where
  // a plain interface keeps what it can't store itself (empty: nowhere). Returns why the last
  // device that failed to start failed ("" = none failed).
  std::string sync(std::vector<std::string>& wanted, const std::string& focusHint, const std::filesystem::path& stateDir);
  // Every session's events. `firstModel` once per model id, when it first appears.
  void update(const std::function<void(const DeviceModel&)>& firstModel);

  [[nodiscard]] std::size_t size() const { return devices_.size(); }
  [[nodiscard]] bool empty() const { return devices_.empty(); }
  [[nodiscard]] const Device& operator[](std::size_t i) const { return devices_[i]; }
  [[nodiscard]] Device& operator[](std::size_t i) { return devices_[i]; }
  [[nodiscard]] auto begin() const { return devices_.begin(); }
  [[nodiscard]] auto end() const { return devices_.end(); }

  // ---- focus ----
  [[nodiscard]] std::size_t focus() const { return focus_; }
  [[nodiscard]] const Device& focused() const { return devices_[focus_]; }
  [[nodiscard]] MixerSession& session() { return *devices_[focus_].session; }
  [[nodiscard]] const MixerSession& session() const { return *devices_[focus_].session; }
  bool setFocus(std::size_t i);  // false: no such device, or it has the focus already
  // A focus change asked for while a frame may still hold the focused model: taken between frames.
  static constexpr std::size_t kNextDevice = ~std::size_t{0};
  void requestFocus(std::size_t i) { focusRequest_ = i; }  // a device, or kNextDevice
  [[nodiscard]] std::optional<std::size_t> takeFocusRequest();
  // session() reads the focused device: points it at another one for a scope, and back.
  class FocusOn {
   public:
    FocusOn(DeviceSet& set, std::size_t to) : set_(set), was_(std::exchange(set.focus_, to)) {}
    ~FocusOn() { set_.focus_ = was_; }
    FocusOn(const FocusOn&) = delete;
    FocusOn& operator=(const FocusOn&) = delete;

   private:
    DeviceSet& set_;
    std::size_t was_;
  };

  // The device the control surfaces control: the one on screen if it has a mixer, else the
  // last one that had (a routing-only interface has nothing for faders).
  std::size_t controllerDevice();
  [[nodiscard]] const std::string& controllerBackend() const { return controlled_; }  // its backend id

  // ---- lookups ----
  [[nodiscard]] std::optional<std::size_t> indexOf(std::string_view backend) const;
  // The session of the device on this backend (nullptr: none).
  [[nodiscard]] const MixerSession* sessionFor(std::string_view backend) const;
  [[nodiscard]] MixerSession* sessionFor(std::string_view backend);
  // The session of the first connected device whose model `match`es; with this model id; the
  // first one with scenes (links).
  [[nodiscard]] MixerSession* sessionWhere(const std::function<bool(const DeviceModel&)>& match);
  [[nodiscard]] MixerSession* sessionOf(const std::string& modelId);
  [[nodiscard]] MixerSession* sceneSession();
  [[nodiscard]] static std::string nameOf(const Device& d);  // model name, else the backend's short name

  // The audio interface for software instruments: its USB pairs from the mixer model.
  [[nodiscard]] AudioTarget audioTarget() const;
  // Problems worth a glance (lost device, clock, a linked output fed nothing); first = shown.
  [[nodiscard]] std::vector<std::string> problems(const surface::LayoutStore& layouts) const;

  // ---- cables (layouts.links) ----
  // What feeds a channel of the focused device over a cable.
  struct LinkedSource {
    const MixerSession* session = nullptr;  // nullptr: other gear, Tormix can't read it
    std::string paramId;  // the sending device's routing param ("route.adat.3")
    std::string device;   // its name
  };
  [[nodiscard]] std::optional<LinkedSource> linkedSource(const surface::LayoutStore& layouts, const Channel& ch) const;
  // Where the focused device's routing param arrives over a cable: {device short name, channel}.
  struct Arrival {
    std::string device;
    std::string label;     // the channel's name there
    std::string hardware;  // its hardware label
  };
  [[nodiscard]] std::optional<Arrival> linkArrival(surface::LayoutStore& layouts, const std::string& paramId) const;

 private:
  std::vector<Device> devices_;
  std::size_t focus_ = 0;
  BackendOptions options_;
  std::set<std::string> prepared_;            // model ids firstModel was called for
  std::optional<std::size_t> focusRequest_;  // a device (or kNextDevice) to focus between frames
  std::string controlled_;                    // controllerDevice()'s backend id (indexes change)
};

}  // namespace tormix::desktop
