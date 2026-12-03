#pragma once
// Loudness for the export's target (docs/EXPORT_PLAN.md, step 3): integrated loudness as
// ITU-R BS.1770-4 measures it (K-weighting, 400 ms blocks, the -70 LUFS and -10 LU gates),
// true peak (4x oversampled), and bringing a sound to a target with a true-peak limiter that
// works only where the peaks would go over its ceiling. Tested.

#include <optional>

#include "tormix/audio/audio_tape.hpp"

namespace tormix::audio {

// Integrated loudness in LUFS; none for silence or a sound shorter than 0.4 s.
[[nodiscard]] std::optional<double> integratedLufs(const Sound& sound);
// The highest true peak in dBTP (-120 for silence).
[[nodiscard]] double truePeakDb(const Sound& sound);

struct LoudnessResult {
  std::optional<double> before, after;  // LUFS; none: nothing to measure (silence)
  double gainDb = 0;                    // what was added (before the limiter)
  double peakDb = -120;                 // the true peak after, dBTP
  bool limited = false;                 // the limiter turned peaks down
};
// Brings `sound` to `targetLufs` (a gain, then a look-ahead limiter at `ceilingDbtp` where the
// gain pushed peaks over it). Silence is left as it is.
LoudnessResult toLoudness(Sound& sound, double targetLufs, double ceilingDbtp = -1.0);
// Only measures (the "as mixed" export): before == after, no gain.
[[nodiscard]] LoudnessResult measureLoudness(const Sound& sound);

}  // namespace tormix::audio
