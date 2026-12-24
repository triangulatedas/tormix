#include <array>
#include <cmath>
#include <doctest/doctest.h>

#include <chrono>
#include <deque>
#include <optional>
#include <memory>
#include <mutex>
#include <thread>

#include "tormix/scarlett2/client.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/scarlett2/device_model.hpp"
#include "tormix/scarlett2/protocol.hpp"
#include "tormix/scarlett2/scarlett2_backend.hpp"

using namespace tormix;
using namespace tormix::scarlett2;
using namespace std::chrono_literals;

namespace {

const Model& m18i20() { return *findModel(0x8201); }

int src(PortType t, int i) { return sourceIndex(m18i20(), {t, i}); }
int dst(PortType t, int i) { return destinationIndex(m18i20(), {t, i}); }

// The user's setup: inputs 1-8 to line outs 1-8, ADAT outs 1-8 and To computer 1-8.
std::vector<int> expanderRouting() {
  std::vector<int> r(56, 0);
  for (int i = 0; i < 8; ++i) {
    r[static_cast<std::size_t>(dst(PortType::Analogue, i))] = src(PortType::Analogue, i);
    r[static_cast<std::size_t>(dst(PortType::Adat, i))] = src(PortType::Analogue, i);
    r[static_cast<std::size_t>(dst(PortType::Pcm, i))] = src(PortType::Analogue, i);
  }
  return r;
}

// A simulated 18i20: keeps routing and standalone in memory and answers like the device.
struct SimState {
  std::mutex m;
  std::vector<int> routing = expanderRouting();
  std::uint8_t standalone = 1;
  std::array<std::uint8_t, 0x100> data{};  // settings memory (GET_DATA / SET_DATA)
  std::vector<std::vector<std::uint16_t>> mixes = std::vector<std::vector<std::uint16_t>>(10, std::vector<std::uint16_t>(18, 0));
  int saves = 0;     // DATA_CMD 6
  int setMixCount = 0;
  bool failSetMux = false;
  bool unplugged = false;
  int setMuxCount = 0;
  std::uint32_t in3Meter = 2000;
};

struct SimTransport final : Transport {
  explicit SimTransport(std::shared_ptr<SimState> s) : s_(std::move(s)) {}

  std::expected<void, std::string> controlOut(std::uint8_t, std::span<const std::uint8_t> data) override {
    std::lock_guard lock(s_->m);
    if (s_->unplugged) return std::unexpected("device gone");
    auto req = decodePacket(data);
    REQUIRE(req);
    cmd_ = req->cmd;
    seq_ = (cmd_ == cmd::Init1 || cmd_ == cmd::Init2) ? 0 : req->seq;
    error_ = 0;
    payload_.clear();
    const auto& m = m18i20();
    switch (cmd_) {
      case cmd::Init2:
        payload_.assign(84, 0);
        payload_[8] = 0x75;
        payload_[9] = 0x06;
        break;
      case cmd::GetSync: appendLe32(payload_, 1); break;
      case cmd::GetMux: {
        auto t = encodeSetMux(m, s_->routing, 0);
        payload_.assign(t->begin() + 4, t->begin() + 4 + 56 * 4);
        break;
      }
      case cmd::SetMux: {
        ++s_->setMuxCount;
        if (s_->failSetMux) {
          error_ = 9;
          break;
        }
        if (readLe16(req->data, 2) == 0) {
          auto r = decodeRouting(m, std::span(req->data).subspan(4));
          for (std::size_t i = 0; i < r.size(); ++i)
            if (r[i] >= 0) s_->routing[i] = r[i];
        }
        break;
      }
      case cmd::GetData: {
        const auto offset = readLe32(req->data, 0);
        const auto size = readLe32(req->data, 4);
        payload_.assign(size, 0);
        for (std::uint32_t i = 0; i < size && offset + i < s_->data.size(); ++i) payload_[i] = s_->data[offset + i];
        if (offset == m.config.standalone && size >= 1) payload_[0] = s_->standalone;
        break;
      }
      case cmd::SetData: {
        const auto offset = readLe32(req->data, 0);
        const auto size = readLe32(req->data, 4);
        if (offset == m.config.standalone) s_->standalone = req->data[8];
        for (std::uint32_t i = 0; i < size && offset + i < s_->data.size(); ++i) s_->data[offset + i] = req->data[8 + i];
        break;
      }
      case cmd::DataCmd:
        if (readLe32(req->data, 0) == activate::Save) ++s_->saves;
        break;
      case cmd::GetMix: {
        const auto mix = readLe16(req->data, 0);
        for (auto g : s_->mixes[mix]) appendLe16(payload_, g);
        break;
      }
      case cmd::SetMix: {
        ++s_->setMixCount;
        const auto mix = readLe16(req->data, 0);
        for (std::size_t i = 0; i < 18; ++i) s_->mixes[mix][i] = readLe16(req->data, 2 + i * 2);
        break;
      }
      case cmd::GetMeter: {
        std::vector<std::uint32_t> meters(56, 0);
        // To computer 3 (meter 2) is In 3's first destination.
        meters[2] = s_->in3Meter;
        for (auto v : meters) appendLe32(payload_, v);
        break;
      }
      default: break;
    }
    acks_ = 1;
    return {};
  }
  std::expected<std::vector<std::uint8_t>, std::string> controlIn(std::uint8_t request, std::uint16_t length) override {
    std::lock_guard lock(s_->m);
    if (s_->unplugged) return std::unexpected("device gone");
    if (request == kRequestInit) return std::vector<std::uint8_t>(length, 0);
    auto p = encodeRequest(cmd_, seq_, payload_);
    p[8] = static_cast<std::uint8_t>(error_);
    p.resize(length, 0);
    return p;
  }
  std::optional<std::uint32_t> waitNotification(std::chrono::milliseconds) override {
    std::lock_guard lock(s_->m);
    if (acks_ == 0) return std::nullopt;
    --acks_;
    return kNotifyAck;
  }

