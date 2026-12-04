#pragma once
// Levels in dB and as linear gain, with the app's named floors: one place for 20·log10.

#include <algorithm>
#include <cmath>

namespace tormix::platform {

// The dB shown for no signal at all (meters, peaks, reports).
inline constexpr double kSilenceDb = -120.0;
// A fader, volume or click level at or below this is off: silent, not just quiet.
inline constexpr double kFaderOffDb = -60.0;

[[nodiscard]] inline double dbToGain(double db) { return std::pow(10.0, db / 20.0); }
[[nodiscard]] inline float dbToGain(float db) { return std::pow(10.0f, db / 20.0f); }

// A fader's gain: 0 at or below kFaderOffDb.
[[nodiscard]] inline double faderGain(double db) { return db <= kFaderOffDb ? 0.0 : dbToGain(db); }

// A level in dB, never below `floor` (silence reads as the floor).
[[nodiscard]] inline double gainToDb(double gain, double floor = kSilenceDb) {
  return gain > 0.0 ? std::max(floor, 20.0 * std::log10(gain)) : floor;
}
[[nodiscard]] inline float gainToDb(float gain, float floor = static_cast<float>(kSilenceDb)) {
  return gain > 0.0f ? std::max(floor, 20.0f * std::log10(gain)) : floor;
}

// A meter's held level after `seconds`: falling back at `dbPerSecond`, unless `now` is louder.
[[nodiscard]] inline float meterFall(float held, float now, float seconds, float dbPerSecond) {
  return std::max(now, held * dbToGain(-dbPerSecond * seconds));
}

}  // namespace tormix::platform
