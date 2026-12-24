#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>
#include <zlib.h>

#include "tormix/audio/output.hpp"
#include "tormix/audio/devices.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/audio/tone.hpp"
#include "tormix/audio/encode.hpp"
#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/offline.hpp"
#include "tormix/audio/loudness.hpp"
#include "tormix/audio/preset_info.hpp"
#include "tormix/platform/files.hpp"
#include "temp_dir.hpp"

using namespace tormix::audio;

TEST_CASE("audio: output pairs") {
  CHECK(pairName(0) == "1/2");
  CHECK(pairName(4) == "5/6");
  CHECK(pairs(5) == std::vector<int>{0, 2});
  CHECK(pairs(1).empty());
}

TEST_CASE("audio: a setting finds its device, an ASIO driver by its stem") {
  CHECK(matchDevice("Roland: INTEGRA-7 48kHz", "INTEGRA-7"));
  CHECK(matchDevice("Main L/R (2- Quantum HD 8)", "quantum hd 8"));
  // The driver is named for the family, the setting for the device (the mixer's name).
  CHECK(matchDevice("Quantum HD ASIO", "Quantum HD 8"));
#if defined(__linux__)
  CHECK(matchDevice("Steinberg UR22mkII", "Steinberg UR22mkII (USB Audio)"));  // ALSA's name, from before PipeWire
  CHECK_FALSE(matchDevice("Steinberg UR22", "Steinberg UR22mkII (USB Audio)"));
  CHECK_FALSE(matchDevice("HD-Audio Generic", "HD-Audio Generic (ALC1220 Analog"));
#endif
  CHECK(matchDevice("AudioBox ASIO Driver", "AudioBox USB 96"));
  CHECK(matchDevice("Focusrite USB ASIO", "Scarlett 18i20"));
  CHECK_FALSE(matchDevice("Quantum ES ASIO", "Quantum HD 8"));
  CHECK_FALSE(matchDevice("Focusrite USB ASIO", "Quantum HD 8"));
  CHECK_FALSE(matchDevice("Steinberg built-in ASIO Driver", "Quantum HD 8"));
  CHECK_FALSE(matchDevice("Speakers (Focusrite USB Audio)", "Scarlett 18i20"));  // not ASIO
  CHECK_FALSE(matchDevice("ASIO", "anything"));  // no stem
}

TEST_CASE("audio: a device's own volume controls read within their range (only reads)") {
  CHECK(volumeControls("No Such Device Anywhere").empty());
  CHECK_FALSE(volumeDb("No Such Device Anywhere", false, 0).has_value());
  // Whatever this computer has (none on a build machine without sound): each control reads
  // a level within its range.
  for (const auto& d : systemDevices()) {
    for (const auto& c : volumeControls(d.name)) {
      INFO(d.name << " channel " << c.channel << (c.input ? " in" : " out"));
      CHECK((c.hasVolume || c.hasMute));
      if (c.hasVolume) {  // a mute-only control (the INTEGRA-7's master on macOS) has no range
        CHECK(c.maxDb > c.minDb);
        if (const auto db = volumeDb(d.name, c.input, c.channel)) {
          CHECK(*db >= c.minDb - 0.01);
          CHECK(*db <= c.maxDb + 0.01);
        }
      }
      if (c.hasMute) CHECK(muted(d.name, c.input, c.channel).has_value());
    }
  }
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
  CHECK(peak == doctest::Approx(tormix::platform::dbToGain(-20.0)).epsilon(0.01));
  CHECK(std::abs(buf[0 * ch + 2]) < 1e-6f);             // starts at silence
  CHECK(std::abs(buf[(frames - 1) * ch + 2]) < 1e-3f);  // and ends there
  CHECK(std::abs(buf[10 * ch + 2]) < 0.1 * tormix::platform::dbToGain(-20.0));  // fading in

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
  // What the plug-in printed itself, before and after.
  const auto chatty = "Licence ok\n" + probeOutput(toJson(std::vector<Plugin>{grand})) + "\nBye\n";
  CHECK(pluginsFromJson(probeAnswer(chatty)).value_or(std::vector<Plugin>{}) == std::vector<Plugin>{grand});
  CHECK(probeAnswer("Hello\n" + probeOutput("can't load it") + "\n") == "can't load it");
  CHECK(probeAnswer("can't load it") == "can't load it");
  CHECK_FALSE(cacheFromJson("[]"));

  auto bridged = grand;
  bridged.windows = true;
  const auto marked = pluginsFromJson(toJson(std::vector<Plugin>{bridged}));
  REQUIRE(marked);
  CHECK(marked->at(0).windows);
}

#if defined(__linux__)
TEST_CASE("plugins: a bundle yabridge made is told by its link to the Windows plug-in") {
  namespace fs = std::filesystem;
  using tormix::audio::plugins::windowsBridge;
  const auto dir = tormix::test::tempPath("tormix-yabridge");
  fs::remove_all(dir);
  const auto windowsPlugin = dir / "drive_c" / "Surge XT.vst3";
  fs::create_directories(windowsPlugin);
  const auto bridge = dir / "yabridge" / "Surge XT.vst3";
  fs::create_directories(bridge / "Contents" / "x86_64-linux");
  CHECK_FALSE(windowsBridge(bridge));  // a Linux bundle
  fs::create_directory_symlink(windowsPlugin, bridge / "Contents" / "x86_64-win");
  CHECK(windowsBridge(bridge));
  fs::remove_all(windowsPlugin);  // the Windows plug-in removed: the link leads nowhere
  CHECK_FALSE(windowsBridge(bridge));
  fs::remove_all(dir);
}
#endif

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
  const auto dir = tormix::test::tempPath("tormix-snapshot-test") / "Synth.vst3";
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
#include "tormix/audio/offline.hpp"
#include "tormix/audio/loudness.hpp"
#include "tormix/audio/preset_info.hpp"
#include "tormix/platform/files.hpp"

