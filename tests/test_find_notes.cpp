#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <stop_token>
#include <vector>

#include "note_events.hpp"
#include "tormix/audio/find_notes.hpp"

using namespace tormix::audio;

namespace {

struct Played {
  double start, end;
  int key;
  double level = 0.2;
};

// Plucked-string-like notes: ten partials, falling and dying away. `cents`: the instrument's
// tuning; `vibrato`: how far it swings (cents, 5.5 Hz); `scoop`: how far below
// each note starts, as a voice slides up into it (cents).
Sound play(const std::vector<Played>& notes, double seconds, unsigned rate = 48000, int channels = 1, double cents = 0, double vibrato = 0,
           double scoop = 0) {
  Sound s{.samples = std::vector<float>(static_cast<std::size_t>(seconds * rate) * static_cast<std::size_t>(channels)), .channels = channels, .rate = rate};
  for (const auto& n : notes) {
    const double hz = 440 * std::exp2((n.key - 69 + cents / 100) / 12);
    double phase = 0;
    for (auto i = static_cast<std::size_t>(n.start * rate); i < s.frames(); ++i) {
      const double t = static_cast<double>(i) / rate - n.start;
      if (t > n.end - n.start + 0.05) break;
      phase += 2 * std::numbers::pi * hz * std::exp2((vibrato * std::sin(2 * std::numbers::pi * 5.5 * t) - scoop * std::exp(-t / 0.035)) / 1200) / rate;
      double v = 0;
      for (int k = 1; k <= 10 && k * hz < rate * 0.45; ++k) v += std::sin(k * phase) / std::pow(k, 1.3) * std::exp(-t * 0.4 * k);
      v *= n.level * std::min(1.0, t / 0.005) * std::clamp((n.end + 0.05 - n.start - t) / 0.05, 0.0, 1.0);
      for (int c = 0; c < channels; ++c) s.samples[i * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] += static_cast<float>(v);
    }
  }
  return s;
}

void checkSame(const std::vector<FoundNote>& found, std::vector<Played> played, double offset = 0) {
  REQUIRE(found.size() == played.size());
  for (const auto& p : played) {
    INFO("key " << p.key << " at " << p.start);
    CHECK(std::ranges::any_of(found, [&](const FoundNote& n) {
      return n.key == p.key && std::abs(n.start - p.start - offset) < 0.04 && std::abs(n.end - p.end - offset) < 0.15;
    }));
  }
}

const std::vector<Played> kTune{{0.2, 0.6, 57}, {0.6, 0.9, 60}, {1.1, 1.5, 64}, {1.5, 1.9, 62}, {2.0, 2.7, 45}};
const std::vector<Played> kChords{{0.2, 1.1, 48}, {0.2, 1.1, 64}, {0.2, 1.1, 67}, {1.3, 2.2, 53}, {1.3, 2.2, 65}, {1.3, 2.2, 69}, {1.8, 2.6, 76}};

}  // namespace

TEST_CASE("find notes: a line, at any rate, in stereo") {
  checkSame(findNotes(play(kTune, 3), Voices::One, 0, 3), kTune);
  checkSame(findNotes(play(kTune, 3, 44100, 2), Voices::One, 0, 3), kTune);
  checkSame(findNotes(play(kTune, 3, 96000), Voices::One, 0, 3), kTune);
}

TEST_CASE("find notes: vibrato and an off tuning keep the keys played") {
  checkSame(findNotes(play(kTune, 3, 48000, 1, 0, 40), Voices::One, 0, 3), kTune);
  checkSame(findNotes(play(kTune, 3, 48000, 1, -30), Voices::One, 0, 3), kTune);
  checkSame(findNotes(play(kChords, 3, 48000, 1, -30), Voices::Many, 0, 3), kChords);
}

TEST_CASE("find notes: a sung scoop up into a note is part of it, a semitone trill is not") {
  const std::vector<Played> sung{{0.2, 0.8, 57}, {1.0, 1.6, 64}, {1.8, 2.6, 60}};
  checkSame(findNotes(play(sung, 3, 48000, 1, 0, 30, 200), Voices::One, 0, 3), sung);
  std::vector<Played> trill;
  for (int i = 0; i < 12; ++i) trill.push_back({0.2 + i * 0.12, 0.31 + i * 0.12, 64 + i % 2});
  checkSame(findNotes(play(trill, 2), Voices::One, 0, 2), trill);
}

TEST_CASE("find notes: slides and vibrato come along as bends, against the recording's tuning") {
  // Vibrato of 40 cents at 5.5 Hz, on an instrument 30 cents flat, from 1 s into the sound.
  const auto notes = findNotes(play({{1.2, 2.4, 60}}, 3, 48000, 1, -30, 40), Voices::One, 1, 3);
  REQUIRE(notes.size() == 1);
  const auto& bend = notes[0].bend;
  REQUIRE(bend.size() > 20);
  CHECK(bend.front().time == notes[0].start);
  double worst = 0;
  for (const auto& b : bend)
    if (b.time > 1.3 && b.time < 2.3) worst = std::max(worst, std::abs(b.keys - 0.4 * std::sin(2 * std::numbers::pi * 5.5 * (b.time - 1.2))));
  CHECK(worst < 0.12);
  // A slide up into the note starts low and arrives; a plain note hardly bends.
  const auto slid = findNotes(play({{0.2, 1.0, 60}}, 1.2, 48000, 1, 0, 0, 150), Voices::One, 0, 1.2);
  REQUIRE(slid.size() == 1);
  CHECK(slid[0].bend.front().keys < -0.3);
  CHECK(std::abs(slid[0].bend.back().keys) < 0.05);
  for (const auto& b : findNotes(play({{0.2, 1.0, 60}}, 1.2), Voices::One, 0, 1.2).at(0).bend) CHECK(std::abs(b.keys) < 0.05);
  CHECK(findNotes(play(kChords, 3), Voices::Many, 0, 3).at(0).bend.empty());
}

