#include <doctest/doctest.h>
#include "tormix/platform/files.hpp"
#include <cmath>

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <utility>

#include "temp_dir.hpp"
#include "tormix/backends/registry.hpp"
#include "tormix/flow8/flow8_backend.hpp"
#include "tormix/mixer/taper.hpp"
#include "wait_event.hpp"

using namespace tormix;
using namespace tormix::flow8;
using namespace std::chrono_literals;

namespace {

// A FLOW 8 that records what it is sent.
struct SimState {
  std::mutex m;
  std::vector<Bytes> sent;
  std::atomic<bool> plugged = true;
  std::vector<Bytes> take() {
    std::scoped_lock lock(m);
    return std::exchange(sent, {});
  }
};

struct SimLink final : Link {
  explicit SimLink(std::shared_ptr<SimState> s) : s_(std::move(s)) {}
  bool send(const Bytes& b) override {
    std::scoped_lock lock(s_->m);
    s_->sent.push_back(b);
    return true;
  }
  bool present() override { return s_->plugged; }
  std::shared_ptr<SimState> s_;
};

Opener simOpener(std::shared_ptr<SimState> s) {
  return [s]() -> std::expected<std::unique_ptr<Link>, std::string> {
    if (!s->plugged) return std::unexpected("no FLOW 8 MIDI port");
    return std::make_unique<SimLink>(s);
  };
}

constexpr Timings kFast{.retry = 10ms, .check = 10ms, .save = 10ms, .gap = 0us};

std::vector<Bytes> waitSent(SimState& s, std::size_t count) {
  std::vector<Bytes> out;
  for (int i = 0; i < 300 && out.size() < count; ++i) {
    for (auto& b : s.take()) out.push_back(std::move(b));
    if (out.size() < count) std::this_thread::sleep_for(5ms);
  }
  return out;
}

}  // namespace

TEST_CASE("flow8: levels as the device takes them") {
  CHECK(levelValue(0.0f) == 0);
  CHECK(levelValue(static_cast<float>(dbToFader(-80.0))) == 0);
  CHECK(levelValue(static_cast<float>(dbToFader(-70.0))) == 1);
  CHECK(levelValue(static_cast<float>(dbToFader(10.0))) == 127);
  CHECK(levelValue(static_cast<float>(dbToFader(0.0))) == 111);  // 1 + 70 * 126 / 80
}

TEST_CASE("flow8: messages per the MIDI implementation") {
  using V = std::vector<Bytes>;
  // Ch 1's level to Main: CC 7 on MIDI channel 1.
  CHECK(*flow8Messages("mix.main.input.1.level", static_cast<float>(dbToFader(0.0))) == V{{0xB0, 7, 111}});
  // USB/BT's mute: channel 7, CC 5.
  CHECK(*flow8Messages("mix.main.input.7.mute", 1.0f) == V{{0xB6, 5, 127}});
  CHECK(*flow8Messages("mix.main.input.3.pan", 0.5f) == V{{0xB2, 10, 64}});
  // Sends: Mon 1 CC 14, Mon 2 CC 15, FX 1 CC 16, FX 2 CC 17.
  CHECK(*flow8Messages("mix.mon2.input.5.level", 0.0f) == V{{0xB4, 15, 0}});
  CHECK(*flow8Messages("mix.fx2.input.2.level", 1.0f) == V{{0xB1, 17, 127}});
  CHECK(*flow8Messages("input.2.phantom", 1.0f) == V{{0xB1, 12, 127}});
  CHECK(*flow8Messages("input.4.gain", 1.0f) == V{{0xB3, 8, 127}});
  CHECK(*flow8Messages("input.1.comp", 1.0f) == V{{0xB0, 11, 100}});
  CHECK(*flow8Messages("input.6.eq.3", 0.5f) == V{{0xB5, 3, 64}});
  // Buses on channels 8-12.
  CHECK(*flow8Messages("mix.main.level", 1.0f) == V{{0xB7, 7, 127}});
  CHECK(*flow8Messages("mix.fx1.level", 1.0f) == V{{0xBA, 7, 127}});
  CHECK(*flow8Messages("mix.mon1.limiter", 0.0f) == V{{0xB8, 8, 0}});
  CHECK(*flow8Messages("mix.mon2.eq.9", 1.0f) == V{{0xB9, 19, 127}});
  // FX: preset by program change 1-16 on channels 13/14.
  CHECK(*flow8Messages("mix.fx2.fx.preset", 1.0f) == V{{0xCD, 16}});
  CHECK(*flow8Messages("mix.fx1.fx.preset", 0.0f) == V{{0xCC, 1}});
  CHECK(*flow8Messages("mix.fx1.fx.param2", 1.0f) == V{{0xBC, 2, 127}});
  // Global, channel 16.
  CHECK(*flow8Messages("device.fxMute", 1.0f) == V{{0xBF, 1, 127}});
  CHECK(*flow8Messages("device.snapshot", enumValue(3, 16)) == V{{0xCF, 3}});
  CHECK(flow8Messages("device.snapshot", 0.0f)->empty());
  // Names stay in Tormix.
  CHECK(flow8Messages("input.1.name", std::string("Vox"))->empty());
  CHECK(!flow8Messages("input.8.gain", 0.5f));
}

