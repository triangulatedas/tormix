#include <doctest/doctest.h>

#include <string>

#include "tormix/mixer/device_settings.hpp"
#include "tormix/mixer/soft_model.hpp"
#include "tormix/mixer/taper.hpp"

using namespace tormix;

namespace {

DeviceModel model(std::string serial) {
  DeviceModel m;
  m.info = {.id = "test-" + serial, .name = "Test Box", .serial = std::move(serial), .firmware = "1.0", .backend = "mock"};
  addParam(m, "device.mode", ParamKind::Enum, 0.0f);
  m.params.at("device.mode").info.enumLabels = {"Off", "On", "Auto"};
  addParam(m, "device.mute", ParamKind::Toggle, 0.0f);
  m.params.at("device.mute").info.transient = true;
  addParam(m, "device.rate", ParamKind::Text, std::string("48 kHz"), 0, 1, {}, Curve::Linear, {}, {}, true);
  addParam(m, "input.1.gain", ParamKind::Continuous, 0.25f, 0, 60, "gain");
  addParam(m, "input.1.link", ParamKind::Toggle, 0.0f);
  addParam(m, "input.1.name", ParamKind::Text, std::string{});
  addParam(m, "mix.main.input.1.level", ParamKind::Continuous, static_cast<float>(dbToFader(0.0)), kFaderFloorDb, 10,
           "gain", Curve::Fader);
  addParam(m, "mix.main.input.1.pan", ParamKind::Continuous, 0.5f);
  return m;
}

}  // namespace

TEST_CASE("device settings: every value the device takes, and back from the file") {
  auto m = model("A1");
  m.params.at("device.mode").value = enumValue(2, 3);
  m.params.at("input.1.name").value = std::string("Keys");
  m.params.at("mix.main.input.1.level").value = static_cast<float>(dbToFader(-6.0));

  const auto s = captureSettings(m);
  CHECK(s.device.serial == "A1");
  CHECK(s.exported.size() == 20);
  CHECK(s.values.size() == 6);
  CHECK_FALSE(s.values.contains("device.mute"));  // the moment's state
  CHECK_FALSE(s.values.contains("device.rate"));  // read-only
  CHECK(std::get<std::string>(s.values.at("device.mode")) == "Auto");
  CHECK(std::get<bool>(s.values.at("input.1.link")) == false);
  CHECK(std::get<std::string>(s.values.at("input.1.name")) == "Keys");

  const auto json = settingsJson(s);
  CHECK(json.find("\"format\": \"Tormix device settings\"") != std::string::npos);
  const auto back = parseSettings(json);
  REQUIRE(back);
  CHECK(back->device.name == "Test Box");
  CHECK(back->exported == s.exported);
  CHECK(back->values == s.values);  // floats come back bit for bit

  // The same device takes nothing: it already has every value.
  const auto plan = planImport(m, *back);
  CHECK(plan.changes.empty());
  CHECK(plan.skipped.empty());
  CHECK(plan.same == 6);
}

TEST_CASE("device settings: an import lists the changes in the order to write them") {
  auto from = model("A1");
  from.params.at("mix.main.input.1.pan").value = 0.0f;
  from.params.at("input.1.link").value = 1.0f;
  from.params.at("device.mode").value = enumValue(1, 3);
  from.params.at("input.1.gain").value = 0.5f;
  auto s = captureSettings(from);
  s.values.emplace("input.9.gain", 0.5);                 // no such input here
  s.values.emplace("device.rate", std::string("96 kHz"));  // read-only here
  s.values.emplace("device.mute", true);                 // the moment's state

  const auto to = model("B2");
  const auto plan = planImport(to, s);
  REQUIRE(plan.changes.size() == 4);
  CHECK(plan.changes[0].id == "device.mode");
  CHECK(plan.changes[0].from == "Off");
  CHECK(plan.changes[0].to == "On");
  CHECK(plan.changes[1].id == "input.1.link");
  CHECK(plan.changes[2].id == "input.1.gain");
  CHECK(plan.changes[2].to == "30.0 dB");
  CHECK(plan.changes[3].id == "mix.main.input.1.pan");
  CHECK(std::get<float>(plan.changes[3].value) == 0.0f);
  CHECK(plan.same == 2);
  REQUIRE(plan.skipped.size() == 3);

  const auto mix = planImport(to, s, "mix.");
  CHECK(mix.changes.size() == 1);
  CHECK(mix.skipped.empty());
}

TEST_CASE("device settings: values the device won't take are left out, with why") {
  auto s = captureSettings(model("A1"));
  s.values["device.mode"] = std::string("Turbo");
  s.values["input.1.link"] = 0.7;
  s.values["input.1.gain"] = 7.0;  // clamped to the top
  auto to = model("A1");
  to.params.at("device.mode").info.enumBlocked = {"", "", "not at this rate"};
  auto plan = planImport(to, s);
  REQUIRE(plan.skipped.size() == 2);
  CHECK(plan.skipped[0].why == "no choice \"Turbo\" here");
  CHECK(plan.skipped[1].why == "not on/off here");
  REQUIRE(plan.changes.size() == 1);
  CHECK(std::get<float>(plan.changes[0].value) == 1.0f);

  s.values["device.mode"] = std::string("Auto");
  plan = planImport(to, s);
  CHECK(plan.skipped[0].why == "not at this rate");

  CHECK_FALSE(parseSettings("{}"));
  CHECK_FALSE(parseSettings("not json"));
  CHECK(parseSettings(R"({"format": "Tormix device settings", "version": 2, "values": {}})").error().find("newer") !=
        std::string::npos);
  CHECK(parseSettings(R"({"format": "Tormix device settings", "version": 1, "values": {"a": [1]}})").error() ==
        "a: not a value");
}

namespace {
std::vector<std::string> ids(const ImportPlan& plan) {
  std::vector<std::string> out;
  for (const auto& c : plan.changes) out.push_back(c.id);
  return out;
}
}  // namespace

TEST_CASE("device settings: a link that changes writes the pair's pans again, after it") {
  auto from = model("A1");
  from.params.at("input.1.link").value = 1.0f;  // and the pan where it is on the other one
  const auto plan = planImport(model("B2"), captureSettings(from));
  CHECK(ids(plan) == std::vector<std::string>{"input.1.link", "mix.main.input.1.pan"});
  CHECK(plan.same == 4);
}

TEST_CASE("device settings: speaker switching off goes first, on goes last, then the speakers") {
  auto box = [](float mode, float a, float b, float link) {
    auto m = model("Q");
    addParam(m, "device.speakerSelectMode", ParamKind::Enum, mode);
    m.params.at("device.speakerSelectMode").info.enumLabels = {"Off", "A - B", "A - A + B"};
    addParam(m, "device.speakerA", ParamKind::Toggle, a);
    addParam(m, "device.speakerB", ParamKind::Toggle, b);
    addParam(m, "device.mainOutVolumeLink", ParamKind::Toggle, link);
    return m;
  };
  // On: the setting it blocks before it, the speakers after it (B is as here, but the mode starts with A).
  auto plan = planImport(box(0.0f, 0, 1, 0), captureSettings(box(0.5f, 0, 1, 1)));
  CHECK(ids(plan) == std::vector<std::string>{"device.mainOutVolumeLink", "device.speakerSelectMode", "device.speakerA",
                                              "device.speakerB"});
  // Off: before the setting it blocks; it has no speakers to choose.
  plan = planImport(box(0.5f, 0, 1, 0), captureSettings(box(0.0f, 0, 0, 1)));
  CHECK(ids(plan) == std::vector<std::string>{"device.speakerSelectMode", "device.mainOutVolumeLink"});
}
