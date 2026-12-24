#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "tormix/scarlett2/alsa_connection.hpp"
#include "tormix/scarlett2/device_model.hpp"
#include "tormix/scarlett2/protocol.hpp"
#include "tormix/scarlett2/scarlett2_backend.hpp"
#include "wait_event.hpp"

using namespace tormix;
using namespace tormix::scarlett2;

namespace {

const Model& m18i20() { return *findModel(0x8201); }
int src(PortType t, int i) { return sourceIndex(m18i20(), {t, i}); }
int dst(PortType t, int i) { return destinationIndex(m18i20(), {t, i}); }

// The controls the kernel's driver gives an 18i20 2nd gen, as `amixer controls` lists them.
struct FakeControls final : tormix::mixer::AlsaControls {
  struct Control {
    std::vector<long> values{0};
    std::vector<std::string> items;
    double dbMin = 0, dbStep = 0;  // dB at value 0, per step; dbStep 0 = no dB information
  };
  std::map<std::string, Control, std::less<>> controls;
  std::vector<std::pair<std::string, long>> writes;
  std::mutex mutex;  // the controls' values, and writes

  FakeControls() {
    std::vector<std::string> sources = {"Off"};
    for (int i = 1; i <= 8; ++i) sources.push_back(std::format("Analogue {}", i));
    for (int i = 1; i <= 2; ++i) sources.push_back(std::format("S/PDIF {}", i));
    for (int i = 1; i <= 8; ++i) sources.push_back(std::format("ADAT {}", i));
    for (char c = 'A'; c <= 'J'; ++c) sources.push_back(std::format("Mix {}", c));
    for (int i = 1; i <= 20; ++i) sources.push_back(std::format("PCM {}", i));
    auto routeTo = [&](std::string name) { controls[std::move(name)] = Control{{0}, sources}; };
    for (int i = 1; i <= 10; ++i) routeTo(std::format("Analogue Output {:02d} Playback Enum", i));
    for (int i = 1; i <= 2; ++i) routeTo(std::format("S/PDIF Output {} Playback Enum", i));
    for (int i = 1; i <= 8; ++i) routeTo(std::format("ADAT Output {} Playback Enum", i));
    for (int i = 1; i <= 18; ++i) routeTo(std::format("Mixer Input {:02d} Capture Enum", i));
    for (int i = 1; i <= 18; ++i) routeTo(std::format("PCM {:02d} Capture Enum", i));
    for (char c = 'A'; c <= 'J'; ++c)
      for (int i = 1; i <= 18; ++i)
        controls[std::format("Mix {} Input {:02d} Playback Volume", c, i)] = Control{{0}, {}, -80.0, 0.5};
    const char* lineNames[] = {" (Monitor L)", " (Monitor R)", "", "", "", "", " (Headphones 1 L)", " (Headphones 1 R)",
                               " (Headphones 2 L)", " (Headphones 2 R)"};
    for (int i = 1; i <= 10; ++i) {
      controls[std::format("Line {:02d}{} Playback Volume", i, lineNames[i - 1])] = Control{{127}, {}, -127.0, 1.0};
      controls[std::format("Line {:02d} Mute Playback Switch", i)] = Control{};
      controls[std::format("Line Out {:02d} Volume Control Playback Enum", i)] = Control{{0}, {"SW", "HW"}};
    }
    controls["Master HW Playback Volume"] = Control{{91}, {}, -127.0, 1.0};
    controls["Mute Playback Switch"] = Control{};
    controls["Dim Playback Switch"] = Control{};
    controls["Standalone Switch"] = Control{{1}, {}};
    controls["Sync Status"] = Control{{1}, {"Unlocked", "Locked"}};
    controls["Firmware Version"] = Control{{1653}, {}};
    controls["Level Meter"] = Control{std::vector<long>(56, 0), {}};
    controls["Clock Source Clock Source"] = Control{{0}, {"Internal", "S/PDIF", "ADAT"}};
  }

  // For the test, while a backend's thread may be reading and writing.
  long at(std::string_view name, std::size_t i = 0) {
    std::scoped_lock lock(mutex);
    return controls.find(name)->second.values.at(i);
  }
  void set(std::string_view name, long value, std::size_t i = 0) {
    std::scoped_lock lock(mutex);
    controls.find(name)->second.values.at(i) = value;
  }

