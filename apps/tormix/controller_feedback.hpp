#pragma once
// Lights and screens on controllers with a profile. A control with a learned command glows
// dim, lit while its command is on; pad bank buttons show the chosen bank; the MPC's screen
// shows what plays. What was sent is remembered, so only what differs goes out, and all of
// it can be put out again. Main thread.

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "controller_screen.hpp"
#include "tormix/midi/controllers.hpp"
#include "tormix/midi/engine.hpp"
#include "tormix/midi/screen.hpp"

namespace tormix::desktop {

class ControllerFeedback {
 public:
  // `controllers`: the profiles, owned by the caller (they may change between frames).
  ControllerFeedback(midi::Engine& engine, const std::vector<midi::ControllerProfile>& controllers)
      : engine_(engine), controllers_(controllers) {}
  ControllerFeedback(const ControllerFeedback&) = delete;
  ControllerFeedback& operator=(const ControllerFeedback&) = delete;

  // Every frame: the lights of the learned commands (`isOn`: whether a command is on now) and
  // of the pad bank buttons; lights of commands no longer learned go out.
  void updateLights(const std::vector<midi::MidiTrigger>& triggers, const std::function<bool(std::string_view)>& isOn);
  // Every frame: the screens, when what they show changed, at most every kScreenInterval.
  // paused: a DAW has the devices (it draws on them itself); they are forgotten meanwhile.
  // `tracks`: what they show unless set otherwise (asked only when a screen is due).
  void updateScreens(bool paused, const std::function<NowPlaying()>& tracks);
  // What the screens show instead of `tracks` (the mixer view's); nullopt: `tracks`.
  void setScreen(std::optional<NowPlaying> s) { screenOverride_ = std::move(s); }
  // Every light it set off, every screen it drew black.
  void off();

 private:
  void lightsOff();
  void screensOff();

  midi::Engine& engine_;
  const std::vector<midi::ControllerProfile>& controllers_;
  struct LitControl {
    midi::PortRef out;
    midi::MidiTrigger trigger;
    midi::Light level = midi::Light::Off;
  };
  std::map<std::string, LitControl> lit_;  // lights it set, by port/message
  struct ControllerScreen {
    midi::PortRef out;
    midi::screen::Bitmap shown;
    std::chrono::steady_clock::time_point nextAt{};
  };
  static constexpr auto kScreenInterval = std::chrono::milliseconds(100);
  std::map<std::string, ControllerScreen> screens_;  // by output port name
  std::optional<NowPlaying> screenOverride_;
};

}  // namespace tormix::desktop
