#include <doctest/doctest.h>

#include "oqm/mixer/session.hpp"
#include "oqm/mock/mock_backend.hpp"
#include "oqm/surface/layout.hpp"

using namespace oqm;
using namespace oqm::surface;

namespace {

DeviceModel model3() {
  DeviceModel m;
  m.info.id = "dev";
  m.mixes = {{"main", "Main"}, {"aux1", "Phones"}};
  m.inputs = {
      {.number = 1, .id = "input.1", .hardwareLabel = "In 1", .userLabel = "Kick", .kind = ChannelKind::Analog, .stereoPartner = {}},
      {.number = 2, .id = "input.2", .hardwareLabel = "ADAT 1", .userLabel = "", .kind = ChannelKind::Digital, .stereoPartner = {}},
      {.number = 3, .id = "input.3", .hardwareLabel = "USB 1", .userLabel = "", .kind = ChannelKind::Playback, .stereoPartner = {}},
  };
  return m;
}

}  // namespace

TEST_CASE("built-in presets and defaults") {
  const auto m = model3();
  CHECK(builtinPreset(kPresetTracking, m) == std::set<int>{1, 2});
  CHECK(builtinPreset(kPresetMixing, m) == std::set<int>{1, 2, 3});
  CHECK(builtinPreset(kPresetMinimal, m) == std::set<int>{1});

  DeviceLayout l;
  l.ensureDefaults(m);
  CHECK(l.activePreset == "Mixing");
  CHECK(l.isVisible(3));
  REQUIRE(l.applyPreset(kPresetTracking));
  CHECK(l.isVisible(1));
  CHECK_FALSE(l.isVisible(3));
  CHECK_FALSE(l.presetModified);

  l.setVisible(3, true);
  CHECK(l.presetModified);
  l.saveActivePreset();
  CHECK(l.presets["Tracking"] == std::set<int>{1, 2, 3});
  CHECK_FALSE(l.presetModified);
}

TEST_CASE("labels: layout override, then device label, then hardware label") {
  const auto m = model3();
  DeviceLayout l;
  CHECK(l.labelFor(m.inputs[0]) == "Kick");
  CHECK(l.labelFor(m.inputs[1]) == "ADAT 1");
  l.channels[2].label = "Room";
  CHECK(l.labelFor(m.inputs[1]) == "Room");
}

TEST_CASE("unknown mix falls back to the first mix") {
  DeviceLayout l;
  l.mix = "aux42";
  l.ensureDefaults(model3());
  CHECK(l.mix == "main");
}

TEST_CASE("layout JSON round trip") {
  LayoutStore store;
  auto& l = store.forDevice("dev");
  l.ensureDefaults(model3());
  l.mix = "aux1";
  l.mergeStereo = false;
  l.channels[2].label = "Room";
  l.setVisible(3, false);

  auto loaded = LayoutStore::fromJson(store.toJson());
  REQUIRE(loaded);
  auto& r = loaded->forDevice("dev");
  CHECK(r.mix == "aux1");
  CHECK_FALSE(r.mergeStereo);
  CHECK(r.channels[2].label == "Room");
  CHECK_FALSE(r.isVisible(3));
  CHECK(r.presets == l.presets);
  CHECK(r.activePreset == "Mixing");

  CHECK_FALSE(LayoutStore::fromJson("not json"));
}

TEST_CASE("session: optimistic set and edit ownership") {
  MixerSession s(mock::createMockBackend());
  REQUIRE(s.start());
  s.update();
  REQUIRE(s.connected());

  // Linked pair 7/8: setting 7 mirrors to 8 on the device.
  REQUIRE(s.set("mix.main.input.7.level", 0.2f));
  CHECK(s.getFloat("mix.main.input.7.level") == 0.2f);  // optimistic
  s.update();
  CHECK(s.getFloat("mix.main.input.8.level") == 0.2f);  // mirrored echo applied

  // While held, echoes for that param are ignored.
  s.beginEdit("mix.main.input.8.level");
  REQUIRE(s.set("mix.main.input.7.level", 0.9f));  // device echoes 8 = 0.9
  s.update();
  CHECK(s.getFloat("mix.main.input.8.level") == 0.2f);
  s.endEdit("mix.main.input.8.level");

  CHECK_FALSE(s.set("does.not.exist", 1.0f));
}