 private:
  std::shared_ptr<SimState> s_;
  std::uint32_t cmd_ = 0;
  std::uint16_t seq_ = 0;
  std::uint32_t error_ = 0;
  std::vector<std::uint8_t> payload_;
  int acks_ = 0;
};

// Events from the backend, in order; until() returns the first one matching (or nullopt
// after 3 s) and keeps the ones after it for the next call.
struct Events {
  IMixerBackend& b;
  std::deque<BackendEvent> queue;
  template <class Pred>
  std::optional<BackendEvent> until(Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (true) {
      while (!queue.empty()) {
        auto e = std::move(queue.front());
        queue.pop_front();
        if (done(e)) return e;
      }
      if (std::chrono::steady_clock::now() > deadline) return std::nullopt;
      std::vector<BackendEvent> evs;
      b.poll(evs);
      for (auto& e : evs) queue.push_back(std::move(e));
      if (evs.empty()) std::this_thread::sleep_for(5ms);
    }
  }
};

bool isValue(const BackendEvent& e, std::string_view id) {
  const auto* v = std::get_if<ValueChangedEvent>(&e);
  return v && v->paramId == id;
}

}  // namespace

TEST_CASE("scarlett2 model: route parameter ids round-trip for every destination") {
  const auto& m = m18i20();
  for (int d = 0; d < destinationCount(m); ++d) {
    const auto id = routeParamId(m, d);
    REQUIRE_FALSE(id.empty());
    CHECK(routeDestination(m, id) == d);
  }
  CHECK(routeParamId(m, dst(PortType::Adat, 2)) == "route.adat.3");
  CHECK(routeParamId(m, dst(PortType::Analogue, 0)) == "route.line.1");
  CHECK(routeParamId(m, dst(PortType::Mix, 17)) == "route.mixer.18");
  CHECK(routeParamId(m, dst(PortType::Pcm, 0)) == "route.usb.1");
  CHECK_FALSE(routeDestination(m, "route.adat.9"));
  CHECK_FALSE(routeDestination(m, "route.adat.0"));
  CHECK_FALSE(routeDestination(m, "route.bogus.1"));
  CHECK_FALSE(routeDestination(m, "device.standalone"));
}