TEST_CASE("audio: WAV files, written as float and read back - 16-bit read") {
  const auto dir = tormix::test::tempPath("tormix-test-wav");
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
  // The header alone tells the format and length.
  const auto infoA = wavInfo(dir / "a.wav");
  REQUIRE(infoA);
  CHECK(infoA->channels == 2);
  CHECK(infoA->rate == 44100);
  CHECK(infoA->frames == 2);
  const auto infoB = wavInfo(dir / "b.wav");
  REQUIRE(infoB);
  CHECK(infoB->frames == 2);
  CHECK(infoB->seconds() == doctest::Approx(2.0 / 48000));
  CHECK_FALSE(wavInfo(dir / "missing.wav"));
  CHECK(peaks(*back, 1.0) == std::vector<float>{1.0f});
  if (!std::getenv("TORMIX_KEEP_ENCODED")) std::filesystem::remove_all(dir);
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
  // The USB backend's labels (Linux) are the device's own names.
  CHECK(inputsFor(ca, "ADAT In 1") == std::vector<int>{14});
  CHECK(inputsFor(ca, "Mic / Line 7") == std::vector<int>{6});
}

TEST_CASE("audio: an audio device and the mixer device it is") {
  CHECK(tormix::audio::isInterface("Quantum HD 8 Pro", "Quantum HD 8", ""));  // by name
  CHECK_FALSE(tormix::audio::isInterface("Quantum HD 8 Pro", "Scarlett 18i20 2nd Gen", ""));
  CHECK_FALSE(tormix::audio::isInterface("", "Quantum HD 8", ""));            // no stream
  CHECK_FALSE(tormix::audio::isInterface("No Such Device", "Other", "ZZZZ0000"));  // nothing by that name has the serial
}

TEST_CASE("audio: a sound card's channel names from its mixer backend") {
  const auto before = tormix::audio::cardChannelNamesVersion();
  tormix::audio::setCardChannelNames("usb-Test_Card-00", {"In 1", "ADAT In 1"}, {"Main Left", "Main Right"});
  CHECK(tormix::audio::cardChannelNamesVersion() == before + 1);
  tormix::audio::setCardChannelNames("usb-Test_Card-00", {"In 1", "ADAT In 1"}, {"Main Left", "Main Right"});
  CHECK(tormix::audio::cardChannelNamesVersion() == before + 1);  // the same: nothing stale
  tormix::audio::setCardChannelNames("", {"x"}, {});                // no card: ignored
  CHECK(tormix::audio::cardChannelNamesVersion() == before + 1);
  tormix::audio::setCardChannelNames("usb-Test_Card-00", {}, {});   // forgotten
  CHECK(tormix::audio::cardChannelNamesVersion() == before + 2);
}

TEST_CASE("audio tape: a fader move ramps - the master level is the sum") {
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

TEST_CASE("audio tape: a piece fades in and out at its ends (no clicks at take borders)") {
  constexpr int rate = 1000, frames = 100, outCh = 2;
  AudioTape tape;
  tape.setStream(rate, 0.0);
  auto snd = std::make_shared<Sound>();
  snd->rate = rate;
  snd->samples.assign(10 * rate, 0.5f);
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  tape.setPlayback({{.sound = snd, .fileStart = 0, .from = 1.0, .to = 1.05}}, 0);
  tape.setClock(true, 1.0, now());
  std::vector<float> out(outCh * frames);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[0] < 0.01f);                          // its first sample: silent
  CHECK(out[2 * outCh] == doctest::Approx(0.2).epsilon(0.05));  // 2 of 5 ms in
  CHECK(out[5 * outCh] == 0.5f);                  // full from 5 ms
  CHECK(out[44 * outCh] == 0.5f);
  CHECK(out[47 * outCh] == doctest::Approx(0.3).epsilon(0.05));  // 3 ms before its end
  CHECK(out[50 * outCh] == 0.0f);
  // A piece shorter than 20 ms fades over a quarter of its length.
  tape.setPlayback({{.sound = snd, .fileStart = 0, .from = 2.0, .to = 2.008}}, 0);
  tape.setClock(true, 2.0, now());
  std::ranges::fill(out, 0.0f);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[1 * outCh] == doctest::Approx(0.25).epsilon(0.05));
  CHECK(out[2 * outCh] == 0.5f);
  tape.idle();
}

TEST_CASE("audio tape: render (export) mixes clips with gains and fades, faster than real time") {
  auto snd = std::make_shared<Sound>();
  snd->rate = 1000;
  snd->samples.assign(1000, 0.5f);
  // Placed at 1.0 .. 1.1, left only; and the same sound at 0.5 .. 0.6 both sides.
  const auto mix = render({{.sound = snd, .fileStart = 1.0, .from = 1.0, .to = 1.1, .left = 1, .right = 0},
                           {.sound = snd, .fileStart = 0.5, .from = 0.5, .to = 0.6, .left = 0.5f, .right = 0.5f}},
                          1000, 0, 1.2);
  CHECK(mix.channels == 2);
  CHECK(mix.frames() == 1200);
  CHECK(mix.samples[2 * 100] == 0.0f);
  CHECK(mix.samples[2 * 1000] == 0.0f);                       // its first sample: faded in
  CHECK(mix.samples[2 * 1050] == 0.5f);                       // left
  CHECK(mix.samples[2 * 1050 + 1] == 0.0f);                   // right
  CHECK(mix.samples[2 * 550 + 1] == doctest::Approx(0.25));   // half gain
  CHECK(mix.samples[2 * 1150] == 0.0f);                       // after its end
  // Mono: both sides' gains, halved.
  const auto mono = render({{.sound = snd, .fileStart = 0, .from = 0, .to = 1, .left = 1, .right = 1}}, 1000, 0, 1, 1);
  CHECK(mono.channels == 1);
  CHECK(mono.samples[500] == 0.5f);
  // Track gains: 0 dB in the middle is as recorded; -60 is off; a stereo take is balanced.
  CHECK(trackGains(0, 0, 1).first == doctest::Approx(1.0));
  CHECK(trackGains(-60, 0, 1).first == 0.0f);
  CHECK(trackGains(0, 1, 2).first == 0.0f);
  CHECK(trackGains(0, 1, 2).second == 1.0f);
  CHECK(trackGains(-6, 0, 2, -6).first == doctest::Approx(0.251).epsilon(0.01));
}

