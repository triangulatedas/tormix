#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include "tormix/quantum/model.hpp"

using namespace tormix;
using namespace tormix::quantum;

TEST_CASE("native <-> canonical mapping") {
  struct Case {
    const char* native;
    const char* canonical;
  };
  const Case cases[] = {
      {"line/ch8/volume", "mix.main.input.8.level"},
      {"line/ch5/mute", "mix.main.input.5.mute"},
      {"line/ch5/pan", "mix.main.input.5.pan"},
      {"line/ch3/aux7", "mix.aux7.input.3.level"},
      {"line/ch5/48v", "input.5.phantom"},
      {"line/ch1/preampgain", "input.1.gain"},
      {"line/ch21/link", "input.21.link"},
      {"line/ch21/linkmaster", "input.21.x.linkmaster"},
      {"aux/ch2/volume", "mix.aux2.level"},
      {"aux/ch2/username", "mix.aux2.name"},
      {"main/ch1/volume", "mix.main.level"},
      {"main/ch1/color", "mix.main.color"},
      {"line/ch3/color", "input.3.color"},
      {"main/ch1/chnum", "mix.main.x.chnum"},
      {"global/dim", "device.dim"},
  };
  for (const auto& c : cases) {
    CAPTURE(c.native);
    CHECK(canonicalFromNative(c.native) == c.canonical);
    CHECK(nativeFromCanonical(c.canonical) == c.native);
  }
  CHECK_FALSE(canonicalFromNative("bogus"));
  CHECK_FALSE(canonicalFromNative("line/x5/volume"));
  CHECK_FALSE(nativeFromCanonical("mix.aux2.input.3.mute"));  // aux sends only have a level
  CHECK_FALSE(nativeFromCanonical("input.five.gain"));
}

TEST_CASE("buildModel from a minimal Synchronize message") {
  const auto sync = nlohmann::json::parse(R"({
    "id": "Synchronize",
    "children": {
      "global": {"values": {"dim": 0.0, "mixerMode": 0.5, "buildNumber": "v9.99"},
                 "strings": {"mixerMode": ["Mixer Bypass", "Analog + ADAT", "Analog"]}},
      "line": {"children": {
        "ch2": {"values": {"chnum": "In  2", "username": "Synth R", "volume": 0.5, "mute": 0.0,
                           "link": 1.0, "linkmaster": 0.0, "48v": 0.0, "preampgain": 0.4, "aux1": 0.25}},
        "ch1": {"values": {"chnum": "In  1", "username": "Synth L", "volume": 0.5, "mute": 1.0,
                           "link": 1.0, "linkmaster": 1.0, "48v": 1.0, "preampgain": 0.4, "aux1": 0.25},
                "ranges": {"preampgain": {"min": 0.0, "max": 75.0, "units": "gain.0", "curve": "linear"},
                           "volume": {"min": -96.0, "max": 10.0, "units": "gain", "curve": "fader"}}},
        "ch3": {"values": {"chnum": "USB  1", "username": "USB  1", "volume": 0.0, "trim": 0.75}}
      }},
      "aux": {"children": {"ch1": {"values": {"chnum": "Out  3/4", "username": "Out  3/4", "volume": 0.6}}}},
      "main": {"children": {"ch1": {"values": {"chnum": "Main L/R", "username": "", "volume": 0.65, "color": 0}}}}
    }
  })");

  auto model = buildModel(sync, DeviceInfo{.id = "quantum-T", .name = "Quantum Test", .serial = "T", .firmware = "", .backend = "quantum"});
  REQUIRE(model);
  CHECK(model->info.firmware == "v9.99");
  CHECK(model->caps.scenes);  // the app shows Scenes and Shift+F1-F8 only when this says so

  REQUIRE(model->inputs.size() == 3);
  CHECK(model->inputs[0].number == 1);  // sorted
  CHECK(model->inputs[0].hardwareLabel == "In 1");
  CHECK(model->inputs[0].userLabel == "Synth L");
  CHECK(model->inputs[0].stereoPartner == 2);
  CHECK(model->inputs[1].stereoPartner == 1);
  CHECK(model->inputs[2].kind == ChannelKind::Playback);
  CHECK(model->inputs[2].userLabel.empty());  // same as hardware label

  REQUIRE(model->mixes.size() == 2);
  CHECK(model->mixes[0].id == "main");
  CHECK(model->mixes[0].label == "Main L/R");
  CHECK(model->mixes[1].id == "aux1");
  CHECK(model->mixes[1].label == "Out 3/4");

  const auto* gain = model->find("input.1.gain");
  REQUIRE(gain);
  CHECK(gain->info.nativeId == "line/ch1/preampgain");
  CHECK(gain->info.max == 75.0);
  CHECK(formatValue(*gain) == "30.0 dB");

  const auto* trim = model->find("input.3.trim");  // no range from the device: -12..+12 dB
  REQUIRE(trim);
  CHECK(formatValue(*trim) == "6.0 dB");

  const auto* phantom = model->find("input.1.phantom");
  REQUIRE(phantom);
  CHECK(phantom->info.kind == ParamKind::Toggle);
  CHECK(formatValue(*phantom) == "on");

  const auto* mode = model->find("device.mixerMode");
  REQUIRE(mode);
  CHECK(mode->info.kind == ParamKind::Enum);
  CHECK(formatValue(*mode) == "Analog + ADAT");

  CHECK(model->find("mix.aux1.input.2.level"));
  CHECK(model->find("mix.aux1.level"));
  CHECK(model->find("mix.main.level"));
  CHECK(model->find("input.1.x.chnum")->info.readOnly);
}

