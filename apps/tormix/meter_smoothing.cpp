#include "meter_smoothing.hpp"

#include <algorithm>

#include <imgui.h>

#include "tormix/platform/clock.hpp"
#include "tormix/platform/levels.hpp"

namespace tormix::desktop {

ui::MeterView MeterSmoothing::smooth(const std::string& key, float linear) {
  constexpr float kFallDbPerSec = 26.0f;
  constexpr float kPeakFallDbPerSec = 15.0f;
  constexpr double kPeakHoldSec = 1.5;
  const float db = platform::gainToDb(linear);
  const float dt = ImGui::GetIO().DeltaTime;
  const double now = ImGui::GetTime();
  auto& st = meters_[key];
  st.db = std::max(db, st.db - kFallDbPerSec * dt);
  if (db >= st.peakDb) {
    st.peakDb = db;
    st.peakAt = now;
  } else if (now - st.peakAt > kPeakHoldSec) {
    st.peakDb = std::max(st.db, st.peakDb - kPeakFallDbPerSec * dt);
  }
  return ui::MeterView{st.db, st.peakDb};
}

float MeterSmoothing::midiBlink(const std::string& track, std::uint32_t activity) {
  const double now = platform::steadySeconds();
  auto& seen = midiSeen_[track];
  if (seen.first != activity) seen = {activity, now};
  return now - seen.second < 0.12 ? 0.5f : 0.0f;  // about -6 dB: a blink, not a level
}

}  // namespace tormix::desktop