TEST_CASE("scarlett2 model: inputs, parameters and values") {
  const auto& m = m18i20();
  CHECK(inputNumber(m, src(PortType::Analogue, 0)) == 1);
  CHECK(inputNumber(m, src(PortType::Spdif, 1)) == 10);
  CHECK(inputNumber(m, src(PortType::Adat, 7)) == 18);
  CHECK_FALSE(inputNumber(m, 0));                         // Off
  CHECK_FALSE(inputNumber(m, src(PortType::Mix, 0)));
  CHECK(inputNumber(m, src(PortType::Pcm, 0)) == 19);   // playback channels follow the inputs
  CHECK(channelCount(m) == 38);
  CHECK(channelSource(m, 19) == src(PortType::Pcm, 0));

  DeviceState st;
  st.routing = expanderRouting();
  st.standalone = st.locked = true;
  const auto dm = makeDeviceModel(m, "02002675", 1653, st);
  CHECK(dm.info.id == "scarlett2-02002675");
  CHECK(dm.info.backend == "scarlett2");
  CHECK(dm.info.firmware == "1653");
  REQUIRE(dm.inputs.size() == 38);
  CHECK(dm.inputs[0].hardwareLabel == "In 1");
  CHECK(dm.inputs[8].hardwareLabel == "S/PDIF 1");
  CHECK(dm.inputs[17].hardwareLabel == "ADAT 8");
  CHECK(dm.inputs[17].id == "input.18");
  CHECK(dm.inputs[18].hardwareLabel == "Playback 1");
  CHECK(dm.inputs[18].kind == ChannelKind::Playback);
  REQUIRE(dm.mixes.size() == 10);
  CHECK(dm.mixes[0].id == "a");
  CHECK(dm.mixes[0].label == "Mix A");
  // routes, outputs (5 pairs x 3), mute/dim/knob, per channel "in the mixer" + 10 sends, standalone/clock
  CHECK(dm.params.size() == 56 + 15 + 3 + 38 * 11 + 2);
  CHECK(dm.find("output.1.volume")->info.label == "Monitor");
  CHECK(dm.find("output.2.volume")->info.label == "Line 3/4");
  CHECK(dm.find("output.4.volume")->info.label == "Headphones 1");
  CHECK(dm.find("mix.j.input.38.level"));

  const auto* adat3 = dm.find("route.adat.3");
  REQUIRE(adat3);
  CHECK(adat3->info.kind == ParamKind::Enum);
  CHECK(adat3->info.enumLabels.size() == 49);
  CHECK(adat3->info.enumLabels[0] == "Off");
  CHECK(formatValue(*adat3) == "In 3");
  CHECK(enumIndex(*adat3) == static_cast<std::size_t>(src(PortType::Analogue, 2)));
  CHECK(formatValue(*dm.find("route.mixer.1")) == "Off");
  CHECK(formatValue(*dm.find("device.standalone")) == "on");
  CHECK(dm.find("device.clock.locked")->info.readOnly);
}

TEST_CASE("scarlett2 model: set() values become changes") {
  const auto& m = m18i20();
  auto c = changeFor(m, "route.adat.8", enumValue(0, 49));
  REQUIRE(c);
  REQUIRE(c->route);
  CHECK(c->route->first == dst(PortType::Adat, 7));
  CHECK(c->route->second == 0);
  c = changeFor(m, "route.adat.1", enumValue(static_cast<std::size_t>(src(PortType::Pcm, 4)), 49));
  REQUIRE(c);
  CHECK(c->route->second == src(PortType::Pcm, 4));
  c = changeFor(m, "device.standalone", 0.0f);
  REQUIRE(c);
  CHECK(c->standalone == false);
  CHECK_FALSE(changeFor(m, "device.clock.locked", 1.0f));
  CHECK_FALSE(changeFor(m, "route.adat.1", std::string("x")));
  CHECK_FALSE(changeFor(m, "input.1.gain", 0.5f));
}

TEST_CASE("scarlett2 mixer gain on the device's grid") {
  CHECK(mixDbToValue(0.0) == 8192);
  CHECK(mixDbToValue(12.0) == 32612);  // the top of the device's table
  CHECK(mixDbToValue(20.0) == 32612);
  CHECK(mixDbToValue(-80.0) == 0);
  CHECK(mixDbToValue(-6.2) == mixDbToValue(-6.0));  // 0.5 dB steps
  CHECK(std::abs(mixValueToDb(mixDbToValue(-10.5)) + 10.5) < 0.01);
}