TEST_CASE("audio tape: a take of another rate renders at its own speed, read between its samples") {
  auto snd = std::make_shared<Sound>();
  snd->rate = 1000;
  snd->channels = 1;
  for (int i = 0; i < 1000; ++i) snd->samples.push_back(static_cast<float>(i) / 1000.0f);  // a ramp
  const auto mix = render({{.sound = snd, .fileStart = 0, .from = 0, .to = 1, .left = 1, .right = 1}}, 2000, 0, 1, 1);
  REQUIRE(mix.frames() == 2000);
  CHECK(mix.samples[1000] == doctest::Approx(0.5).epsilon(0.001));    // half a second in: the ramp's middle
  CHECK(mix.samples[1001] == doctest::Approx(0.5005).epsilon(0.001)); // between two of its samples
}

TEST_CASE("audio tape: a WAV without samples reads as an empty sound") {
  const auto dir = tormix::test::tempPath("tormix-test-empty-wav");
  std::filesystem::create_directories(dir);
  Sound s;
  s.channels = 2;
  s.rate = 48000;
  REQUIRE(saveWav(dir / "empty.wav", s));
  const auto info = wavInfo(dir / "empty.wav");
  REQUIRE(info);
  CHECK(info->frames == 0);
  const auto back = loadWav(dir / "empty.wav");
  REQUIRE(back);
  CHECK(back->frames() == 0);
  std::filesystem::remove_all(dir);
}

