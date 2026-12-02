#include <doctest/doctest.h>

#include <algorithm>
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

#include <thread>

#include "tormix/audio/audio_tape.hpp"

TEST_CASE("audio: WAV files, written as float and read back; 16-bit read") {
  const auto dir = std::filesystem::temp_directory_path() / "tormix-test-wav";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  Sound s;
  s.channels = 2;
  s.rate = 44100;
  s.samples = {0.0f, 0.5f, -0.25f, 1.0f};
  REQUIRE(saveWav(dir / "a.wav", s));
  const auto back = loadWav(dir / "a.wav");
  REQUIRE(back);
  CHECK(back->channels == 2);
  CHECK(back->rate == 44100);
  CHECK(back->samples == s.samples);
  // A 16-bit mono file, as other programs write them.
  {
    std::ofstream f(dir / "b.wav", std::ios::binary);
    auto u32 = [&](std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4); u32(36 + 4); f.write("WAVEfmt ", 8); u32(16);
    u16(1); u16(1); u32(48000); u32(96000); u16(2); u16(16);
    f.write("data", 4); u32(4); u16(16384); u16(static_cast<std::uint16_t>(-32768));
  }
  const auto b = loadWav(dir / "b.wav");
  REQUIRE(b);
  REQUIRE(b->samples.size() == 2);
  CHECK(b->samples[0] == doctest::Approx(0.5));
  CHECK(b->samples[1] == doctest::Approx(-1.0));
  CHECK(peaks(*back, 1.0) == std::vector<float>{1.0f});
  std::filesystem::remove_all(dir);
}

TEST_CASE("audio: inputs found by the mixer's label in the interface's channel names") {
  const std::vector<std::string> quantum{"Mic/Inst/Line 1", "Mic/Inst/Line 2", "Mic/Line 3", "Line 4",
                                         "Loopback 1/2 L", "Loopback 1/2 R", "S/PDIF L", "S/PDIF R",
                                         "ADAT 1", "ADAT 2", "ADAT 12"};
  CHECK(inputsFor(quantum, "In 3") == std::vector<int>{2});
  CHECK(inputsFor(quantum, "In 1/2") == std::vector<int>{0, 1});
  CHECK(inputsFor(quantum, "ADAT 2") == std::vector<int>{9});
  CHECK(inputsFor(quantum, "ADAT 12") == std::vector<int>{10});
  CHECK(inputsFor(quantum, "S/PDIF R") == std::vector<int>{7});
  // The Quantum's own names (Core Audio) and its mixer's labels.
  const std::vector<std::string> ca{"Instrument / Mic / Line 1", "Instrument / Mic / Line 2", "Mic / Line 3",
                                    "Mic / Line 4", "Mic / Line 5", "Mic / Line 6", "Mic / Line 7", "Mic / Line 8",
                                    "Loopback 1 Left", "Loopback 1 Right", "Loopback 2 Left", "Loopback 2 Right",
                                    "SPDIF In Left", "SPDIF In Right", "ADAT In 1", "ADAT In 2"};
  CHECK(inputsFor(ca, "In 1/2") == std::vector<int>{0, 1});
  CHECK(inputsFor(ca, "In 8") == std::vector<int>{7});
  CHECK(inputsFor(ca, "S/PDIF 2") == std::vector<int>{13});
  CHECK(inputsFor(ca, "S/PDIF 1/2") == std::vector<int>{12, 13});
  CHECK(inputsFor(ca, "Loopback 2") == std::vector<int>{10, 11});
  CHECK(inputsFor(ca, "ADAT 2") == std::vector<int>{15});
}

TEST_CASE("audio tape: a fader move ramps; the master level is the sum") {
  constexpr int rate = 1000, frames = 100, outCh = 4;
  AudioTape tape;
  tape.setStream(rate, 0.0);
  auto snd = std::make_shared<Sound>();
  snd->rate = rate;
  snd->channels = 1;
  snd->samples.assign(10 * rate, 0.25f);
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  auto play = [&](float a, float b) {
    tape.setPlayback({{.sound = snd, .fileStart = 0, .from = 0, .to = 10, .left = a, .right = a, .meter = 0},
                      {.sound = snd, .fileStart = 0, .from = 0, .to = 10, .left = b, .right = b, .meter = 1}},
                     0, {"a", "b"});
  };
  std::vector<float> out(outCh * frames);
  play(1, 1);
  tape.setClock(true, 1.0, now());
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[0] == doctest::Approx(0.5));
  CHECK(tape.takeMasterLevel() == doctest::Approx(0.5));  // both tracks, not the louder one
  CHECK(tape.takePlayLevel("a") == doctest::Approx(0.25));

  // Track a turned off: it fades over about 10 ms instead of stopping at once.
  play(0, 1);
  std::ranges::fill(out, 0.0f);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[0] > 0.45f);
  CHECK(out[5 * outCh] < 0.45f);
  CHECK(out[5 * outCh] > 0.25f);
  CHECK(out[60 * outCh] == doctest::Approx(0.25).epsilon(0.001));
  tape.idle();
}

TEST_CASE("audio tape: records inputs to a file, shifted by the latency; plays it back") {
  const auto dir = std::filesystem::temp_directory_path() / "tormix-test-audio-tape";
  std::filesystem::remove_all(dir);
  constexpr int rate = 1000, frames = 100, inCh = 4, outCh = 6;
  AudioTape tape;
  tape.setStream(rate, 0.02);  // 10 ms in, 10 ms out
  tape.setFolder(dir);
  tape.setSources({{.track = "vox", .name = "Vocal", .inputs = {2}}});
  std::vector<float> in(inCh * frames), out(outCh * frames);
  for (int f = 0; f < frames; ++f) in[f * inCh + 2] = 0.25f;
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  tape.setClock(true, 5.0, now());
  tape.start({"vox"}, 5.0);
  for (int b = 0; b < 3; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);
  CHECK(tape.takeLevel("vox") == doctest::Approx(0.25));
  const auto written = tape.stop();
  REQUIRE(written.size() == 1);
  CHECK(written[0].file == "Vocal-1.wav");
  CHECK(written[0].fileStart == doctest::Approx(4.99).epsilon(0.001));
  for (int b = 0; b < 3; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);  // past it
  std::vector<std::filesystem::path> done;
  for (int i = 0; i < 200 && done.empty(); ++i) {
    done = tape.takeFinished();
    if (done.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(done.size() == 1);
  const auto sound = loadWav(done[0]);
  REQUIRE(sound);
  CHECK(sound->channels == 1);
  CHECK(sound->frames() == 300);
  CHECK(sound->samples[0] == 0.25f);

  // Play it from 5.0 into pair 3/4: heard 10 ms ahead (the way out).
  tape.setPlayback({{.sound = sound, .fileStart = 4.99, .from = 5.0, .to = 5.2}}, 2);
  tape.setClock(true, 5.0, now());
  std::ranges::fill(out, 0.0f);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[0 * outCh + 2] == 0.25f);
  CHECK(out[0 * outCh + 3] == 0.25f);  // mono plays on both sides
  CHECK(out[0 * outCh + 0] == 0.0f);
  // Past `to` it's silent; before it, it ends 10 ms early (heard at the right time).
  tape.setClock(true, 5.1, now());
  std::ranges::fill(out, 0.0f);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[88 * outCh + 2] == 0.25f);
  CHECK(out[90 * outCh + 2] == 0.0f);
  tape.idle();
  std::filesystem::remove_all(dir);
}