namespace {
// A state with everything read: outputs at -20 dB, Monitor following the knob (-30 dB),
// In 1-8 in mixer inputs 1-8, Mix A with In 3 at 0 dB.
DeviceState fullState() {
  const auto& m = m18i20();
  DeviceState st;
  st.routing = expanderRouting();
  for (int i = 0; i < 8; ++i)
    st.routing[static_cast<std::size_t>(dst(PortType::Mix, i))] = src(PortType::Analogue, i);
  st.lineVolume.assign(10, -20);
  st.lineMute.assign(10, false);
  st.lineKnob.assign(10, false);
  st.lineKnob[0] = st.lineKnob[1] = true;
  st.knobDb = -30;
  st.mixes.assign(static_cast<std::size_t>(mixCount(m)), std::vector<std::uint16_t>(18, 0));
  st.mixes[0][2] = 8192;
  return st;
}
}  // namespace

TEST_CASE("scarlett2 model: outputs and mixer values") {
  const auto& m = m18i20();
  const auto dm = makeDeviceModel(m, "X", 1, fullState());
  CHECK(formatValue(*dm.find("output.1.volume")) == "-30.0 dB");  // follows the knob: shows the knob
  CHECK(formatValue(*dm.find("output.2.volume")) == "-20.0 dB");
  CHECK(formatValue(*dm.find("output.1.knob")) == "on");
  CHECK(formatValue(*dm.find("device.monitorKnob")) == "-30.0 dB");
  CHECK(formatValue(*dm.find("input.3.mixer")) == "on");
  CHECK(formatValue(*dm.find("input.9.mixer")) == "off");  // S/PDIF 1 isn't in the mixer
  CHECK(formatValue(*dm.find("mix.a.input.3.level")) == "0.0 dB");
  CHECK(formatValue(*dm.find("mix.b.input.3.level")) == "-inf dB");
}

