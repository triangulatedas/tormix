#include <doctest/doctest.h>

#include <cmath>
#include <vector>

#include "tormix/audio/output.hpp"
#include "tormix/audio/tone.hpp"

using namespace tormix::audio;

TEST_CASE("audio: output pairs") {
  CHECK(pairName(0) == "1/2");
  CHECK(pairName(4) == "5/6");
  CHECK(pairs(5) == std::vector<int>{0, 2});
  CHECK(pairs(1).empty());
}

TEST_CASE("audio: test tone goes to its pair only, at its level, without clicks") {
  constexpr int ch = 6, frames = 4800;
  std::vector<float> buf(ch * frames, 0.0f);
  Tone tone(48000.0, 1000.0, -20.0, 0.1, 0.01);  // 4800 frames, 480-frame fades
  tone.render(buf.data(), ch, frames, 2);
  CHECK(tone.done());
  float peak = 0.0f;
  for (int f = 0; f < frames; ++f) {
    CHECK(buf[f * ch + 0] == 0.0f);
    CHECK(buf[f * ch + 1] == 0.0f);
    CHECK(buf[f * ch + 2] == buf[f * ch + 3]);
    CHECK(buf[f * ch + 4] == 0.0f);
    peak = std::max(peak, std::abs(buf[f * ch + 2]));
  }
  CHECK(peak == doctest::Approx(dbToGain(-20.0)).epsilon(0.01));
  CHECK(std::abs(buf[0 * ch + 2]) < 1e-6f);             // starts at silence
  CHECK(std::abs(buf[(frames - 1) * ch + 2]) < 1e-3f);  // and ends there
  CHECK(std::abs(buf[10 * ch + 2]) < 0.1 * dbToGain(-20.0));  // fading in

  std::vector<float> more(ch * 16, 0.0f);
  tone.render(more.data(), ch, 16, 2);  // done: adds nothing
  for (float v : more) CHECK(v == 0.0f);
  tone.render(more.data(), ch, 16, 5);  // a pair past the outputs: ignored
}