  std::vector<std::string> names() override {
    std::vector<std::string> out;
    for (const auto& [n, c] : controls) out.push_back(n);
    return out;
  }
  std::expected<std::vector<long>, std::string> read(std::string_view name) override {
    std::scoped_lock lock(mutex);
    const auto it = controls.find(name);
    if (it == controls.end()) return std::unexpected(std::format("no control \"{}\"", name));
    return it->second.values;
  }
  std::expected<void, std::string> write(std::string_view name, long value) override {
    std::scoped_lock lock(mutex);
    const auto it = controls.find(name);
    if (it == controls.end()) return std::unexpected(std::format("no control \"{}\"", name));
    std::ranges::fill(it->second.values, value);
    writes.emplace_back(std::string(name), value);
    // As the driver: a line switched to the knob takes the knob's level.
    if (name.starts_with("Line Out ") && name.ends_with("Volume Control Playback Enum") && value == 1) {
      const auto line = std::string(name.substr(9, 2));
      for (auto& [n, c] : controls)
        if (n.starts_with("Line " + line) && n.ends_with("Playback Volume")) std::ranges::fill(c.values, controls.find("Master HW Playback Volume")->second.values.at(0));
    }
    return {};
  }
  std::vector<std::string> items(std::string_view name) override {
    const auto it = controls.find(name);
    return it == controls.end() ? std::vector<std::string>{} : it->second.items;
  }
  std::optional<double> toDb(std::string_view name, long value) override {
    const auto it = controls.find(name);
    if (it == controls.end() || it->second.dbStep == 0) return std::nullopt;
    return it->second.dbMin + it->second.dbStep * static_cast<double>(value);
  }
  std::optional<long> fromDb(std::string_view name, double db) override {
    const auto it = controls.find(name);
    if (it == controls.end() || it->second.dbStep == 0) return std::nullopt;
    return std::lround((db - it->second.dbMin) / it->second.dbStep);
  }
};

// Connects to `fake`, which stays usable through the returned pointer.
std::unique_ptr<Connection> connect(FakeControls*& fake) {
  auto controls = std::make_unique<FakeControls>();
  fake = controls.get();
  auto c = connectAlsa(std::move(controls), m18i20(), "02002675");
  REQUIRE(c);
  return std::move(*c);
}

}  // namespace

TEST_CASE("scarlett2 alsa: the driver's controls must all be there") {
  auto controls = std::make_unique<FakeControls>();
  controls->controls.erase("Mix J Input 18 Playback Volume");
  auto c = connectAlsa(std::move(controls), m18i20(), "x");
  REQUIRE_FALSE(c);
  CHECK(c.error().find("\"Mix J Input 18 Playback Volume\"") != std::string::npos);
  CHECK(c.error().find("device_setup=1") != std::string::npos);
}

TEST_CASE("scarlett2 alsa: the state read from the driver's controls") {
  FakeControls* f = nullptr;
  auto c = connect(f);
  CHECK(c->firmware() == 1653);
  CHECK(c->serial() == "02002675");

  f->set("Analogue Output 01 Playback Enum", 1);   // Analogue 1
  f->set("ADAT Output 3 Playback Enum", 19);       // Mix A
  f->set("PCM 18 Capture Enum", 48);               // PCM 20
  f->set("Mixer Input 02 Capture Enum", 10);       // S/PDIF 2
  f->set("Mix A Input 01 Playback Volume", 98);    // -31 dB
  f->set("Mix B Input 18 Playback Volume", 184);   // +12 dB
  f->set("Line 01 (Monitor L) Playback Volume", 91);
  f->set("Line 03 Playback Volume", 113);
  f->set("Line Out 01 Volume Control Playback Enum", 1);
  f->set("Line 05 Mute Playback Switch", 1);
  f->set("Dim Playback Switch", 1);
  f->set("Standalone Switch", 0);
  f->set("Sync Status", 0);

  DeviceState s;
  REQUIRE(c->readState(s));
  REQUIRE(s.routing.size() == 56);
  CHECK(s.routing[static_cast<std::size_t>(dst(PortType::Analogue, 0))] == src(PortType::Analogue, 0));
  CHECK(s.routing[static_cast<std::size_t>(dst(PortType::Adat, 2))] == src(PortType::Mix, 0));
  CHECK(s.routing[static_cast<std::size_t>(dst(PortType::Pcm, 17))] == src(PortType::Pcm, 19));
  CHECK(s.routing[static_cast<std::size_t>(dst(PortType::Mix, 1))] == src(PortType::Spdif, 1));
  CHECK(s.routing[static_cast<std::size_t>(dst(PortType::Spdif, 0))] == src(PortType::None, 0));
  REQUIRE(s.mixes.size() == 10);
  CHECK(s.mixes[0][0] == mixDbToValue(-31.0));
  CHECK(s.mixes[1][17] == mixDbToValue(12.0));
  CHECK(s.mixes[0][1] == 0);  // -80 dB: off
  REQUIRE(s.lineVolume.size() == 10);
  CHECK(s.lineVolume[0] == -36);
  CHECK(s.lineVolume[2] == -14);
  CHECK(s.lineVolume[9] == 0);
  CHECK(s.lineKnob[0]);
  CHECK_FALSE(s.lineKnob[1]);
  CHECK(s.lineMute[4]);
  CHECK(s.knobDb == -36);
  CHECK(s.dim);
  CHECK_FALSE(s.mute);
  CHECK_FALSE(s.standalone);
  CHECK_FALSE(s.locked);
}