TEST_CASE("scarlett2 model: new changes and their plan") {
  const auto& m = m18i20();
  const auto st = fullState();
  auto plan = [&](std::string_view id, float v) {
    auto c = changeFor(m, id, v);
    REQUIRE(c);
    const std::array one{*c};
    return planChanges(m, st, one);
  };

  SUBCASE("monitor mute and dim: one byte each at 0x31 (mute) and 0x32 (dim), activate 2") {
    auto p = plan("device.mute", 1.0f);
    REQUIRE(p.configs.size() == 1);
    CHECK(p.configs[0].offset == 0x31);
    CHECK(p.configs[0].size == 1);
    CHECK(p.configs[0].value == 1);
    CHECK(p.configs[0].activate == 2);
    CHECK(p.save);
    p = plan("device.dim", 1.0f);
    REQUIRE(p.configs.size() == 1);
    CHECK(p.configs[0].offset == 0x32);
  }
  SUBCASE("an output pair's volume: both lines, s16 dB at 0x34 + 2*line, activate 1") {
    auto p = plan("output.2.volume", static_cast<float>(dbToVolume(-12.0)));
    REQUIRE(p.configs.size() == 2);
    CHECK(p.configs[0].offset == 0x34 + 2 * 2);
    CHECK(p.configs[1].offset == 0x34 + 2 * 3);
    CHECK(p.configs[0].size == 2);
    CHECK(p.configs[0].value == static_cast<std::uint16_t>(static_cast<std::int16_t>(-12)));
    CHECK(p.configs[0].activate == 1);
    CHECK(p.errors.empty());
  }
  SUBCASE("a pair that follows the knob refuses a volume") {
    auto p = plan("output.1.volume", 0.5f);
    CHECK(p.configs.empty());
    REQUIRE(p.errors.size() == 1);
    CHECK(p.errors[0].find("Monitor follows the monitor knob") != std::string::npos);
  }
  SUBCASE("following the knob: volume = knob, mute = monitor mute, then the switch (activate 3)") {
    auto p = plan("output.4.knob", 1.0f);
    REQUIRE(p.configs.size() == 6);  // 3 per line
    CHECK(p.configs[0].offset == 0x34 + 2 * 6);
    CHECK(p.configs[0].value == static_cast<std::uint16_t>(static_cast<std::int16_t>(-30)));
    CHECK(p.configs[1].offset == 0x5c + 6);
    CHECK(p.configs[2].offset == 0x66 + 6);
    CHECK(p.configs[2].value == 1);
    CHECK(p.configs[2].activate == 3);
  }
  SUBCASE("a send for a channel in the mixer: only that mix, its gains complete") {
    auto p = plan("mix.b.input.3.level", static_cast<float>(dbToFader(-6.0)));
    CHECK_FALSE(p.routing);
    REQUIRE(p.mixes.size() == 1);
    CHECK(p.mixes[0].first == 1);
    REQUIRE(p.mixes[0].second.size() == 18);
    CHECK(p.mixes[0].second[2] == mixDbToValue(-6.0));
    CHECK_FALSE(p.save);  // mixes aren't saved like settings
  }
  SUBCASE("a send for a channel not in the mixer routes it to the first free mixer input") {
    auto p = plan("mix.a.input.19.level", static_cast<float>(dbToFader(0.0)));  // Playback 1
    REQUIRE(p.routing);
    CHECK((*p.routing)[static_cast<std::size_t>(dst(PortType::Mix, 8))] == src(PortType::Pcm, 0));
    REQUIRE(p.mixes.size() == 1);
    CHECK(p.mixes[0].second[8] == 8192);
    CHECK(p.mixes[0].second[2] == 8192);  // the others kept
  }
  SUBCASE("a freed mixer input taken again starts silent in the other mixes") {
    auto used = st;
    used.mixes[3][8] = 4000;  // left behind by the channel it had before
    const auto c = changeFor(m, "mix.a.input.19.level", static_cast<float>(dbToFader(0.0)));
    REQUIRE(c);
    const std::array one{*c};
    const auto p = planChanges(m, used, one);
    REQUIRE(p.mixes.size() == 2);
    for (const auto& [mix, gains] : p.mixes) CHECK(gains[8] == (mix == 0 ? 8192 : 0));
  }
  SUBCASE("taking a channel out of the mixer frees its mixer inputs") {
    auto p = plan("input.3.mixer", 0.0f);
    REQUIRE(p.routing);
    CHECK((*p.routing)[static_cast<std::size_t>(dst(PortType::Mix, 2))] == 0);
  }
  SUBCASE("no free mixer input: a readable error, nothing sent") {
    auto full = st;
    for (int k = 0; k < 18; ++k) full.routing[static_cast<std::size_t>(dst(PortType::Mix, k))] = src(PortType::Pcm, k);
    auto c = changeFor(m, "input.1.mixer", 1.0f);
    REQUIRE(c);
    const std::array one{*c};
    auto p = planChanges(m, full, one);
    CHECK_FALSE(p.routing);
    REQUIRE(p.errors.size() == 1);
    CHECK(p.errors[0].find("all 18 mixer inputs are in use") != std::string::npos);
  }
  CHECK_FALSE(changeFor(m, "device.monitorKnob", 0.5f));
  CHECK_FALSE(changeFor(m, "output.6.volume", 0.5f));
  CHECK_FALSE(changeFor(m, "mix.k.input.1.level", 0.5f));
  CHECK_FALSE(changeFor(m, "mix.a.input.39.level", 0.5f));
}

TEST_CASE("scarlett2 model: which routes are allowed") {
  const auto& m = m18i20();
  const auto mixA = static_cast<std::size_t>(src(PortType::Mix, 0));
  const auto in1 = static_cast<std::size_t>(src(PortType::Analogue, 0));
  // One input may feed every destination.
  for (int d = 0; d < destinationCount(m); ++d) CHECK(changeFor(m, routeParamId(m, d), enumValue(in1, 49)));
  // A mix may feed outputs, not the mixer (a loop).
  CHECK(changeFor(m, "route.line.1", enumValue(mixA, 49)));
  const auto loop = changeFor(m, "route.mixer.3", enumValue(mixA, 49));
  REQUIRE_FALSE(loop);
  CHECK(loop.error().find("feed back") != std::string::npos);

  const auto dm = makeDeviceModel(m, "X", 1, DeviceState{});
  const auto& mixerIn = dm.find("route.mixer.3")->info;
  REQUIRE(mixerIn.enumBlocked.size() == mixerIn.enumLabels.size());
  CHECK_FALSE(mixerIn.enumBlocked[mixA].empty());
  CHECK(mixerIn.enumBlocked[in1].empty());
  CHECK(dm.find("route.adat.1")->info.enumBlocked.empty());  // nothing blocked: no list
}

