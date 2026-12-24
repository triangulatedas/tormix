#include <doctest/doctest.h>

#include "tormix/mixer/session.hpp"
#include "tormix/mock/mock_backend.hpp"
#include "tormix/surface/layout.hpp"
#include "tormix/surface/stereo.hpp"

using namespace tormix;
using namespace tormix::surface;

namespace {

DeviceModel model3() {
  DeviceModel m;
  m.info.id = "dev";
  m.mixes = {{"main", "Main", "Main L/R"}, {"aux1", "Phones", "Out 3/4"}};
  m.inputs = {
      {.number = 1, .id = "input.1", .hardwareLabel = "In 1", .userLabel = "Kick", .kind = ChannelKind::Analog, .stereoPartner = {}},
      {.number = 2, .id = "input.2", .hardwareLabel = "ADAT 1", .userLabel = "", .kind = ChannelKind::Digital, .stereoPartner = {}},
      {.number = 3, .id = "input.3", .hardwareLabel = "USB 1", .userLabel = "", .kind = ChannelKind::Playback, .stereoPartner = {}},
  };
  return m;
}

}  // namespace

TEST_CASE("scenes: a scene shows its channels - hiding one changes the scene") {
  const auto m = model3();
  DeviceLayout l;
  l.ensureDefaults(m);
  CHECK(l.isVisible(1));
  CHECK(l.isVisible(3));
  CHECK_FALSE(l.sceneModified);  // no scene yet: nothing to change
  l.setVisible(3, false);
  CHECK_FALSE(l.sceneModified);

  l.sceneStored("Band", m);
  CHECK(l.activeScene == "Band");
  CHECK(l.sceneChannels.at("Band") == std::set<int>{1, 2});
  l.setVisible(3, true);
  CHECK(l.sceneModified);
  l.setVisible(3, false);  // back as the scene has it: not changed any more
  CHECK_FALSE(l.sceneModified);
  l.setVisible(3, true);
  CHECK(l.sceneModified);

  // A scene with no channels stored (made on the device): every channel.
  l.setVisible(1, false);
  l.sceneRecalled("Made on the Quantum", m);
  CHECK(l.activeScene == "Made on the Quantum");
  CHECK_FALSE(l.sceneModified);
  CHECK(l.isVisible(1));
  CHECK(l.isVisible(3));

  l.sceneRecalled("Band", m);
  CHECK(l.isVisible(1));
  CHECK_FALSE(l.isVisible(3));
  CHECK_FALSE(l.sceneModified);

  l.sceneDeleted("Band");
  CHECK(l.activeScene.empty());
  CHECK_FALSE(l.sceneChannels.contains("Band"));
}

TEST_CASE("All channels shows everything for a moment and changes nothing") {
  const auto m = model3();
  DeviceLayout l;
  l.ensureDefaults(m);
  l.setVisible(3, false);
  l.sceneStored("Band", m);
  l.showAll = true;
  CHECK(l.isVisible(3));
  CHECK_FALSE(l.isChosen(3));
  CHECK_FALSE(l.sceneModified);
  l.showAll = false;
  CHECK_FALSE(l.isVisible(3));
}

TEST_CASE("older layouts: views are dropped, the channels shown stay") {
  const auto loaded = LayoutStore::fromJson(R"({"devices":{"dev":{"activePreset":"Used channels",
      "presets":{"Mixing":[1,2,3],"Used channels":[1]},"channels":{"2":{"visible":false}}}}})");
  REQUIRE(loaded);
  auto store = *loaded;
  auto& l = store.forDevice("dev");
  CHECK(l.sceneChannels.empty());
  CHECK(l.activeScene.empty());
  CHECK(l.isVisible(1));
  CHECK_FALSE(l.isVisible(2));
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

TEST_CASE("layout: a field of the wrong type costs that field, not the rest") {
  const auto store = LayoutStore::fromJson(
      R"({"showFps":"yes","view":"midi","shortcuts":{"play":3},"devices":{"mock":{"mix":7,"colorStrips":true,"softLinks":"x",)"
      R"("channels":{"1":{"label":"Vox","visible":"no"},"two":{"label":"?"}},"sceneChannels":{"A":[1,2],"B":"x"}},"bad":5}})");
  REQUIRE(store);
  CHECK(store->showFps);
  CHECK(store->view == AppView::Midi);
  auto copy = *store;
  const auto& d = copy.forDevice("mock");
  CHECK(d.mix == "main");
  CHECK(d.colorStrips);
  REQUIRE(d.channels.size() == 1);
  CHECK(d.channels.at(1).label == "Vox");
  CHECK(d.channels.at(1).visible);
  CHECK(d.sceneChannels.at("A").size() == 2);
}

