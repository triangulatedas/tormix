#include <doctest/doctest.h>

#include <array>
#include <cmath>

#include "tormix/mixer/taper.hpp"
#include "tormix/mixer/types.hpp"

using namespace tormix;

namespace {
struct Reading {
  int step;  // fader position k/68
  double db;  // Universal Control readout
};
// Every reading from the sweep on the Quantum HD 8 (2026-11-28).
constexpr std::array kReadings{
    Reading{68, 10.00},  Reading{64, 7.78},   Reading{60, 5.56},   Reading{56, 3.34},   Reading{52, 1.12},
    Reading{51, 0.57},   Reading{50, 0.01},   Reading{48, -1.10},  Reading{44, -3.32},  Reading{40, -5.54},
    Reading{36, -7.76},  Reading{32, -9.98},  Reading{28, -14.60}, Reading{24, -19.24}, Reading{20, -23.89},
    Reading{16, -28.53}, Reading{12, -33.17}, Reading{8, -37.82},  Reading{4, -47.25},  Reading{2, -54.08},
    Reading{1, -57.51},  Reading{0, -96.00},
};
}  // namespace

TEST_CASE("fader taper matches the measured Universal Control readings") {
  for (const auto& r : kReadings) {
    CAPTURE(r.step);
    CHECK(std::abs(faderToDb(r.step / 68.0) - r.db) < 0.03);  // readout has 2 decimals
  }
}

TEST_CASE("dbToFader inverts faderToDb") {
  for (const auto& r : kReadings) {
    CAPTURE(r.step);
    CHECK(std::abs(dbToFader(r.db) - r.step / 68.0) < 0.001);
  }
  CHECK(dbToFader(20.0) == 1.0);
  CHECK(dbToFader(-200.0) == 0.0);
}

TEST_CASE("fader levels format as dB") {
  Param p{.info = {.id = "mix.main.input.1.level", .min = -96, .max = 10, .units = "gain", .curve = Curve::Fader},
          .value = 1.0f};
  CHECK(formatValue(p) == "10.0 dB");
  p.value = static_cast<float>(32.0 / 68);
  CHECK(formatValue(p) == "-10.0 dB");
  p.value = 0.0f;
  CHECK(formatValue(p) == "-inf dB");
}

TEST_CASE("volume knob curve matches Universal Control") {
  CHECK(volumeToDb(0.0) == kFaderFloorDb);
  CHECK(std::abs(volumeToDb(0.5) - -10.0) < 0.01);
  CHECK(std::abs(volumeToDb(1.0) - 0.0) < 0.01);
  CHECK(std::abs(volumeToDb(0.64) - -4.9) < 0.01);  // Phones 1 before the test
  CHECK(std::abs(volumeToDb(0.43) - -14.0) < 0.01);  // Phones 2
  CHECK(std::abs(dbToVolume(-25.4) - 0.3) < 0.001);
}
