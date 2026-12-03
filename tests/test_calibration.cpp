#include <doctest/doctest.h>

#include "tormix/mixer/session.hpp"
#include "tormix/mock/mock_backend.hpp"
#include "tormix/surface/calibration.hpp"
#include "tormix/surface/layout.hpp"

using namespace tormix;
using namespace tormix::surface;

namespace {
const Channel& channel(const MixerSession& s, int n) { return s.model()->inputs.at(static_cast<std::size_t>(n - 1)); }
}  // namespace

TEST_CASE("calibration: store reads gain/trim/pad, never the mix") {
  MixerSession s(mock::createMockBackend());
  REQUIRE(s.start());
  s.update();
  REQUIRE(s.connected());
  REQUIRE(s.set("input.1.trim", 0.75f));
  REQUIRE(s.set("mix.main.input.1.level", 0.3f));

  Calibration base{.name = "Studio", .device = "mock"};
  base.inputs.push_back({.number = 1, .targetDb = -12.0});
  base.knobs.push_back({"Scarlett", "Gain 1", 0.4f, 1});
  const auto cal = capture(s, base, "2026-12-03 22:00");
  CHECK(cal.name == "Studio");
  CHECK(cal.stored == "2026-12-03 22:00");
  CHECK(cal.knobs == base.knobs);
  REQUIRE(cal.input(1));
  CHECK(cal.input(1)->name == "Kick");
  CHECK(cal.input(1)->targetDb == -12.0);   // kept
  CHECK(cal.input(2)->targetDb == kDefaultTargetDb);
  CHECK(cal.input(1)->values.at("trim") == 0.75f);
  CHECK(cal.input(1)->values.contains("gain"));
  CHECK(cal.input(1)->values.contains("pad"));
  CHECK_FALSE(cal.input(1)->values.contains("phantom"));  // never 48V
  CHECK_FALSE(cal.input(1)->values.contains("level"));
  CHECK(differences(cal, s).empty());

  // Applying sets the levels back; the fader stays where it is.
  REQUIRE(s.set("input.1.trim", 0.5f));
  REQUIRE(s.set("mix.main.input.1.level", 0.9f));
  const auto diff = differences(cal, s);
  REQUIRE(diff.size() == 1);
  CHECK(diff[0].id == "input.1.trim");
  CHECK(diff[0].from == 0.5f);
  CHECK(apply(cal, s) == 1);
  CHECK(s.getFloat("input.1.trim") == 0.75f);
  CHECK(s.getFloat("mix.main.input.1.level") == 0.9f);
  CHECK(differences(cal, s).empty());
}

TEST_CASE("calibration: advice from a measured peak") {
  CHECK(advise(-120, -10).verdict == Advice::Verdict::Nothing);
  CHECK(advise(-9.2, -10).verdict == Advice::Verdict::Ok);
  CHECK(advise(-9.2, -10).text == "OK (-9.2 dBFS)");
  const auto hot = advise(-6, -10, "the Scarlett's Gain 1");
  CHECK(hot.verdict == Advice::Verdict::High);
  CHECK(hot.offDb == doctest::Approx(4.0));
  CHECK(hot.text == "4 dB too loud: turn the Scarlett's Gain 1 down a bit");
  CHECK(advise(-12.5, -10).text == "2 dB too quiet: turn the source up a little");
  CHECK(advise(-0.1, -10).verdict == Advice::Verdict::Clipping);
}

TEST_CASE("calibration: Tormix's own correction moves the trim or gain") {
  MixerSession s(mock::createMockBackend());
  REQUIRE(s.start());
  s.update();
  // The mock's inputs have a live preamp: the gain (0..75 dB) is what moves.
  REQUIRE(s.set("input.2.gain", 20.0f / 75.0f));
  auto c = correction(s, channel(s, 2), 4.0);  // 4 dB too loud
  REQUIRE(c);
  CHECK(c->key == "gain");
  CHECK(c->to * 75.0f == doctest::Approx(16.0f));
  CHECK(c->movedDb == doctest::Approx(4.0));
  // At the bottom it can't go further.
  REQUIRE(s.set("input.2.gain", 0.0f));
  CHECK_FALSE(correction(s, channel(s, 2), 4.0));
}

TEST_CASE("calibration: knob positions as a clock") {
  CHECK(clockText(0.0f) == "7 o'clock");
  CHECK(clockText(0.5f) == "12 o'clock");
  CHECK(clockText(1.0f) == "5 o'clock");
  CHECK(clockText(0.2f) == "9 o'clock");
  CHECK(clockText(0.55f) == "12:30");
}

TEST_CASE("calibration: saved with the layout") {
  LayoutStore l;
  Calibration c{.name = "Live", .device = "quantum", .stored = "2026-12-03 22:00"};
  c.inputs.push_back({.number = 3, .name = "MC-101", .values = {{"trim", 0.708f}}, .targetDb = -9.0});
  c.inputs.push_back({.number = 9, .name = "Table Mic"});
  c.knobs.push_back({"Scarlett", "Gain 1", 0.35f, 9});
  c.levels.push_back({"INTEGRA-7", "Master Level", 90, 127, 9});
  l.calibrations.push_back(c);
  auto r = LayoutStore::fromJson(l.toJson());
  REQUIRE(r);
  REQUIRE(r->calibrations.size() == 1);
  CHECK(r->calibrations[0] == c);
  CHECK(r->calibrations[0].knobFor(9)->knob == "Gain 1");
  CHECK_FALSE(r->calibrations[0].knobFor(3));
  CHECK(r->calibrations[0].levelFor(9)->value == 90);
}

TEST_CASE("calibration: a device's MIDI level, on the volume curve") {
  CHECK(levelDb(127, 127) == doctest::Approx(0.0));
  CHECK(levelDb(64, 127) == doctest::Approx(-11.9).epsilon(0.01));
  CHECK(levelDb(0, 127) == -120.0);
  // 4 dB too loud at 90: about 90 * 10^(-4/40) = 71.
  CHECK(levelCorrection(90, 127, 4.0) == 71);
  CHECK(levelCorrection(127, 127, -3.0) == std::nullopt);  // already at the top
  CHECK(levelCorrection(120, 127, -3.0) == 127);
}
