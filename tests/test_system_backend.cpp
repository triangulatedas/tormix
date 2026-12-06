#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "tormix/audio/soft_mixer.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/system/system_backend.hpp"
#include "temp_dir.hpp"
#include "wait_event.hpp"

using namespace tormix;

namespace {
// Two inputs and four outputs: strips In 1, In 2, Play 1..4; mixes Main (1/2) and Out 3/4.
system::DeviceShape shape() { return {"Maker: Box", "Box", "uid", {"Mic", ""}, {"", "", "", ""}}; }

void apply(audio::SoftMixer& mx, const system::Gains& g) {
  mx.setMixing(g.mixing);
  for (std::size_t k = 0; k < g.channel.size(); ++k) {
    mx.setMixGain(static_cast<int>(k), g.mix[k]);
    for (std::size_t c = 0; c < g.channel[k].size(); ++c)
      mx.setGain(static_cast<int>(k), static_cast<int>(c), g.channel[k][c].first, g.channel[k][c].second);
  }
}

// Runs a few blocks (gains glide over a block) and returns the last.
std::vector<float> run(audio::SoftMixer& mx, const std::vector<float>& in, const std::vector<float>& play, int frames) {
  std::vector<float> out(static_cast<std::size_t>(frames) * 4, 0.0f);
  for (int i = 0; i < 3; ++i) mx.process(in.data(), 2, play.data(), out.data(), 4, frames);
  return out;
}

void set(DeviceModel& m, const std::string& id, float v) { m.find(id)->value = v; }
}  // namespace

TEST_CASE("system: a device's model: its inputs by name, a playback channel per output, a mix per pair") {
  const auto m = system::makeSystemModel(shape());
  CHECK(m.info.id == "system-maker-box");
  CHECK(m.info.name == "Box");
  REQUIRE(m.inputs.size() == 6);
  CHECK(m.inputs[0].hardwareLabel == "Mic");
  CHECK(m.inputs[1].hardwareLabel == "In 2");
  CHECK(m.inputs[2].hardwareLabel == "Play 1");
  CHECK(m.inputs[2].kind == ChannelKind::Playback);
  CHECK(m.inputs[2].stereoPartner == 4);  // playback pairs start linked
  CHECK_FALSE(m.inputs[0].stereoPartner);
  REQUIRE(m.mixes.size() == 2);
  CHECK(m.mixes[0].id == "main");
  CHECK(m.mixes[1].hardwareLabel == "Out 3/4");
  CHECK(m.find("input.1.trim"));
  CHECK_FALSE(m.find("input.3.trim"));  // playback has none
  CHECK(system::systemDeviceId("Roland: INTEGRA-7 48kHz") == "system-roland-integra-7-48khz");
}

TEST_CASE("system: at first the mixer plays what Tormix plays on the outputs of its number, and no input") {
  auto m = system::makeSystemModel(shape());
  audio::SoftMixer mx(2, 4);
  apply(mx, system::gainsOf(m, 2));
  constexpr int frames = 64;
  std::vector<float> in(frames * 2, 0.5f), play(frames * 4);
  for (int i = 0; i < frames; ++i)
    for (int c = 0; c < 4; ++c) play[static_cast<std::size_t>(i * 4 + c)] = 0.1f * static_cast<float>(c + 1);
  const auto out = run(mx, in, play, frames);
  for (int c = 0; c < 4; ++c) CHECK(out[static_cast<std::size_t>((frames - 1) * 4 + c)] == doctest::Approx(0.1f * static_cast<float>(c + 1)));
}

TEST_CASE("system: faders, pan, mute, solo and the mix level") {
  auto m = system::makeSystemModel(shape());
  constexpr int frames = 32;
  std::vector<float> in(frames * 2), play(frames * 4, 0.0f);
  for (int i = 0; i < frames; ++i) in[static_cast<std::size_t>(i * 2)] = 1.0f, in[static_cast<std::size_t>(i * 2 + 1)] = 0.5f;
  const float zero = static_cast<float>(dbToFader(0.0));
  set(m, "mix.main.input.1.level", zero);  // In 1 into Main, centred: -3 dB each side
  {
    audio::SoftMixer mx(2, 4);
    apply(mx, system::gainsOf(m, 2));
    const auto out = run(mx, in, play, frames);
    CHECK(out[(frames - 1) * 4 + 0] == doctest::Approx(std::sqrt(0.5f)).epsilon(0.001));
    CHECK(out[(frames - 1) * 4 + 1] == doctest::Approx(std::sqrt(0.5f)).epsilon(0.001));
    CHECK(out[(frames - 1) * 4 + 2] == 0.0f);  // not in the aux mix
  }
  set(m, "mix.main.input.1.pan", 0.0f);  // hard left
  set(m, "mix.main.input.2.level", zero);
  set(m, "mix.main.input.2.solo", 1.0f);  // solo In 2: In 1 goes from Main
  {
    audio::SoftMixer mx(2, 4);
    apply(mx, system::gainsOf(m, 2));
    const auto out = run(mx, in, play, frames);
    CHECK(out[(frames - 1) * 4 + 0] == doctest::Approx(0.5f * std::sqrt(0.5f)).epsilon(0.001));
  }
  set(m, "mix.main.input.2.solo", 0.0f);
  set(m, "mix.main.input.2.mute", 1.0f);
  set(m, "mix.main.level", static_cast<float>(dbToFader(-6.0)));
  {
    audio::SoftMixer mx(2, 4);
    apply(mx, system::gainsOf(m, 2));
    const auto out = run(mx, in, play, frames);
    CHECK(out[(frames - 1) * 4 + 0] == doctest::Approx(std::pow(10.0, -6.0 / 20.0)).epsilon(0.01));  // In 1 hard left, -6 dB
    CHECK(out[(frames - 1) * 4 + 1] == 0.0f);
  }
  set(m, "device.mute", 1.0f);
  CHECK(system::gainsOf(m, 2).mix[0] == 0.0f);
}

