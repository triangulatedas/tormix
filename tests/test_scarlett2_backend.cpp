#include <doctest/doctest.h>

#include <chrono>
#include <deque>
#include <optional>
#include <memory>
#include <mutex>
#include <thread>

#include "tormix/scarlett2/client.hpp"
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
        if (offset == m.config.standalone && size >= 1) payload_[0] = s_->standalone;
        break;
      }
      case cmd::SetData:
        if (readLe32(req->data, 0) == m.config.standalone) s_->standalone = req->data[8];
        break;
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
  CHECK_FALSE(inputNumber(m, src(PortType::Pcm, 0)));

  DeviceState st{expanderRouting(), true, true};
  const auto dm = makeDeviceModel(m, "02002675", 1653, st);
  CHECK(dm.info.id == "scarlett2-02002675");
  CHECK(dm.info.backend == "scarlett2");
  CHECK(dm.info.firmware == "1653");
  REQUIRE(dm.inputs.size() == 18);
  CHECK(dm.inputs[0].hardwareLabel == "In 1");
  CHECK(dm.inputs[8].hardwareLabel == "S/PDIF 1");
  CHECK(dm.inputs[17].hardwareLabel == "ADAT 8");
  CHECK(dm.inputs[17].id == "input.18");
  CHECK(dm.params.size() == 56 + 2);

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
  CHECK_FALSE(backend->set("other-device", "route.adat.1", 0.0f));

  // Unplugged: disconnected; set() refused until it is back.
  {
    std::lock_guard lock(sim->m);
    sim->unplugged = true;
  }
  REQUIRE(evs.until([](const BackendEvent& e) { return std::holds_alternative<DisconnectedEvent>(e); }));
  CHECK_FALSE(backend->set("scarlett2-TEST1", "route.adat.1", 0.0f));
  backend->stop();
}
