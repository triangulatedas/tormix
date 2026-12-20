#pragma once
// Fader taper: normalized 0..1 <-> dB for parameters with Curve::Fader.

namespace tormix {

// Lowest dB value of the fader curve. Normalized 0 maps here and is shown as -inf.
inline constexpr double kFaderFloorDb = -96.0;
// Its top: normalized 1 maps here.
inline constexpr double kFaderTopDb = 10.0;

// Normalized fader position -> dB. Returns kFaderFloorDb at 0.
[[nodiscard]] double faderToDb(double normalized);
// dB -> normalized fader position (clamped to 0..1). Inverse of faderToDb.
[[nodiscard]] double dbToFader(double db);

// Output level knobs (main out, phones): normalized -> dB, -inf (kFaderFloorDb) at 0, 0 dB at 1.
[[nodiscard]] double volumeToDb(double normalized);
[[nodiscard]] double dbToVolume(double db);

}  // namespace tormix
