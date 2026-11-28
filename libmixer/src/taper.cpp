#include "oqm/mixer/taper.hpp"

#include <algorithm>
#include <array>

namespace oqm {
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

}  // namespace

double faderToDb(double normalized) {
  const double x = std::clamp(normalized, 0.0, 1.0);
  for (std::size_t i = 1; i < kKnots.size(); ++i) {
    const auto& a = kKnots[i - 1];
    const auto& b = kKnots[i];
    if (x <= b.pos) return a.db + (x - a.pos) / (b.pos - a.pos) * (b.db - a.db);
  }
  return kKnots.back().db;
}

double dbToFader(double db) {
  const double y = std::clamp(db, kKnots.front().db, kKnots.back().db);
  for (std::size_t i = 1; i < kKnots.size(); ++i) {
    const auto& a = kKnots[i - 1];
    const auto& b = kKnots[i];
    if (y <= b.db) return a.pos + (y - a.db) / (b.db - a.db) * (b.pos - a.pos);
  }
  return 1.0;
}

}  // namespace oqm