TEST_CASE("layout JSON round trip") {
  LayoutStore store;
  auto& l = store.forDevice("dev");
  l.ensureDefaults(model3());
  l.mix = "aux1";
  l.mergeStereo = false;
  l.colorStrips = true;
  l.lastAux = "aux1";
  l.activeRoutes = {"aux1"};
  l.showSends = true;
  store.shortcuts["faders.toggle"] = "F";
  store.view = AppView::Midi;
  store.showFps = false;
  store.keepRunning = false;
  store.projectsFolder = "/Volumes/Studio/Reels";
  l.channels[2].label = "Room";
  l.setVisible(3, false);
  l.sceneStored("Band", model3());
  l.setVisible(1, false);
  l.showAll = true;

  auto loaded = LayoutStore::fromJson(store.toJson());
  REQUIRE(loaded);
  auto& r = loaded->forDevice("dev");
  CHECK(r.mix == "aux1");
  CHECK_FALSE(r.mergeStereo);
  CHECK(r.colorStrips);
  CHECK(r.lastAux == "aux1");
  CHECK(r.activeRoutes == std::set<std::string>{"aux1"});
  CHECK(r.showSends);
  CHECK_FALSE(r.showReturns);
  CHECK(loaded->shortcuts.at("faders.toggle") == "F");
  CHECK(loaded->view == AppView::Midi);
  CHECK_FALSE(loaded->showFps);
  CHECK_FALSE(loaded->keepRunning);
  CHECK(LayoutStore::fromJson("{}")->keepRunning);  // on unless switched off
  CHECK(loaded->projectsFolder == "/Volumes/Studio/Reels");
  CHECK(LayoutStore::fromJson("{}")->projectsFolder.empty());  // the default
  CHECK(r.channels[2].label == "Room");
  CHECK_FALSE(r.isVisible(3));
  CHECK(r.sceneChannels == l.sceneChannels);
  CHECK(r.activeScene == "Band");
  CHECK(r.sceneModified);
  CHECK_FALSE(r.showAll);  // for a moment only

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

TEST_CASE("software link: which parameters follow") {
  auto m = mock::makeMockModel();  // 5/6 and 7/8 are hardware linked
  DeviceLayout l;
  l.setSoftLink(2, true);  // stored by the odd channel
  CHECK(l.softLinks == std::set<int>{1});
  CHECK(l.softPartner(m, 1) == 2);
  CHECK(l.softPartner(m, 2) == 1);
  CHECK_FALSE(l.softPartner(m, 3));

  using V = std::vector<std::string>;
  CHECK(linkedTargets(l, m, "mix.main.input.1.level") == V{"mix.main.input.1.level", "mix.main.input.2.level"});
  CHECK(linkedTargets(l, m, "mix.aux1.input.2.level") == V{"mix.aux1.input.2.level", "mix.aux1.input.1.level"});
  CHECK(linkedTargets(l, m, "mix.main.input.1.mute") == V{"mix.main.input.1.mute", "mix.main.input.2.mute"});
  CHECK(linkedTargets(l, m, "mix.main.input.2.solo") == V{"mix.main.input.2.solo", "mix.main.input.1.solo"});
  // not linked: pan and preamp
  CHECK(linkedTargets(l, m, "mix.main.input.1.pan") == V{"mix.main.input.1.pan"});
  CHECK(linkedTargets(l, m, "input.1.gain") == V{"input.1.gain"});
  CHECK(linkedTargets(l, m, "input.1.phantom") == V{"input.1.phantom"});
  // unlinked channel
  CHECK(linkedTargets(l, m, "mix.main.input.3.level") == V{"mix.main.input.3.level"});

  // A hardware link wins over a stale software link.
  l.setSoftLink(5, true);
  CHECK_FALSE(l.softPartner(m, 5));
  CHECK(linkedTargets(l, m, "mix.main.input.5.level") == V{"mix.main.input.5.level"});
}

TEST_CASE("software links survive the JSON round trip") {
  LayoutStore store;
  store.forDevice("dev").setSoftLink(3, true);
  auto loaded = LayoutStore::fromJson(store.toJson());
  REQUIRE(loaded);
  CHECK(loaded->forDevice("dev").softLinks == std::set<int>{3});
}

TEST_CASE("hardware link changes update stereo pairs (session + mock)") {
  MixerSession s(mock::createMockBackend());
  REQUIRE(s.start());
  s.update();
  REQUIRE(s.connected());
  CHECK(s.model()->input(5)->stereoPartner == 6);
  CHECK_FALSE(s.model()->input(1)->stereoPartner);

  // Unlink 5/6 on the "device": both channels become independent, pans centred.
  REQUIRE(s.set("input.5.link", 0.0f));
  CHECK_FALSE(s.model()->input(5)->stereoPartner);  // optimistic
  s.update();
  CHECK_FALSE(s.model()->input(6)->stereoPartner);
  CHECK(s.getFloat("input.6.link") == 0.0f);
  CHECK(s.getFloat("mix.main.input.5.pan") == 0.5f);

  // Link 1/2.
  REQUIRE(s.set("input.1.link", 1.0f));
  s.update();
  CHECK(s.model()->input(1)->stereoPartner == 2);
  CHECK(s.model()->input(2)->stereoPartner == 1);
  CHECK(s.getFloat("mix.main.input.1.pan") == 0.0f);
  CHECK(s.getFloat("mix.main.input.2.pan") == 1.0f);
}

TEST_CASE("stereo width <-> symmetric pans (as the Quantum does it)") {
  CHECK(surface::widthFromPans(0.0f, 1.0f) == 1.0f);
  CHECK(surface::widthFromPans(0.5f, 0.5f) == 0.0f);
  CHECK(surface::widthFromPans(0.108f, 0.892f) == doctest::Approx(0.784f));
  CHECK(surface::widthFromPans(0.9f, 0.1f) == 0.0f);  // never negative
  CHECK(surface::pansForWidth(1.0f) == std::pair{0.0f, 1.0f});
  CHECK(surface::pansForWidth(0.0f) == std::pair{0.5f, 0.5f});
  CHECK(surface::pansForWidth(0.5f) == std::pair{0.25f, 0.75f});
  CHECK(surface::pansForWidth(2.0f) == std::pair{0.0f, 1.0f});  // clamped
}

TEST_CASE("active routes that the device does not have are dropped") {
  DeviceLayout l;
  l.activeRoutes = {"aux1", "aux9", "main"};
  l.ensureDefaults(model3());
  CHECK(l.activeRoutes == std::set<std::string>{"aux1"});
}

TEST_CASE("layout store: controller settings round trip, off by default") {
  tormix::surface::LayoutStore store;
  CHECK(store.controller.surfaces.empty());
  store.controller = {{{"xtouch", "X-Touch INT", true}, {"keylab-mk2", "KeyLab mkII 88 DAW", false}}, false, true};
  auto back = tormix::surface::LayoutStore::fromJson(store.toJson());
  REQUIRE(back);
  CHECK(back->controller == store.controller);
}

TEST_CASE("layout store: the one controller from before becomes the first surface") {
  const std::string j =
      R"({"controller": {"unit": "keylab-mk2", "port": "KeyLab mkII 88 DAW", "enabled": true, "releaseForDaw": true}})";
  auto back = tormix::surface::LayoutStore::fromJson(j);
  REQUIRE(back);
  REQUIRE(back->controller.surfaces.size() == 1);
  CHECK(back->controller.surfaces[0] == tormix::surface::SurfaceSettings{"keylab-mk2", "KeyLab mkII 88 DAW", true});
}

TEST_CASE("layout: devices in use, focus and links round-trip") {
  LayoutStore s;
  CHECK(s.devices == std::vector<std::string>{"quantum", "scarlett2"});  // default
  s.devices = {"scarlett2"};
  s.focus = "scarlett2";
  s.links.push_back(DeviceLink{.from = "scarlett2", .fromPrefix = "route.adat.", .count = 8, .to = "quantum",
                               .toFirst = "ADAT 9"});
  auto back = LayoutStore::fromJson(s.toJson());
  REQUIRE(back);
  CHECK(back->devices == s.devices);
  CHECK(back->focus == "scarlett2");
  REQUIRE(back->links.size() == 1);
  CHECK(back->links[0] == s.links[0]);
}

TEST_CASE("layout: the older ADAT expander setting becomes a device link") {
  auto s = LayoutStore::fromJson(R"({"expander": {"enabled": true, "mixerAdatFirst": 9}})");
  REQUIRE(s);
  REQUIRE(s->links.size() == 1);
  CHECK(s->links[0].from == "scarlett2");
  CHECK(s->links[0].fromPrefix == "route.adat.");
  CHECK(s->links[0].to == "quantum");
  CHECK(s->links[0].toFirst == "ADAT 9");

  auto off = LayoutStore::fromJson(R"({"expander": {"enabled": false}})");
  REQUIRE(off);
  CHECK(off->links.empty());
  // Once links are saved, the old setting no longer counts (removing the link sticks).
  auto saved = LayoutStore::fromJson(R"({"expander": {"enabled": true}, "links": []})");
  REQUIRE(saved);
  CHECK(saved->links.empty());
}

TEST_CASE("layout: other gear and its cables survive JSON") {
  LayoutStore store;
  store.gear.push_back({"ultragain", "Ultragain", {{"ADAT out", 8}}});
  store.links.push_back({.from = "gear:ultragain", .fromPrefix = "ADAT out", .count = 8, .to = "quantum", .toFirst = "ADAT 9"});
  const auto back = LayoutStore::fromJson(store.toJson());
  REQUIRE(back);
  CHECK(back->gear == store.gear);
  CHECK(back->links == store.links);
  REQUIRE(back->gearFor("gear:ultragain"));
  CHECK(back->gearFor("gear:ultragain")->name == "Ultragain");
  CHECK(back->gearFor("scarlett2") == nullptr);
  CHECK(back->gearFor("gear:nothing") == nullptr);
}

TEST_CASE("layout: output names kept by Tormix for devices that can't store them") {
  LayoutStore store;
  auto& l = store.forDevice("scarlett");
  l.mixLabels["mixA"] = "Phones";
  l.channels[3].label = "D-05 L";
  auto back = LayoutStore::fromJson(store.toJson());
  REQUIRE(back);
  auto& r = back->forDevice("scarlett");
  CHECK(r.mixLabelFor(Mix{"mixA", "Mix A", "Mix A"}) == "Phones");
  CHECK(r.mixLabelFor(Mix{"mixB", "Mix B", "Mix B"}) == "Mix B");
  CHECK(r.channels.at(3).label == "D-05 L");
}

TEST_CASE("layout: views and pages saved by name, unknown names refused") {
  for (const auto v : {AppView::Mixer, AppView::Midi, AppView::Recorder}) CHECK(appViewFrom(appViewName(v)) == v);
  for (const auto p : {DevicePage::Default, DevicePage::Mixer, DevicePage::Routing}) CHECK(devicePageFrom(devicePageName(p)) == p);
  CHECK_FALSE(appViewFrom("mixr"));
  CHECK_FALSE(devicePageFrom("strips"));
  CHECK(std::string_view(devicePageName(DevicePage::Default)).empty());
  // A layout with an unknown view or page reads as the defaults.
  const auto read = LayoutStore::fromJson(R"({"view": "nope", "devices": {"q": {"page": "nope"}}})");
  REQUIRE(read);
  CHECK(read->view == AppView::Mixer);
}

TEST_CASE("layout: the loopback sends Tormix turned on are kept") {
  LayoutStore store;
  store.loopbackSends = {{"quantum-1", "mix.loop1.input.5.level"}, {"quantum-1", "mix.loop1.input.6.level"}};
  auto back = LayoutStore::fromJson(store.toJson());
  REQUIRE(back);
  CHECK(back->loopbackSends == store.loopbackSends);
  back = LayoutStore::fromJson(R"({"version": 1, "loopbackSends": [3, {"device": "q"}, {"device": "q", "send": "a"}]})");
  REQUIRE(back);
  CHECK(back->loopbackSends.size() == 1);
}