TEST_CASE("flow8: the model") {
  const auto m = flow8Model({{"input.1.name", std::string("Vox")}, {"mix.mon1.name", std::string("Drummer")}});
  CHECK(m.inputs.size() == 7);
  CHECK(m.mixes.size() == 5);
  CHECK(m.input(1)->userLabel == "Vox");
  CHECK(m.mixes[1].label == "Drummer");
  CHECK(m.find("input.1.phantom"));
  CHECK_FALSE(m.find("input.3.phantom"));
  CHECK_FALSE(m.find("input.7.gain"));
  CHECK(m.input(7)->kind == ChannelKind::Playback);
  CHECK(formatValue(*m.find("input.1.gain")) == "0.0 dB");
  CHECK(formatValue(*m.find("input.1.lowcut")) == "20 Hz");
  CHECK(m.find("input.1.eq.1")->info.group == "strip:EQ");
  CHECK(m.find("mix.fx1.fx.preset")->info.group == "strip:Effect");
  CHECK(m.find("device.fxMute")->info.group == "Device");
  CHECK(m.find("device.snapshot")->info.transient);
}

TEST_CASE("flow8: the registry drives it by its audio device's name") {
  CHECK(backends::nativeBackendOf("FLOW 8 0") == "flow8");
  CHECK(backends::findBackend("flow8"));
}

TEST_CASE("flow8: sets are sent, kept, and sent again at the next connect") {
  const auto dir = test::tempPath("flow8-state");
  std::filesystem::create_directories(dir);
  auto sim = std::make_shared<SimState>();
  std::vector<BackendEvent> seen;
  {
    auto b = createFlow8Backend(BackendOptions{.stateDir = dir}, simOpener(sim), kFast);
    CHECK(b->set("", "input.1.gain", 0.5f).error().code == Error::Code::NotConnected);
    REQUIRE(b->start());
    REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
    CHECK(sim->take().empty());  // nothing set from Tormix yet: nothing sent
    REQUIRE(b->set("", "mix.main.input.2.mute", 1.0f));
    REQUIRE(b->set("flow8", "input.1.name", std::string("Vox")));
    REQUIRE(b->set("", "device.snapshot", enumValue(2, 16)));
    CHECK(b->set("other", "input.1.gain", 0.5f).error().code == Error::Code::NotFound);
    CHECK(waitSent(*sim, 2) == std::vector<Bytes>{{0xB1, 5, 127}, {0xCF, 2}});
    CHECK(test::waitEvent<ValueChangedEvent>(*b, seen, [](const auto& e) { return e.paramId == "mix.main.input.2.mute"; }));

    // Unplugged, then back: the mute again, not the snapshot.
    sim->plugged = false;
    REQUIRE(test::waitEvent<DisconnectedEvent>(*b, seen));
    sim->plugged = true;
    auto again = test::waitEvent<ConnectedEvent>(*b, seen);
    REQUIRE(again);
    CHECK(again->model.input(1)->userLabel == "Vox");
    CHECK(waitSent(*sim, 1) == std::vector<Bytes>{{0xB1, 5, 127}});
    b->stop();
  }
  // A new backend (Tormix started again) reads the copy.
  auto b = createFlow8Backend(BackendOptions{.stateDir = dir}, simOpener(sim), kFast);
  REQUIRE(b->start());
  auto c = test::waitEvent<ConnectedEvent>(*b, seen);
  REQUIRE(c);
  CHECK(std::get<float>(c->model.find("mix.main.input.2.mute")->value) == 1.0f);
  CHECK(waitSent(*sim, 1) == std::vector<Bytes>{{0xB1, 5, 127}});
  b->stop();
  std::filesystem::remove_all(dir);
}

TEST_CASE("flow8: a value is confirmed once it is sent, not before") {
  auto sim = std::make_shared<SimState>();
  std::vector<BackendEvent> seen;
  auto b = createFlow8Backend({}, simOpener(sim), kFast);
  REQUIRE(b->start());
  REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
  for (int i = 0; i < 20; ++i) {
    CAPTURE(i);
    REQUIRE(b->set("", "input.1.gain", static_cast<float>(i) / 20.0f + 0.01f));
    REQUIRE(test::waitEvent<ValueChangedEvent>(*b, seen, [](const auto& e) { return e.paramId == "input.1.gain"; }));
    CHECK_FALSE(sim->take().empty());
  }
  CHECK(b->set("", "input.1.gain", std::nanf("")).error().code == Error::Code::InvalidArgument);
  b->stop();
}

TEST_CASE("flow8: a copy that can't be read is kept aside, not overwritten") {
  const auto dir = test::tempPath("flow8-broken");
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::vector<BackendEvent> seen;
  auto sim = std::make_shared<SimState>();
  {
    auto b = createFlow8Backend(BackendOptions{.stateDir = dir}, simOpener(sim), kFast);
    REQUIRE(b->start());
    REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
    REQUIRE(b->set("", "input.1.gain", 0.5f));
    b->stop();
  }
  std::filesystem::path file;
  for (const auto& e : std::filesystem::directory_iterator(dir)) file = e.path();
  REQUIRE_FALSE(file.empty());
  REQUIRE(platform::writeFileAtomic(file, "{\"values\": {\"input.1"));
  auto b = createFlow8Backend(BackendOptions{.stateDir = dir}, simOpener(sim), kFast);
  REQUIRE(b->start());
  REQUIRE(test::waitEvent<ConnectedEvent>(*b, seen));
  b->stop();
  auto bad = file;
  bad += ".bad";
  CHECK(platform::readFile(bad).value_or("") == "{\"values\": {\"input.1");
  std::filesystem::remove_all(dir);
}
