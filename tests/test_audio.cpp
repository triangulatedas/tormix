#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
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

#include "tormix/audio/plugins.hpp"

TEST_CASE("plugins: instrument or effect, by its categories") {
  using tormix::audio::plugins::Plugin;
  Plugin p;
  p.categories = "Instrument|Piano";
  CHECK(p.instrument());
  p.categories = "Fx|Instrument";
  CHECK(p.instrument());
  p.categories = "Fx|Reverb";
  CHECK_FALSE(p.instrument());
  p.categories = "Instrumental";  // whole words only
  CHECK_FALSE(p.instrument());
}

TEST_CASE("plugins: cache and probe output survive JSON, listed by vendor and name") {
  using namespace tormix::audio::plugins;
  const Plugin grand{"0123456789ABCDEF0123456789ABCDEF", "The Grand 3", "Steinberg Media Technologies", "3.2.0",
                     "Instrument|Piano", "/Library/Audio/Plug-Ins/VST3/Steinberg/The Grand 3.vst3"};
  const Plugin cs80{"FEDCBA9876543210FEDCBA9876543210", "CS-80 V4", "Arturia", "4.0", "Instrument|Synth",
                    "/Library/Audio/Plug-Ins/VST3/CS-80 V4.vst3"};
  Cache cache;
  cache.files.push_back({grand.file, 1700000000, {grand}, {}});
  cache.files.push_back({cs80.file, 1700000001, {cs80}, {}});
  cache.files.push_back({"/Library/Audio/Plug-Ins/VST3/Broken.vst3", 5, {}, "crashed while being read (Segmentation fault)"});
  const auto back = cacheFromJson(toJson(cache));
  REQUIRE(back);
  CHECK(*back == cache);
  CHECK(all(cache) == std::vector<Plugin>{cs80, grand});

  const auto probed = pluginsFromJson(toJson(std::vector<Plugin>{grand}));
  REQUIRE(probed);
  CHECK(*probed == std::vector<Plugin>{grand});
  CHECK_FALSE(pluginsFromJson("Segmentation fault"));
  CHECK_FALSE(cacheFromJson("[]"));
}

#include "tormix/audio/midi_queue.hpp"

TEST_CASE("audio: MIDI queue keeps order and refuses when full") {
  tormix::audio::MidiQueue<4> q;
  tormix::audio::ShortMessage m;
  CHECK_FALSE(q.pop(m));
  for (std::uint8_t i = 0; i < 4; ++i) CHECK(q.push({0x90, i, 100}));
  CHECK_FALSE(q.push({0x90, 9, 100}));
  for (std::uint8_t i = 0; i < 4; ++i) {
    REQUIRE(q.pop(m));
    CHECK(m.data1 == i);
  }
  CHECK_FALSE(q.pop(m));
  for (std::uint8_t i = 0; i < 10; ++i) {  // around the ring
    CHECK(q.push({0x80, i, 0}));
    REQUIRE(q.pop(m));
    CHECK(m.data1 == i);
  }
}

#include "tormix/audio/instrument.hpp"

TEST_CASE("audio: a program list counts as sound names only when they tell sounds apart") {
  using P = tormix::audio::Instrument::Program;
  using tormix::audio::namesTellApart;
  CHECK_FALSE(namesTellApart({}));
  CHECK_FALSE(namesTellApart({P{"Empty", ""}, P{"Empty", ""}, P{"Empty", ""}}));  // HALion's empty program table
  CHECK_FALSE(namesTellApart({P{"ProgramChan", ""}, P{"ProgramChan", ""}}));      // CS-80 V4
  CHECK_FALSE(namesTellApart({P{"1", ""}, P{"2", ""}, P{"3", ""}}));
  CHECK_FALSE(namesTellApart({P{"Init", ""}}));
  CHECK(namesTellApart({P{"Grand Piano", ""}, P{"Empty", ""}, P{"Empty", ""}}));
  CHECK(namesTellApart({P{"Bass 1", ""}, P{"Bass 2", ""}}));
}

TEST_CASE("plugins: the picture a plug-in ships, the sharpest one") {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / "tormix-snapshot-test" / "Synth.vst3";
  const auto snaps = dir / "Contents" / "Resources" / "Snapshots";
  fs::remove_all(dir.parent_path());
  fs::create_directories(snaps);
  for (const char* f : {"ABCDEF0123456789ABCDEF0123456789_snapshot.png", "ABCDEF0123456789ABCDEF0123456789_snapshot_2.0x.png",
                        "11111111111111111111111111111111_snapshot.png"})
    std::ofstream(snaps / f) << "png";
  using tormix::audio::plugins::snapshot;
  CHECK(snapshot(dir, "abcdef0123456789abcdef0123456789").filename() == "ABCDEF0123456789ABCDEF0123456789_snapshot_2.0x.png");
  CHECK(snapshot(dir, "11111111111111111111111111111111").filename() == "11111111111111111111111111111111_snapshot.png");
  CHECK(snapshot(dir, "22222222222222222222222222222222").empty());
  CHECK(snapshot(dir.parent_path() / "None.vst3", "abcdef0123456789abcdef0123456789").empty());
  fs::remove_all(dir.parent_path());
}