TEST_CASE("channel colors keep every bit of the device value") {
  const auto sync = nlohmann::json::parse(R"({
    "id": "Synchronize",
    "children": {
      "line": {"children": {"ch1": {"values": {"chnum": "In 1", "color": 4291439359}}}},
      "main": {"children": {"ch1": {"values": {"chnum": "Main L/R", "color": 0}}}}
    }
  })");
  auto model = buildModel(sync, DeviceInfo{.id = "quantum-T", .name = "T", .serial = "T", .firmware = "", .backend = "quantum"});
  REQUIRE(model);
  const auto* c = model->find("input.1.color");
  REQUIRE(c);
  CHECK(c->info.kind == ParamKind::Color);
  // 0xFFCA2AFF, stored R-low (0xAABBGGRR). As a float it would have become 0xFFCA2B00.
  CHECK(formatValue(*c) == "#FF2ACA");
  CHECK(colorOf(c) == 0xFF2ACAu);
  CHECK(formatValue(*model->find("mix.main.color")).empty());  // 0 = no color
  CHECK_FALSE(colorOf(model->find("mix.main.color")));
  CHECK(colorFromDevice(0xFF2AFC38u) == "#38FC2A");  // the green picked in Universal Control
}

TEST_CASE("buildModel rejects other messages") {
  CHECK_FALSE(buildModel(nlohmann::json{{"id", "SubscriptionReply"}}, {}));
}

TEST_CASE("meter slots map to inputs, then aux mixes, then main L/R") {
  CHECK(meterId(0, 36, 14) == "input.1");
  CHECK(meterId(8, 36, 14) == "input.9");
  CHECK(meterId(35, 36, 14) == "input.36");
  CHECK(meterId(36, 36, 14) == "mix.aux1.l");
  CHECK(meterId(37, 36, 14) == "mix.aux1.r");
  CHECK(meterId(60, 36, 14) == "mix.aux13.l");  // seen with a send to Loopback 1
  CHECK(meterId(61, 36, 14) == "mix.aux13.r");
  CHECK(meterId(64, 36, 14) == "mix.main.l");
  CHECK(meterId(65, 36, 14) == "mix.main.r");
  CHECK(meterId(66, 36, 14) == "x.meter.66");
}

TEST_CASE("aux sends use the channel fader curve") {
  const auto sync = nlohmann::json::parse(R"({
    "id": "Synchronize",
    "children": {"line": {"children": {"ch1": {
      "values": {"chnum": "In 1", "volume": 0.5, "aux3": 0.7353},
      "ranges": {"volume": {"min": -96.0, "max": 10.0, "units": "gain", "curve": "fader"}}}}}}
  })");
  auto model = buildModel(sync, DeviceInfo{.id = "quantum-T", .name = "T", .serial = "T", .firmware = "", .backend = "quantum"});
  REQUIRE(model);
  const auto* send = model->find("mix.aux3.input.1.level");
  REQUIRE(send);
  CHECK(send->info.curve == Curve::Fader);
  CHECK(formatValue(*send) == "0.0 dB");
}

TEST_CASE("global settings get labels and units from Universal Control") {
  const auto sync = nlohmann::json::parse(R"({
    "id": "Synchronize",
    "children": {
      "global": {"values": {"muteButtonMode": 1.0, "speakerSelectMode": 1.0, "dimLevel": 0.6666667, "ledBrightness": 0.5555556,
                            "mainOutVolume": 0.5}},
      "line": {"children": {"ch1": {"values": {"chnum": "In 1"}}}}
    }
  })");
  auto model = buildModel(sync, DeviceInfo{.id = "quantum-T", .name = "T", .serial = "T", .firmware = "", .backend = "quantum"});
  REQUIRE(model);
  CHECK(formatValue(*model->find("device.muteButtonMode")) == "Dim");
  CHECK(formatValue(*model->find("device.speakerSelectMode")) == "A - A + B");
  CHECK(formatValue(*model->find("device.dimLevel")) == "-10.0 dB");
  CHECK(formatValue(*model->find("device.ledBrightness")) == "56%");
  CHECK(formatValue(*model->find("device.mainOutVolume")) == "-10.0 dB");
}

TEST_CASE("colors convert back to the device order") {
  CHECK(colorToDevice("#D21CF0") == 0xFFF01CD2u);
  CHECK(colorToDevice("") == 0u);
  CHECK_FALSE(colorToDevice("purple"));
  CHECK(colorFromDevice(*colorToDevice("#38FC2A")) == "#38FC2A");
}

TEST_CASE("name changes update channel and mix labels") {
  const auto sync = nlohmann::json::parse(R"({
    "id": "Synchronize",
    "children": {
      "line": {"children": {"ch1": {"values": {"chnum": "ADAT  13", "username": "ADAT  13"}}}},
      "aux": {"children": {"ch13": {"values": {"chnum": "Loopback  1", "username": "Loopback  1"}}}}
    }
  })");
  auto model = buildModel(sync, DeviceInfo{.id = "quantum-T", .name = "T", .serial = "T", .firmware = "", .backend = "quantum"});
  REQUIRE(model);
  model->find("input.1.name")->value = std::string("Test13");
  model->refreshLabel("input.1.name");
  CHECK(model->inputs[0].userLabel == "Test13");
  model->find("input.1.name")->value = std::string("ADAT 13");
  model->refreshLabel("input.1.name");
  CHECK(model->inputs[0].userLabel.empty());  // same as the hardware label
  model->find("mix.aux13.name")->value = std::string("Mon Test");
  model->refreshLabel("mix.aux13.name");
  CHECK(model->mixes[0].label == "Mon Test");
  CHECK(model->mixes[0].hardwareLabel == "Loopback 1");
}
