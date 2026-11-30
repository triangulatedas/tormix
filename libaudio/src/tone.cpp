#include "tormix/audio/tone.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tormix::audio {

double dbToGain(double db) { return std::pow(10.0, db / 20.0); }

Tone::Tone(double rate, double hz, double dbfs, double seconds, double fadeSeconds)
    : step_(2.0 * std::numbers::pi * hz / rate),
      gain_(dbToGain(dbfs)),
      length_(std::max(0L, std::lround(seconds * rate))),
      fade_(std::max(1L, std::lround(fadeSeconds * rate))) {}

void Tone::render(float* out, int channels, int frames, int first) {
  if (first < 0 || first + 1 >= channels) return;
  for (int f = 0; f < frames && pos_ < length_; ++f, ++pos_) {
    const long edge = std::min(pos_, length_ - 1 - pos_);
    const double env = edge < fade_ ? static_cast<double>(edge) / static_cast<double>(fade_) : 1.0;
    const auto v = static_cast<float>(std::sin(phase_) * gain_ * env);
    phase_ += step_;
    if (phase_ > 2.0 * std::numbers::pi) phase_ -= 2.0 * std::numbers::pi;
    out[f * channels + first] += v;
    out[f * channels + first + 1] += v;
  }
}

}  // namespace tormix::audio