TEST_CASE("scarlett2 model: meters per input and per destination") {
  const auto& m = m18i20();
  const auto routing = expanderRouting();
  std::vector<std::uint32_t> meters(56, 0);
  meters[2] = 4095;  // To computer 3: In 3's first destination
  const auto levels = meterLevels(m, routing, meters);
  auto find = [&](std::string_view id) {
    for (const auto& l : levels)
      if (l.id == id) return l.level;
    return -1.0f;
  };
  CHECK(find("input.3") == doctest::Approx(1.0f));
  CHECK(find("input.4") == 0.0f);
  CHECK(find("route.adat.3") == doctest::Approx(1.0f));  // fed by In 3
  CHECK(find("route.line.3") == doctest::Approx(1.0f));
  CHECK(find("route.adat.4") == 0.0f);
  CHECK(find("route.mixer.1") == 0.0f);  // Off
}

TEST_CASE("scarlett2 backend: connects, routes, confirms, and reports a lost device") {
  auto sim = std::make_shared<SimState>();
  auto backend = createScarlett2Backend({}, {}, [sim]() -> std::expected<UsbDevice, std::string> {
    return UsbDevice{std::make_unique<SimTransport>(sim), &m18i20(), "TEST1", 5};
  });
  Events evs{*backend, {}};
  REQUIRE(backend->start());

  // Connected, with the device's routing as values.
  auto conn = evs.until([](const BackendEvent& e) { return std::holds_alternative<ConnectedEvent>(e); });
  REQUIRE(conn);
  const auto& model = std::get<ConnectedEvent>(*conn).model;
  CHECK(model.info.id == "scarlett2-TEST1");
  CHECK(formatValue(*model.find("route.adat.3")) == "In 3");

  // Levels arrive.
  REQUIRE(evs.until([](const BackendEvent& e) {
    const auto* m = std::get_if<MetersEvent>(&e);
    if (!m) return false;
    for (const auto& l : m->levels)
      if (l.id == "route.adat.3") return l.level > 0.4f;
    return false;
  }));

  auto valueOf = [](const std::optional<BackendEvent>& e) { return std::get<float>(std::get<ValueChangedEvent>(*e).value); };

  // A route change goes to the device and is confirmed; nothing else changes.
  const auto before = sim->routing;
  REQUIRE(backend->set("scarlett2-TEST1", "route.adat.8", enumValue(0, 49)));
  auto v = evs.until([](const BackendEvent& e) { return isValue(e, "route.adat.8"); });
  REQUIRE(v);
  CHECK(valueOf(v) == 0.0f);
  {
    std::lock_guard lock(sim->m);
    auto expected = before;
    expected[static_cast<std::size_t>(dst(PortType::Adat, 7))] = 0;
    CHECK(sim->routing == expected);
    CHECK(sim->setMuxCount == 3);  // all three sample-rate tables
  }

  // Standalone.
  REQUIRE(backend->set("scarlett2-TEST1", "device.standalone", 0.0f));
  REQUIRE(evs.until([](const BackendEvent& e) { return isValue(e, "device.standalone"); }));
  {
    std::lock_guard lock(sim->m);
    CHECK(sim->standalone == 0);
  }

  // A refused change: the real (unchanged) value is confirmed, and the failure logged.
  {
    std::lock_guard lock(sim->m);
    sim->failSetMux = true;
  }
  const float in1 = enumValue(static_cast<std::size_t>(src(PortType::Analogue, 0)), 49);
  REQUIRE(backend->set("scarlett2-TEST1", "route.adat.1", enumValue(0, 49)));
  v = evs.until([](const BackendEvent& e) { return isValue(e, "route.adat.1"); });
  REQUIRE(v);
  CHECK(valueOf(v) == doctest::Approx(in1));
  CHECK(evs.until([](const BackendEvent& e) {
    const auto* l = std::get_if<LogEvent>(&e);
    return l && l->level == LogEvent::Level::Error;
  }));

  // Read-only and unknown parameters are refused at once.
  CHECK_FALSE(backend->set("scarlett2-TEST1", "device.clock.locked", 0.0f));
  CHECK_FALSE(backend->set("scarlett2-TEST1", "input.1.gain", 0.5f));
  CHECK(backend->set("other-device", "route.adat.1", 0.0f).error().code == Error::Code::NotFound);
  CHECK(backend->set("", "no.such.param", 0.0f).error().code == Error::Code::NotFound);

  // Unplugged: disconnected; set() refused until it is back.
  {
    std::lock_guard lock(sim->m);
    sim->unplugged = true;
  }
  REQUIRE(evs.until([](const BackendEvent& e) { return std::holds_alternative<DisconnectedEvent>(e); }));
  CHECK(backend->set("scarlett2-TEST1", "route.adat.1", 0.0f).error().code == Error::Code::NotConnected);
  backend->stop();
}

