#pragma once
// Fader taper: normalized 0..1 <-> dB for parameters with Curve::Fader.

namespace oqm {

// Lowest dB value of the fader curve. Normalized 0 maps here and is shown as -inf.
inline constexpr double kFaderFloorDb = -96.0;

// Normalized fader position -> dB. Returns kFaderFloorDb at 0.
[[nodiscard]] double faderToDb(double normalized);
// dB -> normalized fader position (clamped to 0..1). Inverse of faderToDb.
[[nodiscard]] double dbToFader(double db);

}  // namespace oqm