TEST_CASE("scarlett2 alsa: the driver's levels, in destination order, back in the device's meter order") {
  FakeControls* f = nullptr;
  auto c = connect(f);
  for (std::size_t d = 0; d < 56; ++d) f->set("Level Meter", static_cast<long>(100 + d), d);
  auto meters = c->readMeters();
  REQUIRE(meters);
  REQUIRE(meters->size() == 56);
  for (int i = 0; i < 56; ++i)
    CHECK((*meters)[static_cast<std::size_t>(i)] == static_cast<std::uint32_t>(100 + meterDestination(m18i20(), i)));
}

TEST_CASE("scarlett2 alsa: a plan becomes control writes") {
  FakeControls* f = nullptr;
  auto c = connect(f);
  DeviceState s;
  REQUIRE(c->readState(s));

  SUBCASE("routing: only the destinations that change") {
    Plan plan;
    plan.routing = s.routing;
    (*plan.routing)[static_cast<std::size_t>(dst(PortType::Analogue, 2))] = src(PortType::Mix, 1);
    (*plan.routing)[static_cast<std::size_t>(dst(PortType::Pcm, 0))] = src(PortType::Adat, 7);
    REQUIRE(c->apply(plan));
    REQUIRE(f->writes.size() == 2);
    CHECK(f->writes[0] == std::pair<std::string, long>{"Analogue Output 03 Playback Enum", 20});
    CHECK(f->writes[1] == std::pair<std::string, long>{"PCM 01 Capture Enum", 18});
  }
  SUBCASE("a mix's gains, on the driver's dB scale") {
    Plan plan;
    std::vector<std::uint16_t> gains(18, 0);
    gains[0] = mixDbToValue(-31.0);
    gains[3] = mixDbToValue(0.0);
    plan.mixes.emplace_back(2, gains);
    REQUIRE(c->apply(plan));
    CHECK(f->at("Mix C Input 01 Playback Volume") == 98);
    CHECK(f->at("Mix C Input 04 Playback Volume") == 160);
    CHECK(f->at("Mix C Input 02 Playback Volume") == 0);
  }
  SUBCASE("outputs: the knob switch first; a line that follows it takes no volume or mute") {
    std::vector<Change> changes(2);
    changes[0].output = Change::Output{.pair = 2, .what = Change::Output::What::Volume, .db = -20};
    changes[1].output = Change::Output{.pair = 3, .what = Change::Output::What::Knob, .on = true};
    Change dim;
    dim.monitorDim = true;
    changes.push_back(dim);
    Change standalone;
    standalone.standalone = false;
    changes.push_back(standalone);
    const auto plan = planChanges(m18i20(), s, changes);
    REQUIRE(plan.errors.empty());
    REQUIRE(c->apply(plan));
    CHECK(f->at("Line 03 Playback Volume") == 107);
    CHECK(f->at("Line 04 Playback Volume") == 107);
    CHECK(f->at("Line Out 05 Volume Control Playback Enum") == 1);
    CHECK(f->at("Line Out 06 Volume Control Playback Enum") == 1);
    CHECK(f->at("Dim Playback Switch") == 1);
    CHECK(f->at("Standalone Switch") == 0);
    for (const auto& [name, v] : f->writes) {
      CHECK(name != "Line 05 Playback Volume");
      CHECK(name != "Line 05 Mute Playback Switch");
    }
  }
  SUBCASE("a setting it has no control for is refused") {
    Plan plan;
    plan.configs.push_back({0x01, 1, 1, 0});
    CHECK_FALSE(c->apply(plan));
  }
}

TEST_CASE("scarlett2 backend: through the driver's controls") {
  FakeControls* f = nullptr;
  auto backend = createScarlett2Backend({}, {}, ConnectionOpener([&f]() -> std::expected<std::unique_ptr<Connection>, std::string> {
                                          auto controls = std::make_unique<FakeControls>();
                                          f = controls.get();
                                          return connectAlsa(std::move(controls), m18i20(), "02002675");
                                        }),
                                        std::chrono::milliseconds(50));
  REQUIRE(backend->start());
  std::vector<BackendEvent> seen;
  auto connected = test::waitEvent<ConnectedEvent>(*backend, seen);
  REQUIRE(connected);
  CHECK(connected->model.info.id == "scarlett2-02002675");
  CHECK(connected->model.info.firmware == "1653");
  REQUIRE(backend->set("", "output.2.volume", 1.0f));
  auto changed = test::waitEvent<ValueChangedEvent>(
      *backend, seen, [](const ValueChangedEvent& e) { return e.paramId == "output.2.volume"; });
  REQUIRE(changed);
  CHECK(f->at("Line 03 Playback Volume") == 127);
  backend->stop();
}

