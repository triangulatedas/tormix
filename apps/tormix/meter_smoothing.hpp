#pragma once
// Levels as the meters draw them, kept per key across frames: fast attack, slow fall, the peak
// held a moment; and a MIDI track's activity as a short blink.

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>

#include "widgets.hpp"

namespace tormix::desktop {

class MeterSmoothing {
 public:
  // `linear`: the level now (0..1); `key` names the meter ("<device id>/<meter id>").
  ui::MeterView smooth(const std::string& key, float linear);
  // A MIDI track's meter on a controller: lit for a moment whenever `activity` (a count of what
  // it played) changes.
  float midiBlink(const std::string& track, std::uint32_t activity);

 private:
  struct State {
    float db = -120.0f;
    float peakDb = -120.0f;
    double peakAt = 0.0;  // ImGui time of the last peak
  };
  std::map<std::string, State, std::less<>> meters_;
  std::map<std::string, std::pair<std::uint32_t, double>> midiSeen_;  // activity count, when it last changed
};

}  // namespace tormix::desktop