TEST_CASE("system: without monitoring the inputs are only metered - without mixing Tormix plays straight out") {
  auto m = system::makeSystemModel(shape());
  set(m, "mix.main.input.1.level", static_cast<float>(dbToFader(0.0)));
  audio::SoftMixer mx(2, 4);
  apply(mx, system::gainsOf(m, 2));
  mx.setMonitorInputs(false);
  constexpr int frames = 16;
  std::vector<float> in(frames * 2, 0.25f), play(frames * 4, 0.0f);
  auto out = run(mx, in, play, frames);
  CHECK(out[(frames - 1) * 4] == 0.0f);
  CHECK(mx.takeChannelPeak(0) == doctest::Approx(0.25f));
  set(m, "device.mixInTormix", 0.0f);
  apply(mx, system::gainsOf(m, 2));
  std::fill(play.begin(), play.end(), 0.3f);
  out = run(mx, in, play, frames);
  CHECK(out[5] == doctest::Approx(0.3f));
}

TEST_CASE("system: the Notepad-8FX: its USB source, and In 1/2 blocked while it sends the main mix") {
  auto m = system::makeSystemModel({"Soundcraft: Notepad-8FX", "Notepad-8FX", "uid", {"Analogue 1", "Analogue 2"}, {"", ""}});
  const auto* src = m.find("device.usbSource");
  REQUIRE(src);
  REQUIRE(src->info.enumLabels.size() == 4);
  CHECK(src->info.enumLabels[0] == "Mix L+R to In 1/2");  // the factory setting, first
  CHECK(src->info.group == "Device");
  // At first (the main mix, with what Tormix plays in it): In 1/2 blocked, silent at any fader.
  const auto* blocked = m.find("input.1.blocked");
  REQUIRE(blocked);
  CHECK(blocked->info.readOnly);
  CHECK_FALSE(std::get<std::string>(blocked->value).empty());
  set(m, "mix.main.input.1.level", static_cast<float>(dbToFader(0.0)));
  CHECK(system::gainsOf(m, 2).channel[0][0].first == 0.0f);
  // Another source: heard.
  m.find("input.1.blocked")->value = std::string{};
  CHECK(system::gainsOf(m, 2).channel[0][0].first > 0.5f);
  // Other devices have neither.
  CHECK_FALSE(system::makeSystemModel(shape()).find("device.usbSource"));
  CHECK_FALSE(system::makeSystemModel(shape()).find("input.1.blocked"));
  // Windows names it after its endpoint.
  CHECK(system::makeSystemModel({"Speakers (Notepad-8FX)", "Notepad-8FX", "uid", {"", ""}, {"", ""}}).find("device.usbSource"));
}

TEST_CASE("system: the INTEGRA-7's inputs carry its own output: always blocked") {
  auto m = system::makeSystemModel({"Roland: INTEGRA-7 48kHz", "INTEGRA-7 48kHz", "uid", {"", ""}, {"", ""}});
  for (const int n : {1, 2}) {
    const auto* b = m.find(std::format("input.{}.blocked", n));
    REQUIRE(b);
    CHECK_FALSE(std::get<std::string>(b->value).empty());
  }
  CHECK_FALSE(m.find("device.usbSource"));
  set(m, "mix.main.input.1.level", static_cast<float>(dbToFader(0.0)));
  CHECK(system::gainsOf(m, 2).channel[0][0].first == 0.0f);
  CHECK(system::gainsOf(m, 2).channel[0][2].first > 0.5f);  // Play 1 still plays
  // Windows names it after its endpoint.
  CHECK(system::makeSystemModel({"OUT (INTEGRA-7)", "INTEGRA-7", "uid", {"", ""}, {"", ""}}).find("input.1.blocked"));
}