TEST_CASE("audio tape: recording with no stream running makes no take and leaves no file") {
  const auto dir = tormix::test::tempPath("tormix-test-no-stream");
  std::filesystem::remove_all(dir);
  AudioTape tape;
  tape.setStream(1000, 0.02);
  tape.setFolder(dir);
  tape.setSources({{.track = "vox", .name = "Vocal", .inputs = {0}}});
  tape.setClock(true, 0.0, 0.0);
  tape.start({"vox"});
  CHECK(tape.stop().empty());
  std::vector<AudioTape::Finished> done;
  for (int i = 0; i < 600 && done.empty(); ++i) {  // the file closes a second after the stop at the latest
    done = tape.takeFinished();
    if (done.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(done.size() == 1);
  CHECK(done[0].error.contains("nothing recorded"));
  CHECK_FALSE(std::filesystem::exists(done[0].path));
  std::filesystem::remove_all(dir);
}

TEST_CASE("audio tape: records inputs to a file, shifted by the latency - plays it back") {
  const auto dir = tormix::test::tempPath("tormix-test-audio-tape");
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
  tape.start({"vox"});
  for (int b = 0; b < 3; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);
  CHECK(tape.takeLevel("vox") == doctest::Approx(0.25));
  const auto written = tape.stop();
  REQUIRE(written.size() == 1);
  CHECK(written[0].file == "Vocal-1.wav");
  CHECK(written[0].fileStart == doctest::Approx(4.99).epsilon(0.001));
  for (int b = 0; b < 3; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);  // past it
  std::vector<AudioTape::Finished> done;
  for (int i = 0; i < 200 && done.empty(); ++i) {
    done = tape.takeFinished();
    if (done.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(done.size() == 1);
  CHECK(done[0].error.empty());
  const auto sound = loadWav(done[0].path);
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
  // Past `to` it's silent; before it, it ends 10 ms early (heard at the right time), fading
  // out over its last 5 ms.
  tape.setClock(true, 5.1, now());
  std::ranges::fill(out, 0.0f);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(out[84 * outCh + 2] == 0.25f);
  CHECK(out[88 * outCh + 2] == doctest::Approx(0.1).epsilon(0.05));  // 2 ms before its end
  CHECK(std::abs(out[90 * outCh + 2]) < 1e-6f);  // silent (the clock moves a hair between calls)
  tape.idle();
  if (!std::getenv("TORMIX_KEEP_ENCODED")) std::filesystem::remove_all(dir);
}

TEST_CASE("audio tape: ARMED keeps the last seconds - a recording starts with what it caught") {
  const auto dir = tormix::test::tempPath("tormix-test-audio-armed");
  std::filesystem::remove_all(dir);
  constexpr int rate = 1000, frames = 100, inCh = 2, outCh = 4;
  AudioTape tape;
  tape.setStream(rate, 0.0);
  tape.setFolder(dir);
  tape.setSources({{.track = "gtr", .name = "Guitar", .inputs = {0}}, {.track = "vox", .name = "Vocal", .inputs = {1}}});
  tape.setArmed({"gtr"}, 5.0);  // only the marked track
  // Its own clock: the blocks come every 0.1 s as from a stream, without waiting for them.
  static std::atomic<double> clock{1000.0};
  tape.useClock(+[] { return clock.load(); });
  const auto now = [] { return clock.load(); };
  // 0.5 s quiet, then 0.5 s playing (each block's samples count up, to see where the file starts).
  std::vector<float> in(inCh * frames), out(outCh * frames);
  const double t0 = now();
  auto wait = [&] { clock = clock + 0.1; };
  auto next = [&] {
    wait();
    tape.process(in.data(), inCh, out.data(), outCh, frames);
  };
  for (int b = 0; b < 10; ++b) {
    for (int f = 0; f < frames; ++f) in[f * inCh] = in[f * inCh + 1] = b < 5 ? 0.0f : 0.1f * static_cast<float>(b - 4);
    next();
  }
  // Where it sounded: from about the middle on, in the marked track only.
  const auto spans = tape.armedSound({"gtr", "vox"}, t0 - 1);
  REQUIRE(spans.size() == 1);
  CHECK(spans[0].second - spans[0].first == doctest::Approx(0.5).epsilon(0.05));
  CHECK(tape.armedSound({"vox"}, t0 - 1).empty());
  CHECK(spans[0].first - t0 == doctest::Approx(0.5).epsilon(0.05));
  // Record, caught from where it began to sound: the file holds those 0.5 s first.
  for (int f = 0; f < frames; ++f) in[f * inCh] = 0.9f;
  wait();
  tape.setClock(true, 20.0, now());
  tape.start({"gtr"}, spans[0].first);
  tape.process(in.data(), inCh, out.data(), outCh, frames);
  const auto written = tape.stop();
  REQUIRE(written.size() == 1);
  CHECK(written[0].fileStart == doctest::Approx(19.5).epsilon(0.002));  // 0.5 s before the start
  for (int b = 0; b < 3; ++b) next();
  std::vector<AudioTape::Finished> done;
  for (int i = 0; i < 200 && done.empty(); ++i) {
    done = tape.takeFinished();
    if (done.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(done.size() == 1);
  CHECK(done[0].error.empty());
  const auto sound = loadWav(done[0].path);
  REQUIRE(sound);
  // The caught half second (0.1 .. 0.5), then the recorded block (0.9); not the quiet before.
  const auto n = sound->frames();
  CHECK(n == doctest::Approx(600).epsilon(0.03));
  CHECK(sound->samples[n - 100] == 0.9f);
  CHECK(sound->samples[n - 101] == 0.5f);
  CHECK(sound->samples[n - 550] == 0.1f);
  CHECK(sound->samples[0] <= 0.1f);
  // Off: nothing kept.
  tape.setArmed({}, 0);
  CHECK(tape.armedSound({"gtr"}, t0 - 1).empty());
  tape.idle();
  std::filesystem::remove_all(dir);
}

TEST_CASE("encode: every export format writes a file a player can read") {
  const auto dir = tormix::test::tempPath("tormix-test-encode");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  Sound s;
  s.rate = 48000;
  s.channels = 2;
  for (int i = 0; i < 48000; ++i) {
    const float v = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
    s.samples.push_back(v);
    s.samples.push_back(-v);
  }
  s.samples[10] = 1.5f;  // over full scale: clipped, not wrapped
  auto head = [](const std::filesystem::path& p, std::size_t n) {
    std::ifstream f(p, std::ios::binary);
    std::string b(n, '\0');
    f.read(b.data(), static_cast<std::streamsize>(n));
    return b;
  };
  for (const auto f : kFormats) {
    const Encoding e{.format = f};
    const auto file = dir / ("t." + extension(f));
    CAPTURE(formatName(e));
    CHECK(encode(file, s, e).empty());
    REQUIRE(std::filesystem::exists(file));
    CHECK(std::filesystem::file_size(file) > 1000);
    const auto h = head(file, 4);
    if (extension(f) == "wav") {
      CHECK(h == "RIFF");
      const auto back = loadWav(file);
      REQUIRE(back);
      CHECK(back->frames() == 48000);
      CHECK(back->samples[10] == doctest::Approx(f == Format::WavFloat ? 1.5 : 1.0).epsilon(0.001));  // float keeps it
      CHECK(back->samples[2 * 100] == doctest::Approx(s.samples[2 * 100]).epsilon(0.001));
    } else if (extension(f) == "flac") {
      CHECK(h == "fLaC");
    } else if (extension(f) == "ogg") {
      CHECK(h == "OggS");
    } else {
      CHECK(static_cast<unsigned char>(h[0]) == 0xFF);  // an MPEG frame
      CHECK((static_cast<unsigned char>(h[1]) & 0xE0) == 0xE0);
      // 320 kbit/s for a second: about 40 KB.
      CHECK(std::filesystem::file_size(file) > 35000);
      CHECK(std::filesystem::file_size(file) < 45000);
    }
  }
  CHECK(encodingFor("a.flac", {.format = Format::Wav16}).format == Format::Flac16);
  CHECK(encodingFor("a.MP3", {}).format == Format::Mp3);
  CHECK(encodingFor("a.wav", {.format = Format::WavFloat}).format == Format::WavFloat);
  CHECK(encodingFor("a.wav", {.format = Format::Ogg}).format == Format::Wav24);
  if (!std::getenv("TORMIX_KEEP_ENCODED")) std::filesystem::remove_all(dir);
}

TEST_CASE("audio tape: the click ticks on the beats, higher on the first - never recorded") {
  constexpr int rate = 8000, frames = 12000, outCh = 4;  // 1.5 s
  AudioTape tape;
  tape.setStream(rate, 0.0);
  tape.setClick({.on = true, .sections = {{.start = 0, .beatSeconds = 0.25, .firstBeat = 0, .beats = 4}}, .gain = 1.0f, .pair = 2});
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  tape.setClock(true, 0.0, now());
  std::vector<float> out(outCh * frames);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  auto energy = [&](double from, double to) {
    float e = 0;
    for (int f = static_cast<int>(from * rate); f < static_cast<int>(to * rate); ++f) e = std::max(e, std::fabs(out[f * outCh + 2]));
    return e;
  };
  CHECK(energy(0.0, 0.03) > 0.3f);    // beat 1, at the start
  CHECK(energy(0.10, 0.24) < 0.01f);  // silent between beats
  CHECK(energy(0.25, 0.28) > 0.2f);   // beat 2
  CHECK(energy(0.25, 0.28) < energy(0.0, 0.03));  // softer than the first
  CHECK(energy(1.0, 1.03) > 0.3f);    // the next bar's first beat
  bool elsewhere = false;
  for (int f = 0; f < frames; ++f) elsewhere |= out[f * outCh + 0] != 0.0f;
  CHECK_FALSE(elsewhere);  // only into its pair
  // Off: nothing.
  tape.setClick({.on = false});
  std::ranges::fill(out, 0.0f);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  CHECK(energy(0.0, 1.0) == 0.0f);
  tape.idle();
}

TEST_CASE("audio tape: the click's first beat sounds when the tape starts on it (record from bar 1)") {
  constexpr int rate = 8000, frames = 800, outCh = 4;  // 0.1 s
  AudioTape tape;
  tape.setStream(rate, 0.02);  // the click runs ahead by half the way out
  tape.setClick({.on = true, .sections = {{.start = 0, .beatSeconds = 0.25, .firstBeat = 0, .beats = 4}}, .gain = 1.0f, .pair = 2});
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  tape.setClock(true, 0.0, now() - 0.004);  // started on beat 1 a few ms before the first block
  std::vector<float> out(outCh * frames);
  tape.process(nullptr, 0, out.data(), outCh, frames);
  float e = 0;
  for (int f = 0; f < 240; ++f) e = std::max(e, std::fabs(out[f * outCh + 2]));
  CHECK(e > 0.3f);
  tape.idle();
}

TEST_CASE("offline: messages play at their own sample - the tail runs until silent") {
  // A fake synth: a note on starts a level of velocity/127 that decays by half every 100
  // frames after its note off.
  struct Synth {
    float level = 0;
    bool held = false;
    int sent = 0;
  } syn;
  OfflinePlayer player{[&](const ShortMessage& m) {
                         ++syn.sent;
                         if ((m.status & 0xF0) == 0x90 && m.data2 > 0) syn.level = m.data2 / 127.0f, syn.held = true;
                         else if ((m.status & 0xF0) == 0x80 || (m.status & 0xF0) == 0x90) syn.held = false;
                       },
                       [&](float* out, int frames) {
                         for (int i = 0; i < frames; ++i) {
                           out[2 * i] += syn.level;
                           out[2 * i + 1] += syn.level;
                           if (!syn.held) syn.level *= std::pow(0.5f, 1.0f / 100.0f);
                         }
                       }};
  const std::vector<TimedMessage> events{
      {0.0101, {0x90, 60, 127}},  // frame 101 at 10 kHz
      {0.05, {0x80, 60, 0}},      // frame 500
      {0.1, {0x90, 64, 0}},       // at the very end: still sent (a release)
      {2.0, {0x90, 62, 100}},     // past the end: left out
  };
  const auto s = renderOffline(player, events, 10000, 0.1, 5);
  CHECK(s.channels == 2);
  CHECK(syn.sent == 3);
  CHECK(s.samples[2 * 100] == 0.0f);
  CHECK(s.samples[2 * 101] == doctest::Approx(1.0f));
  CHECK(s.samples[2 * 499] == doctest::Approx(1.0f));
  CHECK(s.samples[2 * 600] == doctest::Approx(0.5f).epsilon(0.02));
  // Past 0.1 s it goes on until a tenth of a second is below -80 dB: well before 5 s.
  CHECK(s.frames() > 1000);
  CHECK(s.frames() < 4000);
  CHECK(std::fabs(s.samples.back()) < 1e-4f);

  Sound mix;
  mixInto(mix, s, 0.5f);
  mixInto(mix, s, 0.5f);
  CHECK(mix.samples.size() == s.samples.size());
  CHECK(mix.samples[2 * 101] == doctest::Approx(1.0f));
}

namespace {
Sound sine(double hz, double amplitude, double seconds, int channels = 2, unsigned rate = 48000, double phase = 0) {
  Sound s;
  s.rate = rate;
  s.channels = channels;
  const auto frames = static_cast<std::size_t>(seconds * rate);
  s.samples.resize(frames * static_cast<std::size_t>(channels));
  for (std::size_t f = 0; f < frames; ++f)
    for (int c = 0; c < channels; ++c)
      s.samples[f * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] =
          static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(f) / rate + phase));
  return s;
}
}  // namespace

TEST_CASE("loudness: BS.1770 integrated loudness and true peak") {
  // EBU Tech 3341: a 1 kHz stereo sine at -23 dBFS reads -23 LUFS; at 44.1 kHz too.
  const auto a = std::pow(10.0, -23.0 / 20.0);
  REQUIRE(integratedLufs(sine(1000, a, 5)));
  CHECK(*integratedLufs(sine(1000, a, 5)) == doctest::Approx(-23.0).epsilon(0.004));
  CHECK(*integratedLufs(sine(1000, a, 5, 2, 44100)) == doctest::Approx(-23.0).epsilon(0.004));
  // Silence and very short sounds: nothing to measure.
  CHECK_FALSE(integratedLufs(sine(1000, 0, 5)));
  CHECK_FALSE(integratedLufs(sine(1000, a, 0.2)));
  // The gate: a quiet stretch doesn't pull the reading down (ungated it reads -26; the blocks
  // across the edge count a little).
  auto gated = sine(1000, a, 5);
  auto quiet = sine(1000, a / 1000, 5);
  gated.samples.insert(gated.samples.end(), quiet.samples.begin(), quiet.samples.end());
  CHECK(*integratedLufs(gated) == doctest::Approx(-23.0).epsilon(0.01));
  // True peak: a quarter-rate sine sampled between its crests (-3 dB samples) still peaks at 0.
  const auto tp = sine(12000, 1.0, 1, 2, 48000, std::numbers::pi / 4);
  float sampled = 0;
  for (float v : tp.samples) sampled = std::max(sampled, std::fabs(v));
  CHECK(20 * std::log10(sampled) == doctest::Approx(-3.01).epsilon(0.01));
  CHECK(truePeakDb(tp) == doctest::Approx(0.0).epsilon(0.2));
}

TEST_CASE("loudness: to a target, the limiter only where peaks pass -1 dBTP") {
  // Quiet and clean: a plain gain to -14 LUFS, no limiting.
  auto s = sine(440, 0.05, 5);
  auto r = toLoudness(s, -14.0);
  REQUIRE(r.after);
  CHECK(*r.after == doctest::Approx(-14.0).epsilon(0.01));
  CHECK_FALSE(r.limited);
  CHECK(r.peakDb <= -1.0);
  // With peaks: a sine with a short burst far above it. The burst is limited, the rest keeps
  // its gain, the reading reaches the target, nothing passes -1 dBTP.
  auto p = sine(440, 0.05, 6);
  for (std::size_t f = 48000 * 3; f < 48000 * 3 + 480; ++f) p.samples[2 * f] = p.samples[2 * f + 1] = 0.9f;
  r = toLoudness(p, -14.0);
  CHECK(r.limited);
  REQUIRE(r.after);
  CHECK(*r.after == doctest::Approx(-14.0).epsilon(0.01));
  CHECK(r.peakDb <= -0.99);
  CHECK(truePeakDb(p) <= -0.99);
  // Silence stays silence.
  auto z = sine(440, 0, 2);
  r = toLoudness(z, -14.0);
  CHECK_FALSE(r.after);
  CHECK(std::ranges::all_of(z.samples, [](float v) { return v == 0.0f; }));
  // Measuring only changes nothing.
  const auto m = measureLoudness(sine(1000, std::pow(10.0, -23.0 / 20.0), 3));
  CHECK(m.gainDb == 0);
  CHECK(*m.after == doctest::Approx(-23.0).epsilon(0.004));
}

TEST_CASE("audio tape: an interrupted stream leaves silence in its place - a new rate doesn't change the take's") {
  const auto dir = tormix::test::tempPath("tormix-test-audio-tape-gap");
  std::filesystem::remove_all(dir);
  static std::atomic<double> clock{100.0};
  std::string error;
  {
    AudioTape tape;
    tape.useClock(+[] { return clock.load(); });
    tape.setStream(1000, 0.0);
    tape.setFolder(dir);
    tape.setSources({{.track = "vox", .name = "Vocal", .inputs = {0, 1}}});
    tape.setClock(true, 0.0, clock);
    tape.start({"vox"});
    auto run = [&](int blocks, int frames, double rate, float level) {
      std::vector<float> in(2 * static_cast<std::size_t>(frames), level), out(in.size());
      for (int b = 0; b < blocks; ++b) {
        clock = clock + frames / rate;
        tape.process(in.data(), 2, out.data(), 2, frames);
      }
    };
    run(100, 10, 1000, 0.25f);
    clock = clock + 0.03;  // a block a little late: nothing is missing
    run(1, 10, 1000, 0.25f);
    clock = clock - 0.03;
    run(99, 10, 1000, 0.25f);
    clock = clock + 3.0;  // gone for 3 s
    tape.setStream(2000, 0.0);
    run(100, 20, 2000, 0.5f);
    REQUIRE(tape.stop().size() == 1);
    clock = clock + 2.0;
    for (int i = 0; i < 400 && error.empty(); ++i) {
      for (const auto& f : tape.takeFinished()) error = f.error;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  CHECK(error.contains("3.0 s of silence where the audio stream was interrupted"));
  const auto sound = loadWav(dir / "Vocal-1.wav");
  REQUIRE(sound);
  CHECK(sound->rate == 1000);
  CHECK(sound->channels == 2);
  CHECK(std::abs(static_cast<double>(sound->frames()) - 6000) <= 35);  // 2 s, 3 s of silence, 1 s
  CHECK(sound->samples[2 * 1990] == 0.25f);
  CHECK(sound->samples[2 * 2010] == 0.0f);
  CHECK(sound->samples[2 * 4950] == 0.0f);
  CHECK(sound->samples[2 * 5050] == 0.5f);
  CHECK(sound->samples[2 * 5050 + 1] == 0.5f);
  std::filesystem::remove_all(dir);
}

TEST_CASE("audio tape: closing the tape while recording keeps everything in the file") {
  const auto dir = tormix::test::tempPath("tormix-test-audio-tape-quit");
  std::filesystem::remove_all(dir);
  constexpr int rate = 1000, frames = 100, inCh = 4, outCh = 6;
  {
    AudioTape tape;
    tape.setStream(rate, 0.0);
    tape.setFolder(dir);
    tape.setSources({{.track = "vox", .name = "Vocal", .inputs = {2}}});
    std::vector<float> in(inCh * frames), out(outCh * frames);
    for (int f = 0; f < frames; ++f) in[f * inCh + 2] = 0.5f;
    const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    tape.setClock(true, 1.0, now());
    tape.start({"vox"});
    for (int b = 0; b < 5; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);
  }  // quit while recording: no stop()
  const auto sound = loadWav(dir / "Vocal-1.wav");
  REQUIRE(sound);
  CHECK(sound->frames() == 500);
  CHECK(sound->samples.back() == 0.5f);
  std::filesystem::remove_all(dir);
}

TEST_CASE("audio tape: a recording started while one runs finishes the first - stop() returns both") {
  const auto dir = tormix::test::tempPath("tormix-test-audio-tape-restart");
  std::filesystem::remove_all(dir);
  constexpr int rate = 1000, frames = 100, inCh = 4, outCh = 6;
  std::vector<AudioTape::Written> written;
  {
    AudioTape tape;
    tape.setStream(rate, 0.0);
    tape.setFolder(dir);
    tape.setSources({{.track = "vox", .name = "Vocal", .inputs = {2}}});
    std::vector<float> in(inCh * frames), out(outCh * frames);
    for (int f = 0; f < frames; ++f) in[f * inCh + 2] = 0.5f;
    const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    tape.setClock(true, 1.0, now());
    tape.start({"vox"});
    for (int b = 0; b < 3; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);
    tape.start({"vox"});
    for (int b = 0; b < 4; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);
    written = tape.stop();
    for (int b = 0; b < 3; ++b) tape.process(in.data(), inCh, out.data(), outCh, frames);
  }
  REQUIRE(written.size() == 2);
  CHECK(written[0].file == "Vocal-1.wav");
  CHECK(written[1].file == "Vocal-2.wav");
  const auto first = loadWav(dir / "Vocal-1.wav");
  const auto second = loadWav(dir / "Vocal-2.wav");
  REQUIRE(first);
  REQUIRE(second);
  CHECK(first->frames() >= 300);
  CHECK(second->frames() >= 400);
  std::filesystem::remove_all(dir);
}

TEST_CASE("wav: a file cut short while being written reads to its end - RF64 reads") {
  const auto dir = tormix::test::tempPath("tormix-test-wav-read");
  std::filesystem::create_directories(dir);
  Sound s;
  s.channels = 2;
  s.rate = 48000;
  s.samples = {0.1f, -0.1f, 0.2f, -0.2f, 0.3f, -0.3f};
  REQUIRE(saveWav(dir / "a.wav", s));
  auto bytes = [&] {
    std::ifstream in(dir / "a.wav", std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }();
  REQUIRE(bytes.size() == 80 + 24);
  auto write = [&](const char* name, const std::vector<char>& b) {
    std::ofstream out(dir / name, std::ios::binary);
    out.write(b.data(), static_cast<std::streamsize>(b.size()));
  };
  // As left by a crash: the sizes still 0 (data at bytes 76..79).
  auto crashed = bytes;
  std::fill(crashed.begin() + 76, crashed.begin() + 80, '\0');
  write("crashed.wav", crashed);
  const auto c = loadWav(dir / "crashed.wav");
  REQUIRE(c);
  CHECK(c->samples == s.samples);
  REQUIRE(wavInfo(dir / "crashed.wav"));
  CHECK(wavInfo(dir / "crashed.wav")->frames == 3);
  // RF64: the sizes in ds64 (bytes 12..47), 0xFFFFFFFF in the RIFF and data headers.
  auto rf = bytes;
  std::memcpy(rf.data(), "RF64", 4);
  std::fill(rf.begin() + 4, rf.begin() + 8, '\xFF');
  std::memcpy(rf.data() + 12, "ds64", 4);
  rf[28] = 24;  // data size, low byte
  std::fill(rf.begin() + 76, rf.begin() + 80, '\xFF');
  write("rf64.wav", rf);
  const auto r = loadWav(dir / "rf64.wav");
  REQUIRE(r);
  CHECK(r->samples == s.samples);
  REQUIRE(wavInfo(dir / "rf64.wav"));
  CHECK(wavInfo(dir / "rf64.wav")->frames == 3);
  std::filesystem::remove_all(dir);
}

namespace {

// A .vstpreset as plug-ins and Cubase write them: header, chunks, the chunk list at the end.
std::string vstpreset(const std::vector<std::pair<std::string, std::string>>& chunks) {
  auto le = [](std::string& s, std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) s += static_cast<char>((v >> (8 * i)) & 0xFF);
  };
  std::string f = "VST3";
  le(f, 1, 4);
  f += "82B1BA7F65394AE1A7E1BE7DEEAE58BB";
  const std::size_t listAt = f.size();
  le(f, 0, 8);  // the list's offset, filled in below
  std::vector<std::pair<std::size_t, std::size_t>> where;
  for (const auto& [id, data] : chunks) {
    where.emplace_back(f.size(), data.size());
    f += data;
  }
  const std::uint64_t list = f.size();
  for (int i = 0; i < 8; ++i) f[listAt + static_cast<std::size_t>(i)] = static_cast<char>((list >> (8 * i)) & 0xFF);
  f += "List";
  le(f, chunks.size(), 4);
  for (std::size_t i = 0; i < chunks.size(); ++i) {
    f += chunks[i].first;
    le(f, where[i].first, 8);
    le(f, where[i].second, 8);
  }
  return f;
}

}  // namespace

TEST_CASE("presets: a .vstpreset's tags (as Cubase's MediaBay shows them) - not one: none") {
  const std::string info = R"(<?xml version="1.0" encoding="utf-8"?>
<MetaInfo>
	<Attribute id="MediaType" value="VstPreset" type="string" flags="writeProtected"/>
	<Attribute id="MusicalCategory" value="Piano" type="string" flags=""/>
	<Attribute id="MusicalCharacter" value="Acoustic|Bright" type="string" flags=""/>
	<Attribute id="MusicalInstrument" value="Piano|A. Piano" type="string" flags=""/>
	<Attribute id="MusicalStyle" value="Rock &amp; Pop" type="string" flags=""/>
</MetaInfo>)";
  const auto file = vstpreset({{"Comp", std::string(100, 'x')}, {"Cont", "abc"}, {"Info", info}});
  const auto i = tormix::audio::presetInfo(tormix::platform::asBytes(file));
  CHECK(i.category == "Piano");
  CHECK(i.instrument == "A. Piano");
  CHECK(i.character == "Acoustic, Bright");
  CHECK(i.style == "Rock & Pop");
  CHECK(tormix::audio::presetInfo(tormix::platform::asBytes(vstpreset({{"Comp", "x"}}))).empty());
  CHECK(tormix::audio::presetInfo(tormix::platform::asBytes(std::string("not a preset at all, but long enough to read a header"))).empty());
  std::string cut = file;
  cut.resize(60);  // its chunk list gone
  CHECK(tormix::audio::presetInfo(tormix::platform::asBytes(cut)).empty());
}

TEST_CASE("presets: the sound's name in a D16 plug-in's saved state - edited marked, others none") {
  const std::string d16 =
      R"(VC2!<?xml version="1.0" encoding="UTF-8"?> <PluginState application="Phoscyon 2"><ProcessingQuality><Preset><Parameters/></Preset>)"
      R"(</ProcessingQuality><ParametersState><Preset name="*Funky Riff 1" version="2.1.0" author="Sebastian Bachli&#324;ski / D16"><Parameters>)"
      R"(<param name="Synthesis Preset" value="*Electric Guitar"/></Parameters></Preset></ParametersState></PluginState>)";
  CHECK(tormix::audio::stateSoundName(tormix::platform::asBytes(vstpreset({{"Comp", d16}, {"Cont", ""}}))) == "Funky Riff 1 *");
  std::string clean = d16;
  clean.replace(clean.find("*Funky"), 1, "");
  CHECK(tormix::audio::stateSoundName(tormix::platform::asBytes(vstpreset({{"Comp", clean}}))) == "Funky Riff 1");
  std::string init = d16;
  init.replace(init.find("*Funky Riff 1"), 13, "- Init -");
  CHECK(tormix::audio::stateSoundName(tormix::platform::asBytes(vstpreset({{"Comp", init}}))).empty());
  CHECK(tormix::audio::stateSoundName(tormix::platform::asBytes(vstpreset({{"Comp", std::string(500, '\x01')}}))).empty());
}

TEST_CASE("presets: the programs in HALion Sonic's slots, from its packed saved state") {
  // Its state: a small header, then zlib; inside, fields as key\0, type (2), length (4), text\0 + BOM.
  auto str = [](std::string_view key, std::string_view value) {
    std::string f(key);
    f += '\0';
    f += std::string("\x08\x00", 2);
    const auto n = static_cast<std::uint32_t>(value.size() + 4);  // its 0 and a byte order mark, as HALion writes
    for (int i = 0; i < 4; ++i) f += static_cast<char>((n >> (8 * i)) & 0xff);
    f += value;
    f += std::string("\0\xef\xbb\xbf", 4);
    return f;
  };
  std::string state = "busses" + str("name", "Program-Bus") + std::string("\0slots\0", 7);
  state += str("name", "Slot 1") + "attributes" + str("FilePath", "vstsound://EAD4/VST3 Presets/HALion Sonic/Program/Big Beast.vstpreset");
  state += str("name", "Slot 2");  // empty
  state += str("name", "Slot 3") + str("FilePath", "/Users/x/Documents/My Pad.vstpreset");
  uLongf packedSize = compressBound(static_cast<uLong>(state.size()));
  std::string packed(packedSize, '\0');
  REQUIRE(compress(reinterpret_cast<Bytef*>(packed.data()), &packedSize, reinterpret_cast<const Bytef*>(state.data()),
                   static_cast<uLong>(state.size())) == Z_OK);
  packed.resize(packedSize);
  const auto file = vstpreset({{"Comp", std::string("\x00\x00\x00\x38\x03\x00\x00\x20", 8) + packed}, {"Cont", ""}});
  const auto sounds = tormix::audio::stateSounds(tormix::platform::asBytes(file));
  REQUIRE(sounds.slots.size() == 16);
  CHECK(sounds.forChannel(1) == "Big Beast");
  CHECK(sounds.forChannel(2).empty());
  CHECK(sounds.forChannel(3) == "My Pad");
  CHECK(sounds.forChannel(16).empty());
  CHECK_FALSE(sounds.empty());
  // Not packed, or a D16 state: no slots.
  CHECK(tormix::audio::stateSounds(tormix::platform::asBytes(vstpreset({{"Comp", std::string(500, '\x01')}}))).empty());
}

TEST_CASE("audio devices: twins get numbers - the first keeps its name") {
  std::vector<std::string> names{"HDA NVidia (HDMI 0)", "HDA NVidia (HDMI 1)", "HDA NVidia (HDMI 0)", "Jabra", "HDA NVidia (HDMI 0)"};
  tormix::audio::numberTwins(names);
  CHECK(names == std::vector<std::string>{"HDA NVidia (HDMI 0)", "HDA NVidia (HDMI 1)", "HDA NVidia (HDMI 0) #2", "Jabra",
                                          "HDA NVidia (HDMI 0) #3"});
}
