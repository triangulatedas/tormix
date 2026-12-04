// A real VST3 instrument, and the rack playing it while instruments come and go. No plug-in
// ships with the tests, so these run only when one is named:
//   TORMIX_TEST_VST3=/Library/Audio/Plug-Ins/VST3/Steinberg/Retrologue.vst3 [TORMIX_TEST_VST3_CLASS=<32 hex>]
//   TORMIX_TEST_AUDIO_DEVICE="SAM: LS49AG95" (the rack's output; default: the system output)
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "tormix/audio/instrument.hpp"
#include "tormix/audio/rack.hpp"

using namespace tormix::audio;

namespace {

const char* env(const char* name) {
  const char* v = std::getenv(name);
  return v && *v ? v : nullptr;
}
bool noPlugin() { return env("TORMIX_TEST_VST3") == nullptr; }
std::string classId() { return env("TORMIX_TEST_VST3_CLASS") ? env("TORMIX_TEST_VST3_CLASS") : ""; }

}  // namespace

TEST_CASE("instrument: process renders into its pair only, MIDI in, nothing failed" * doctest::skip(noPlugin())) {
  constexpr int kFrames = 256, kChannels = 4;
  auto loaded = Instrument::load(env("TORMIX_TEST_VST3"), classId(), 48000.0, kFrames, true);
  REQUIRE_MESSAGE(loaded, (loaded ? std::string() : loaded.error()));
  auto& inst = **loaded;
  MESSAGE("instrument: ", inst.vendor(), " ", inst.name());
  CHECK(inst.outputChannels() >= 1);
  const std::uint8_t sysex[]{0xF0, 0x41, 0xF7};
  CHECK_FALSE(inst.send(sysex));  // not a channel message
  const std::uint8_t on[]{0x90, 60, 110}, off[]{0x80, 60, 0};

  std::vector<float> out(static_cast<std::size_t>(kFrames * kChannels));
  float outside = 0.0f;
  auto render = [&](int blocks) {
    for (int i = 0; i < blocks; ++i) {
      std::ranges::fill(out, 0.0f);
      inst.process(out.data(), kChannels, kFrames, 2);  // into 3/4
      for (int f = 0; f < kFrames; ++f)
        for (int c : {0, 1}) outside = std::max(outside, std::abs(out[static_cast<std::size_t>(f * kChannels + c)]));
    }
  };
  render(20);  // settle (some load their sounds on the first blocks)
  (void)inst.takePeak();
  REQUIRE(inst.send(on));
  render(100);  // ~0.5 s
  CHECK(inst.notesIn() == 1);
  const float peak = inst.takePeak();
  WARN_MESSAGE(peak > 0.0f, "silent: this plug-in may need a preset to make a sound");
  REQUIRE(inst.send(off));
  render(20);
  inst.skip();  // a block it isn't processed in: its MIDI is dropped, nothing held after
  REQUIRE(inst.send(on));
  inst.skip();
  render(20);
  inst.panic();
  render(400);  // let tails die
  CHECK(outside == 0.0f);  // never into 1/2
  CHECK(inst.failed() == 0);
  CHECK(inst.dropped() == 0);
}

TEST_CASE("rack: instruments added and removed while the audio runs" * doctest::skip(noPlugin())) {
  Rack rack;
  Output::Settings settings;
  if (const char* d = env("TORMIX_TEST_AUDIO_DEVICE")) settings.device = d;
  settings.bufferFrames = 256;
  if (auto r = rack.open(settings); !r) {
    MESSAGE("no audio output to test with: ", r.error());
    return;
  }
  REQUIRE(rack.output().isOpen());
  const Rack::Spec a{.id = "a", .file = env("TORMIX_TEST_VST3"), .classId = classId(), .pair = 0};
  auto b = a;
  b.id = "b";
  b.pair = 2;

  const std::uint8_t on[]{0x90, 60, 1}, off[]{0x80, 60, 0};  // velocity 1: next to silent
  rack.setLevelDb(-60.0);
  // The MIDI thread keeps sending to both while the main thread changes the rack.
  std::atomic<bool> stop{false};
  std::jthread midi([&] {
    while (!stop) {
      rack.send("a", on);
      rack.send("b", on);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      rack.send("a", off);
      rack.send("b", off);
    }
  });
  for (int round = 0; round < 3; ++round) {
    CAPTURE(round);
    REQUIRE(rack.add(a));
    REQUIRE(rack.add(b));
    CHECK(rack.has("a"));
    CHECK(rack.ids() == std::vector<std::string>{"a", "b"});
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    rack.setPair("a", 2);
    REQUIRE(rack.add(a));  // replaced in place
    rack.remove("b");
    CHECK_FALSE(rack.has("b"));
    rack.idle();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    rack.remove("a");
    CHECK(rack.ids().empty());
  }
  rack.remove("never there");
  stop = true;
  midi.join();
  rack.panic();
  rack.close();
  CHECK_FALSE(rack.output().isOpen());
}