TEST_CASE("scarlett2 backend: off the knob again, a pair gets back the level it had") {
  FakeControls* f = nullptr;
  auto backend = createScarlett2Backend({}, {}, ConnectionOpener([&f]() -> std::expected<std::unique_ptr<Connection>, std::string> {
                                          auto controls = std::make_unique<FakeControls>();
                                          controls->set("Line 03 Playback Volume", 113);  // -14 dB, its own; the knob at -36
                                          controls->set("Line 04 Playback Volume", 113);
                                          f = controls.get();
                                          return connectAlsa(std::move(controls), m18i20(), "02002675");
                                        }),
                                        std::chrono::milliseconds(50));
  REQUIRE(backend->start());
  std::vector<BackendEvent> seen;
  REQUIRE(test::waitEvent<ConnectedEvent>(*backend, seen));
  auto knob = [&](bool on) {
    REQUIRE(backend->set("", "output.2.knob", on ? 1.0f : 0.0f));
    REQUIRE(test::waitEvent<ValueChangedEvent>(*backend, seen, [&](const ValueChangedEvent& e) {
      return e.paramId == "output.2.knob" && std::get<float>(e.value) == (on ? 1.0f : 0.0f);
    }));
  };
  knob(true);
  CHECK(f->at("Line 03 Playback Volume") == 91);  // the knob's, as the driver does
  knob(false);
  CHECK(f->at("Line Out 03 Volume Control Playback Enum") == 0);
  CHECK(f->at("Line 03 Playback Volume") == 113);  // its own again
  CHECK(f->at("Line 04 Playback Volume") == 113);
  CHECK(f->at("Line 03 Mute Playback Switch") == 0);
  // On and off at once (one batch, as a quick double click): back to its own level all the same.
  REQUIRE(backend->set("", "output.2.knob", 1.0f));
  REQUIRE(backend->set("", "output.2.knob", 0.0f));
  REQUIRE(test::waitEvent<LogEvent>(*backend, seen, [](const LogEvent& e) { return e.message.contains("back to its own -14 dB"); }));
  CHECK(f->at("Line 03 Playback Volume") == 113);
  backend->stop();
}

TEST_CASE("scarlett2 alsa: the clock source, with the driver's own choices") {
  FakeControls* f = nullptr;
  auto c = connect(f);
  f->set("Clock Source Clock Source", 2);  // ADAT
  DeviceState s;
  REQUIRE(c->readState(s));
  CHECK(s.clockSources == std::vector<std::string>{"Internal", "S/PDIF", "ADAT"});
  CHECK(s.clockSource == 2);

  const auto model = makeDeviceModel(m18i20(), "02002675", 1653, s);
  const auto* p = model.find("device.clockSource");
  REQUIRE(p);
  CHECK(p->info.kind == ParamKind::Enum);
  CHECK(p->info.enumLabels == s.clockSources);
  CHECK_FALSE(p->info.readOnly);
  CHECK_FALSE(p->info.transient);  // a setting: it goes into an export
  CHECK(enumIndex(*p) == 2u);

  auto change = changeFor(m18i20(), "device.clockSource", enumValue(0, 3));
  REQUIRE(change);
  const std::array changes{*change};
  const auto plan = planChanges(m18i20(), s, changes);
  REQUIRE(plan.errors.empty());
  REQUIRE(plan.clockSource == 0);
  REQUIRE(c->apply(plan));
  CHECK(f->at("Clock Source Clock Source") == 0);
}

TEST_CASE("scarlett2 alsa: no clock source shown when the driver has none") {
  auto controls = std::make_unique<FakeControls>();
  controls->controls.erase("Clock Source Clock Source");
  auto c = connectAlsa(std::move(controls), m18i20(), "x");
  REQUIRE(c);
  DeviceState s;
  REQUIRE((*c)->readState(s));
  CHECK(s.clockSources.empty());
  CHECK_FALSE(makeDeviceModel(m18i20(), "x", 1, s).find("device.clockSource"));
  Change change;
  change.clockSource = 0.0f;
  const std::array changes{change};
  CHECK_FALSE(planChanges(m18i20(), s, changes).errors.empty());
}