TEST_CASE("scarlett2 backend: outputs and mixer go to the device, settings are saved after a pause") {
  auto sim = std::make_shared<SimState>();
  auto backend = createScarlett2Backend({}, {}, [sim]() -> std::expected<UsbDevice, std::string> {
    return UsbDevice{std::make_unique<SimTransport>(sim), &m18i20(), "TEST2", 5};
  }, 500ms);  // the save comes 0.5 s after the last change, not 2 s
  Events evs{*backend, {}};
  REQUIRE(backend->start());
  REQUIRE(evs.until([](const BackendEvent& e) { return std::holds_alternative<ConnectedEvent>(e); }));
  const auto& m = m18i20();

  // Line 3/4 to -12 dB: both lines, read back and confirmed.
  REQUIRE(backend->set("scarlett2-TEST2", "output.2.volume", static_cast<float>(dbToVolume(-12.0))));
  auto v = evs.until([](const BackendEvent& e) { return isValue(e, "output.2.volume"); });
  REQUIRE(v);
  CHECK(std::abs(volumeToDb(std::get<float>(std::get<ValueChangedEvent>(*v).value)) + 12.0) < 0.1);
  {
    std::lock_guard lock(sim->m);
    CHECK(static_cast<std::int16_t>(readLe16(sim->data, m.config.lineOutVolume + 4)) == -12);
    CHECK(static_cast<std::int16_t>(readLe16(sim->data, m.config.lineOutVolume + 6)) == -12);
    CHECK(sim->saves == 0);  // not yet: a while after the last change
  }

  // In 3 into Mix B at 0 dB: In 3 isn't in the mixer, so it gets the first free mixer input.
  REQUIRE(backend->set("scarlett2-TEST2", "mix.b.input.3.level", static_cast<float>(dbToFader(0.0))));
  REQUIRE(evs.until([](const BackendEvent& e) {  // read back: now in the mixer (comes first), then its level
    const auto* c = std::get_if<ValueChangedEvent>(&e);
    return c && c->paramId == "input.3.mixer" && std::get<float>(c->value) == 1.0f;
  }));
  REQUIRE(evs.until([](const BackendEvent& e) { return isValue(e, "mix.b.input.3.level"); }));
  {
    std::lock_guard lock(sim->m);
    CHECK(sim->routing[static_cast<std::size_t>(dst(PortType::Mix, 0))] == src(PortType::Analogue, 2));
    CHECK(sim->mixes[1][0] == 8192);
    CHECK(sim->setMixCount == 1);
  }

  // The settings save follows a while (here 0.5 s) after the volume change.
  const auto deadline = std::chrono::steady_clock::now() + 4s;
  int saves = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard lock(sim->m);
      saves = sim->saves;
    }
    if (saves) break;
    std::this_thread::sleep_for(50ms);
  }
  CHECK(saves == 1);
  backend->stop();
}
