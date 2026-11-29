#include "tormix/mixer/taper.hpp"

#include <algorithm>
#include <array>

namespace tormix {
namespace {

struct Knot {
  double pos;  // normalized
  double db;
};

// Measured on a Quantum HD 8 against Universal Control's readout (see PROTOCOL.md, "Fader taper").
// The curve is piecewise linear between these points; the steps in between lie on the same lines.
constexpr std::array kKnots{
    Knot{0.0 / 68, kFaderFloorDb}, Knot{1.0 / 68, -57.51}, Knot{2.0 / 68, -54.08}, Knot{4.0 / 68, -47.25},
    Knot{8.0 / 68, -37.82},        Knot{32.0 / 68, -9.98}, Knot{68.0 / 68, 10.0},
};

// Main out / phones knobs, read from Universal Control's H/W Controls panel (PROTOCOL.md "Monitor section").
constexpr std::array kVolumeKnots{
    Knot{0.0, kFaderFloorDb}, Knot{0.05, -77.2}, Knot{0.1, -62.0}, Knot{0.2, -39.8}, Knot{0.3, -25.4},
    Knot{0.4, -16.1},         Knot{0.43, -14.0}, Knot{0.5, -10.0}, Knot{0.6, -6.0},  Knot{0.64, -4.9},
    Knot{0.7, -3.5},          Knot{0.8, -1.8},
    Knot{0.9, -0.7},          Knot{1.0, 0.0},
};

template <std::size_t N>
double toDb(const std::array<Knot, N>& knots, double normalized) {
  const double x = std::clamp(normalized, 0.0, 1.0);
  for (std::size_t i = 1; i < N; ++i) {
    const auto& a = knots[i - 1];
    const auto& b = knots[i];
    if (x <= b.pos) return a.db + (x - a.pos) / (b.pos - a.pos) * (b.db - a.db);
  }
  return knots.back().db;
}

template <std::size_t N>
double fromDb(const std::array<Knot, N>& knots, double db) {
  const double y = std::clamp(db, knots.front().db, knots.back().db);
  for (std::size_t i = 1; i < N; ++i) {
    const auto& a = knots[i - 1];
    const auto& b = knots[i];
    if (y <= b.db) return a.pos + (y - a.db) / (b.db - a.db) * (b.pos - a.pos);
  }
  return 1.0;
}

}  // namespace

double volumeToDb(double normalized) { return toDb(kVolumeKnots, normalized); }
double dbToVolume(double db) { return fromDb(kVolumeKnots, db); }

double faderToDb(double normalized) { return toDb(kKnots, normalized); }
double dbToFader(double db) { return fromDb(kKnots, db); }

}  // namespace tormix