TEST_CASE("find notes: as a track's events") {
  using tormix::midi::Message;
  const std::vector<FoundNote> notes{{1.0, 2.0, 60, 90, {{1.0, -0.5}, {1.2, 0.0}, {1.5, 3.0}}}, {2.0, 3.0, 64, 80, {{2.0, 0.25}}}};
  using Events = std::vector<tormix::midi::TapeEvent>;
  CHECK(tormix::desktop::noteEvents(notes, 5, false, 5.0) ==
        Events{{1.0, Message::noteOn(5, 60, 90)}, {2.0, Message::noteOff(5, 60)}, {2.0, Message::noteOn(5, 64, 80)}, {3.0, Message::noteOff(5, 64)}});
  // The bend comes before its note, stops at the wheel's end, and is back at rest at the last.
  CHECK(tormix::desktop::noteEvents(notes, 5, true, 5.0) ==
        Events{{1.0, Message::pitchBend(5, -2048)}, {1.0, Message::noteOn(5, 60, 90)}, {1.2, Message::pitchBend(5, 0)},
               {1.5, Message::pitchBend(5, 8191)}, {2.0, Message::noteOff(5, 60)}, {2.0, Message::pitchBend(5, 1024)},
               {2.0, Message::noteOn(5, 64, 80)}, {3.0, Message::noteOff(5, 64)}, {3.5, Message::pitchBend(5, 0)}});
  // A take that ends with its last note: back at rest within it, or the wheel stays bent.
  for (const double length : {3.0, 3.2}) {
    const auto brief = tormix::desktop::noteEvents(notes, 5, true, length);
    const auto rest = std::ranges::find(brief, Message::pitchBend(5, 0), &tormix::midi::TapeEvent::msg);
    const auto last = std::ranges::find_last(brief, Message::pitchBend(5, 0), &tormix::midi::TapeEvent::msg).begin();
    REQUIRE(last != brief.end());
    CHECK(last != rest);  // not the one within the first note
    CHECK(last->time < length);
    CHECK(last->time > length - 0.01);
  }
}

TEST_CASE("find notes: a short note before another ends where that one starts") {
  for (const double grace : {0.06, 0.08, 0.1, 0.12}) {
    CAPTURE(grace);
    const auto found = findNotes(play({{0.5, 0.45 + grace, 62}, {0.5 + grace, 1.3, 64}, {1.6, 2.2, 67}}, 2.6), Voices::One, 0, 2.6);
    REQUIRE(found.size() >= 2);
    for (std::size_t i = 0; i < found.size(); ++i) {
      CHECK(found[i].end > found[i].start);
      if (i) CHECK(found[i].start >= found[i - 1].end - 1e-9);
    }
  }
}

TEST_CASE("find notes: a few notes in a long, quiet take") {
  const std::vector<Played> few{{5.0, 5.8, 60}};
  checkSame(findNotes(play(few, 60, 16000), Voices::One, 0, 60), few);
  checkSame(findNotes(play(few, 60, 16000), Voices::Many, 0, 60), few);
}

TEST_CASE("find notes: chords") {
  checkSame(findNotes(play(kChords, 3), Voices::Many, 0, 3), kChords);
  checkSame(findNotes(play(kChords, 3, 44100, 2), Voices::Many, 0, 3), kChords);
}

TEST_CASE("find notes: the same key struck again is a new note") {
  const std::vector<Played> again{{0.2, 0.6, 52}, {0.65, 1.1, 52}, {1.15, 1.6, 52}};
  checkSame(findNotes(play(again, 2), Voices::One, 0, 2), again);
  checkSame(findNotes(play(again, 2), Voices::Many, 0, 2), again);
}

TEST_CASE("find notes: louder notes get higher velocities") {
  const auto found = findNotes(play({{0.2, 0.7, 60, 0.05}, {0.9, 1.4, 62, 0.4}}, 1.6), Voices::One, 0, 1.6);
  REQUIRE(found.size() == 2);
  CHECK(found[0].velocity < found[1].velocity - 30);
}

TEST_CASE("find notes: only the stretch asked for, in the sound's own time") {
  const auto found = findNotes(play(kTune, 3), Voices::One, 1.0, 1.95);
  checkSame(found, {kTune[2], kTune[3]});
}

TEST_CASE("find notes: nothing in silence, noise, an empty or broken sound, or when stopped") {
  Sound silence{.samples = std::vector<float>(48000), .channels = 1, .rate = 48000};
  Sound noise = silence;
  std::mt19937 random(1);
  for (auto& v : noise.samples) v = std::uniform_real_distribution<float>(-0.3f, 0.3f)(random);
  Sound broken = silence;
  std::ranges::fill(broken.samples, NAN);
  std::stop_source stop;
  stop.request_stop();
  for (const auto v : {Voices::One, Voices::Many}) {
    CHECK(findNotes(silence, v, 0, 1).empty());
    CHECK(findNotes(Sound{}, v, 0, 1).empty());
    CHECK(findNotes(broken, v, 0, 1).empty());
    CHECK(findNotes(silence, v, 0.5, 0.5).empty());
    CHECK(findNotes(silence, v, 5, 9).empty());
    CHECK(findNotes(play(kTune, 3), v, 0, 3, stop.get_token()).empty());
  }
  CHECK(findNotes(noise, Voices::One, 0, 1).empty());
}