TEST_CASE("system backend: without its device, set and scenes say so - no device named is refused") {
  CHECK(system::createSystemBackend({})->start().error().code == Error::Code::InvalidArgument);
  auto b = system::createSystemBackend({.device = "Tormix test: a device that isn't there"});
  CHECK(b->name() == "system");
  REQUIRE(b->start());
  std::vector<BackendEvent> seen;
  const auto warn = tormix::test::waitEvent<LogEvent>(*b, seen);
  REQUIRE(warn);
  CHECK(warn->message.find("isn't connected") != std::string::npos);
  CHECK(b->set("", "mix.main.level", 0.5f).error().code == Error::Code::NotConnected);
  CHECK(b->storeScene("A").error().code == Error::Code::NotConnected);
  CHECK(b->recallScene("A").error().code == Error::Code::NotConnected);
  CHECK(b->deleteScene("A").error().code == Error::Code::NotConnected);
  b->stop();
  b->stop();  // twice is fine
}

// On a real interface (it plays nothing but the silence of its mixer): opt in with the device's
// name, as `tormix-cli` lists it, e.g. TORMIX_TEST_SYSTEM_DEVICE="Apple Inc.: MacBook Pro Speakers".
TEST_CASE("system backend: set on a real device - links, refusals, saved state" *
          doctest::skip(std::getenv("TORMIX_TEST_SYSTEM_DEVICE") == nullptr)) {
  const std::string device = std::getenv("TORMIX_TEST_SYSTEM_DEVICE");
  const auto dir = tormix::test::tempPath("tormix-test-system-state");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  // A broken state file from before: ignored, not a crash.
  { std::ofstream(dir / (system::systemDeviceId(device) + ".json")) << R"({"params": [1], "scenes": {"x": 5, "y": [1]}})"; }

  auto b = system::createSystemBackend({.device = device, .stateDir = dir});
  REQUIRE(b->start());
  std::vector<BackendEvent> seen;
  const auto connected = tormix::test::waitEvent<ConnectedEvent>(*b, seen, std::chrono::seconds(5));
  REQUIRE(connected);
  const auto& m = connected->model;
  const auto id = m.info.id;
  CHECK(id == system::systemDeviceId(device));
  const auto play = std::ranges::find(m.inputs, ChannelKind::Playback, &Channel::kind);
  REQUIRE(play != m.inputs.end());
  const int p1 = play->number;
  REQUIRE(play->stereoPartner == p1 + 1);  // playback pairs start linked

  // A linked pair's fader moves both; pan doesn't.
  REQUIRE(b->set(id, std::format("mix.main.input.{}.level", p1), 0.25f));
  const auto partner = tormix::test::waitEvent<ValueChangedEvent>(*b, seen, [&](const ValueChangedEvent& e) {
    return e.paramId == std::format("mix.main.input.{}.level", p1 + 1);
  });
  REQUIRE(partner);
  CHECK(std::get<float>(partner->value) == doctest::Approx(0.25f));
  // Clamped to 0..1.
  REQUIRE(b->set("", std::format("mix.main.input.{}.mute", p1), 7.0f));
  CHECK(tormix::test::waitEvent<ValueChangedEvent>(*b, seen, [&](const ValueChangedEvent& e) {
    return e.paramId == std::format("mix.main.input.{}.mute", p1) && std::get<float>(e.value) == 1.0f;
  }));
  // Unlinking: both channels unlinked and centred.
  REQUIRE(b->set(id, std::format("input.{}.link", p1), 0.0f));
  CHECK(tormix::test::waitEvent<ValueChangedEvent>(*b, seen, [&](const ValueChangedEvent& e) {
    return e.paramId == std::format("input.{}.link", p1 + 1) && std::get<float>(e.value) == 0.0f;
  }));
  CHECK(tormix::test::waitEvent<ValueChangedEvent>(*b, seen, [&](const ValueChangedEvent& e) {
    return e.paramId == std::format("mix.main.input.{}.pan", p1) && std::get<float>(e.value) == 0.5f;
  }));

  CHECK(b->set(id, "device.latency", std::string("0")).error().code == Error::Code::InvalidArgument);  // read-only
  CHECK(b->set(id, "mix.main.level", std::string("loud")).error().code == Error::Code::InvalidArgument);  // a value of another kind
  CHECK(b->set(id, "no.such.param", 0.5f).error().code == Error::Code::NotFound);
  CHECK(b->set("system-another", "mix.main.level", 0.5f).error().code == Error::Code::NotFound);

  REQUIRE(b->storeScene("Test"));
  CHECK(tormix::test::waitEvent<SceneEvent>(*b, seen));
  b->stop();  // saves what changed
  const auto state = tormix::platform::readFile(dir / (system::systemDeviceId(device) + ".json"));
  REQUIRE(state);
  CHECK(state->find("\"Test\"") != std::string::npos);
  CHECK(state->find(std::format("mix.main.input.{}.level", p1)) != std::string::npos);
  std::filesystem::remove_all(dir);
}
