#include "tormix/system/system_backend.hpp"
#include "tormix/platform/json.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/files.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <thread>

#include <nlohmann/json.hpp>

#include "tormix/audio/devices.hpp"
#include "tormix/audio/output.hpp"
#include "tormix/audio/computer_sound.hpp"
#include "tormix/audio/playing_meter.hpp"
#include "tormix/audio/soft_mixer.hpp"
#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/mixer/soft_model.hpp"

namespace tormix::system {

using json = nlohmann::ordered_json;  // the state file keeps its fields in order
using Clock = std::chrono::steady_clock;

namespace {

std::string mixId(int k) { return k == 0 ? std::string("main") : std::format("aux{}", k); }

// "Out 1/2"; a mono last output: "Out 5".
std::string pairLabel(int k, int outputs) {
  const int a = 2 * k + 1;
  if (outputs <= 0) return "No outputs";
  return a + 1 <= outputs ? std::format("Out {}/{}", a, a + 1) : std::format("Out {}", a);
}

// Interfaces whose USB send (what reaches the computer's inputs) is chosen by their maker's
// app with a vendor request. Soundcraft Notepad-8FX: as Soundcraft's Control Panel sends it
// (request 0x10, data 00 00 04 00 <choice> 00 00 00). The first choice is the factory one
// and `loops`: the mix holds what the computer plays (the USB return on channels 7/8), so
// In 1/2 would feed back through Tormix's mixer: they're blocked while it's chosen. Tormix
// can't read the setting back (neither does Soundcraft's app): it sends what the user chose.
struct UsbSource {
  std::string_view device;  // in audio::SystemDevice::name ("Soundcraft: Notepad-8FX" on the Mac, "Speakers (Notepad-8FX)" on Windows)
  std::uint16_t vendor, product;
  std::vector<std::pair<std::uint8_t, std::string>> choices;  // what the device takes, its name
  std::size_t loops = 0;                                       // the choice that carries the computer's playback
};
// Why In 1/2 are blocked with choice `index`; "" when they aren't.
std::string_view blockedWhy(const UsbSource& u, std::size_t index) {
  return index == u.loops ? "The mixer sends its main mix to In 1/2, with what Tormix plays in it: hearing them here "
                            "would feed back. Choose another USB source in the device's settings. They still record"
                          : "";
}
// Interfaces whose inputs always carry their own output, with what Tormix plays into them:
// the INTEGRA-7 sends its whole output to the computer, and plays USB audio in its Ext part
// (System > Sound > Ext Part Source Select = USB AUDIO; not in its SysEx map, so Tormix
// can't tell). Their inputs record but are never heard through the mixer.
std::string_view loopWhy(std::string_view device) {
  if (device.contains("INTEGRA-7"))  // "Roland: INTEGRA-7 ..." on the Mac, "OUT (INTEGRA-7)" on Windows
    return "The INTEGRA-7 sends its whole output to In 1/2, with what Tormix plays in it: hearing them here would "
           "feed back. They still record";
  return {};
}
const UsbSource* usbSourceOf(std::string_view device) {
  static const std::vector<UsbSource> known{
      {"Notepad-8FX", 0x05fc, 0x0031, {{3, "Mix L+R"}, {0, "Mic input 1+2"}, {1, "Stereo input 3+4"}, {2, "Stereo input 5+6"}}, 0},
  };
  for (const auto& u : known)
    if (device.contains(u.device)) return &u;
  return nullptr;
}
float flt(const DeviceModel& m, const std::string& id, float fallback = 0.0f) {
  const auto* p = m.find(id);
  const auto* f = p ? std::get_if<float>(&p->value) : nullptr;
  return f ? *f : fallback;
}
bool on(const DeviceModel& m, const std::string& id) { return flt(m, id) >= 0.5f; }
float dbToGain(double db) { return db <= kFaderFloorDb ? 0.0f : static_cast<float>(platform::dbToGain(db)); }  // the faders' own floor

// What the driver controls (not the mix): never in scenes or the state file.
bool hardwareParam(std::string_view id) {
  if (id.starts_with("output.") || id == "device.latency" || id == "device.inputsHeard" || id == "device.systemVolume") return true;
  const auto ip = splitInputParam(id);
  return ip && ip->prefix.empty() && (ip->rest == "gain" || ip->rest == "blocked");
}
// What a scene holds: the mix and the names, not the device's settings.
bool sceneParam(std::string_view id) { return !hardwareParam(id) && !id.starts_with("device."); }

}  // namespace

std::string systemDeviceId(const std::string& name) {
  std::string out = "system-";
  bool dash = false;
  for (const char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
      dash = false;
    } else if (!dash && out.back() != '-') {
      out.push_back('-');
      dash = true;
    }
  }
  while (out.back() == '-') out.pop_back();
  return out;
}

DeviceModel makeSystemModel(const DeviceShape& d) {
  DeviceModel m;
  m.info = DeviceInfo{.id = systemDeviceId(d.name), .name = d.shortName.empty() ? d.name : d.shortName, .serial = d.uid,
                      .firmware = {}, .backend = "system"};
  m.caps = Capabilities{.preamps = false, .sends = true, .routing = false, .stereoLink = true, .meters = true, .scenes = true};
  const int ins = static_cast<int>(d.inputNames.size()), outs = static_cast<int>(d.outputNames.size());
  const int mixes = std::max(1, (outs + 1) / 2);
  for (int k = 0; k < mixes; ++k) {
    const auto label = pairLabel(k, outs);
    m.mixes.push_back(Mix{mixId(k), k == 0 ? std::format("Main ({})", label) : label, label});
  }
  for (int n = 1; n <= ins + outs; ++n) {
    const bool playback = n > ins;
    const int index = playback ? n - ins : n;  // 1-based within its kind
    std::string hw;
    if (playback) {
      hw = std::format("Play {}", index);
    } else {
      hw = d.inputNames[static_cast<std::size_t>(n - 1)];
      if (hw.empty()) hw = std::format("In {}", index);
    }
    // Playback pairs start linked, like the instruments that play into them.
    std::optional<int> partner;
    if (playback && index % 2 == 1 && index + 1 <= outs) partner = n + 1;
    if (playback && index % 2 == 0) partner = n - 1;
    m.inputs.push_back(Channel{.number = n, .id = std::format("input.{}", n), .hardwareLabel = hw, .userLabel = {},
                               .kind = playback ? ChannelKind::Playback : ChannelKind::Analog, .stereoPartner = partner});
    addParam(m, std::format("input.{}.name", n), ParamKind::Text, std::string{});
    addParam(m, std::format("input.{}.color", n), ParamKind::Color, std::string{});
    addParam(m, std::format("input.{}.link", n), ParamKind::Toggle, partner ? 1.0f : 0.0f);
    if (!playback) addParam(m, std::format("input.{}.trim", n), ParamKind::Continuous, 0.5f, -24, 24, "gain");
    for (int k = 0; k < mixes; ++k) {
      // At first: each playback channel on the outputs of its own number (as without a mixer),
      // the inputs down (heard only when the user raises them).
      const bool home = playback && (index - 1) / 2 == k;
      addParam(m, std::format("mix.{}.input.{}.level", mixId(k), n), ParamKind::Continuous,
               home ? static_cast<float>(dbToFader(0.0)) : 0.0f, kFaderFloorDb, 10, "gain", Curve::Fader);
    }
    addParam(m, std::format("mix.main.input.{}.mute", n), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("mix.main.input.{}.solo", n), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("mix.main.input.{}.pan", n), ParamKind::Continuous,
             partner ? (n < *partner ? 0.0f : 1.0f) : 0.5f);
  }
  for (int k = 0; k < mixes; ++k) {
    const auto id = mixId(k);
    addParam(m, std::format("mix.{}.level", id), ParamKind::Continuous, static_cast<float>(dbToFader(0.0)), kFaderFloorDb, 10,
             "gain", Curve::Fader);
    addParam(m, std::format("mix.{}.mute", id), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("mix.{}.name", id), ParamKind::Text, std::string{});
  }
  addParam(m, "device.mixInTormix", ParamKind::Toggle, 1.0f, 0, 1, {}, Curve::Linear, "Mix in Tormix", "Device");
  addParam(m, "device.mute", ParamKind::Toggle, 0.0f);
  addParam(m, "device.dim", ParamKind::Toggle, 0.0f);
  m.params.at("device.mute").info.transient = true;  // the moment's state, not settings
  m.params.at("device.dim").info.transient = true;
  addParam(m, "device.latency", ParamKind::Text, std::string("—"), 0, 1, {}, Curve::Linear, "Input to output", "Device", true);
  addParam(m, "device.inputsHeard", ParamKind::Toggle, 1.0f, 0, 1, {}, Curve::Linear, {}, {}, true);
  // Linux: the interface's own volume in the system, when it isn't 100 % (empty when it is).
  addParam(m, "device.systemVolume", ParamKind::Text, std::string{}, 0, 1, {}, Curve::Linear, {}, {}, true);
  if (const auto why = loopWhy(d.name); !why.empty())
    for (int n = 1; n <= ins; ++n)
      addParam(m, std::format("input.{}.blocked", n), ParamKind::Text, std::string(why), 0, 1, {}, Curve::Linear, {}, {}, true);
  if (const auto* u = usbSourceOf(d.name)) {
    addParam(m, "device.usbSource", ParamKind::Enum, 0.0f, 0, 1, {}, Curve::Linear, "USB source", "Device");
    auto& labels = m.find("device.usbSource")->info.enumLabels;
    for (const auto& c : u->choices) labels.push_back(std::format("{} to In 1/2", c.second));
    // Why an input can't be heard ("" = it can): read-only, set with the source.
    for (int n = 1; n <= std::min(2, ins); ++n)
      addParam(m, std::format("input.{}.blocked", n), ParamKind::Text, std::string(blockedWhy(*u, 0)), 0, 1, {}, Curve::Linear, {}, {}, true);
  }
  m.refreshStereoPairs();
  return m;
}

Gains gainsOf(const DeviceModel& m, int inputs) {
  Gains g;
  g.mixing = on(m, "device.mixInTormix");
  const int channels = static_cast<int>(m.inputs.size());
  bool anySolo = false;
  for (int n = 1; n <= channels; ++n) anySolo = anySolo || on(m, std::format("mix.main.input.{}.solo", n));
  const float master = (on(m, "device.mute") ? 0.0f : 1.0f) * (on(m, "device.dim") ? dbToGain(-20.0) : 1.0f);
  for (std::size_t k = 0; k < m.mixes.size(); ++k) {
    const auto& id = m.mixes[k].id;
    g.mix.push_back(on(m, std::format("mix.{}.mute", id)) ? 0.0f
                                                          : master * dbToGain(faderToDb(flt(m, std::format("mix.{}.level", id)))));
    auto& row = g.channel.emplace_back();
    for (int n = 1; n <= channels; ++n) {
      float level = dbToGain(faderToDb(flt(m, std::format("mix.{}.input.{}.level", id, n))));
      if (const auto* b = m.find(std::format("input.{}.blocked", n)); b && !std::get<std::string>(b->value).empty()) level = 0.0f;
      if (n <= inputs) level *= dbToGain(-24.0 + 48.0 * flt(m, std::format("input.{}.trim", n), 0.5f));
      if (id == "main") {
        if (on(m, std::format("mix.main.input.{}.mute", n))) level = 0.0f;
        const auto* ch = m.input(n);
        const bool soloed = on(m, std::format("mix.main.input.{}.solo", n)) ||
                            (ch && ch->stereoPartner && on(m, std::format("mix.main.input.{}.solo", *ch->stereoPartner)));
        if (anySolo && !soloed) level = 0.0f;
      }
      // Constant power: a centred mono channel is -3 dB on each side, a hard-panned one 0 dB.
      const double pan = std::clamp(flt(m, std::format("mix.main.input.{}.pan", n), 0.5f), 0.0f, 1.0f);
      const auto l = static_cast<float>(std::cos(pan * std::numbers::pi / 2)), r = static_cast<float>(std::sin(pan * std::numbers::pi / 2));
      row.emplace_back(level * (l < 1e-6f ? 0.0f : l), level * (r < 1e-6f ? 0.0f : r));
    }
  }
  return g;
}

namespace {

class SystemBackend final : public IMixerBackend {
 public:
  explicit SystemBackend(BackendOptions o) : options_(std::move(o)) {}
  ~SystemBackend() override { stop(); }

  [[nodiscard]] std::string_view name() const override { return "system"; }

  std::expected<void, Error> start() override {
    if (thread_.joinable()) return {};
    if (options_.device.empty()) return std::unexpected(Error{Error::Code::InvalidArgument, "no audio device named"});
    thread_ = std::jthread([this](std::stop_token st) { run(st); });
    return {};
  }

  void stop() override {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    thread_.join();
    thread_ = {};
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    std::scoped_lock lock(mutex_);
    if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "the device isn't there"});
    auto checked = checkSet(*model_, deviceId, paramId, std::move(value));
    if (!checked) return std::unexpected(checked.error());
    value = std::move(*checked);
    setLocked(std::string(paramId), value);
    if (paramId == "device.usbSource") sendUsbSourceLocked(true);
    const auto paired = pairedChanges(*model_, paramId, value);
    for (const auto& [id, v] : paired.writes) {
      setLocked(id, v);
    }
    if (paired.linked) model_->refreshStereoPairs();
    model_->refreshLabel(paramId);
    gainsDirty_ = true;
    if (!hardwareParam(paramId)) changedAt_ = Clock::now(), saveDirty_ = true;
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

  std::expected<void, Error> requestScenes() override {
    std::scoped_lock lock(mutex_);
    if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "the device isn't there"});
    pushScenesLocked();
    return {};
  }
  std::expected<void, Error> storeScene(std::string_view name) override {
    std::scoped_lock lock(mutex_);
    if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "the device isn't there"});
    auto& snap = scenes_[std::string(name)];
    snap.clear();
    for (const auto& [id, p] : model_->params)
      if (sceneParam(id)) snap[id] = p.value;
    events_.push(SceneEvent{model_->info.id, SceneEvent::Kind::Stored, std::string(name)});
    pushScenesLocked();
    saveDirty_ = true;
    return {};
  }
  std::expected<void, Error> recallScene(std::string_view name) override {
    std::scoped_lock lock(mutex_);
    if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "the device isn't there"});
    auto it = scenes_.find(std::string(name));
    if (it == scenes_.end()) return std::unexpected(Error{Error::Code::NotFound, "no such scene"});
    for (const auto& [id, v] : it->second)
      if (model_->find(id)) putLocked(id, v);
    model_->refreshStereoPairs();
    for (const auto& [id, v] : it->second) model_->refreshLabel(id);
    gainsDirty_ = saveDirty_ = true;
    events_.push(SceneEvent{model_->info.id, SceneEvent::Kind::Recalled, std::string(name)});
    return {};
  }
  std::expected<void, Error> deleteScene(std::string_view name) override {
    std::scoped_lock lock(mutex_);
    if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "the device isn't there"});
    if (!scenes_.erase(std::string(name))) return std::unexpected(Error{Error::Code::NotFound, "no such scene"});
    events_.push(SceneEvent{model_->info.id, SceneEvent::Kind::Deleted, std::string(name)});
    pushScenesLocked();
    saveDirty_ = true;
    return {};
  }

 private:
  // ---- the model ----
  void putLocked(const std::string& id, const ParamValue& v) {
    auto* p = model_->find(id);
    if (!p || p->value == v) return;
    p->value = v;
    events_.push(ValueChangedEvent{model_->info.id, id, v});
  }

  // A change from set(): the driver's own controls are confirmed once written (flushHardware).
  void setLocked(const std::string& id, const ParamValue& v) {
    if (!hardware_.contains(id)) return putLocked(id, v);
    model_->find(id)->value = v;
    writeHardwareLocked(id, v);
  }

  void pushScenesLocked() { events_.push(scenesEvent(model_ ? model_->info.id : std::string{}, scenes_)); }

  [[nodiscard]] std::filesystem::path stateFile() const {
    if (options_.stateDir.empty()) return {};
    return options_.stateDir / (systemDeviceId(options_.device) + ".json");
  }

  static json valueJson(const ParamValue& v) {
    if (const auto* f = std::get_if<float>(&v)) return *f;
    return std::get<std::string>(v);
  }
  static std::optional<ParamValue> valueOf(const json& j) {
    if (j.is_number()) return ParamValue{j.get<float>()};
    if (j.is_string()) return ParamValue{j.get<std::string>()};
    return std::nullopt;
  }

  void loadStateLocked() {
    std::string unreadable;
    const auto root = platform::readJsonObject<json>(stateFile(), unreadable);
    if (!unreadable.empty()) events_.push(LogEvent{LogEvent::Level::Warn, std::format("{}: {}", shape_.shortName, unreadable)});
    if (auto ps = root.find("params"); ps != root.end() && ps->is_object())
      for (const auto& [id, v] : ps->items())
        if (auto* p = model_->find(id); p && !hardwareParam(id) && !p->info.readOnly)
          if (auto val = valueOf(v); val && val->index() == p->value.index()) p->value = *val;
    if (auto ss = root.find("scenes"); ss != root.end() && ss->is_object())
      for (const auto& [name, snap] : ss->items()) {
        auto& s = scenes_[name];
        for (const auto& [id, v] : snap.items())
          if (auto val = valueOf(v)) s[id] = *val;
      }
    model_->refreshStereoPairs();
    for (const auto& [id, p] : model_->params) model_->refreshLabel(id);
  }

  void saveStateLocked() {
    const auto file = stateFile();
    if (file.empty() || !model_) return;
    json root;
    root["device"] = options_.device;
    json params = json::object();
    for (const auto& [id, p] : model_->params)
      if (!hardwareParam(id) && !p.info.readOnly) params[id] = valueJson(p.value);
    root["params"] = std::move(params);
    json scenes = json::object();
    for (const auto& [name, snap] : scenes_) {
      json s = json::object();
      for (const auto& [id, v] : snap) s[id] = valueJson(v);
      scenes[name] = std::move(s);
    }
    root["scenes"] = std::move(scenes);
    // A backend has no status line; the mix is kept in memory and saved again on the next change.
    (void)platform::writeFileAtomic(file, platform::jsonText(root) + "\n");
  }

  // ---- the driver's own controls (docs/INTERFACES.md) ----
  void addHardwareLocked() {
    const auto controls = audio::volumeControls(options_.device);
    const int ins = shape_.inputs();
    hardware_.clear();
    auto find = [&](bool input, int ch) -> const audio::VolumeControl* {
      for (const auto& c : controls)
        if (c.input == input && c.channel == ch) return &c;
      return nullptr;
    };
    // Outputs: a volume and mute per pair, from its left channel; else the whole device's.
    const int outs = shape_.outputs();
    const bool perChannel = std::ranges::any_of(controls, [](const auto& c) { return !c.input && c.channel > 0; });
    for (int k = 0; k < std::max(1, (outs + 1) / 2); ++k) {
      const int left = 2 * k + 1;
      const auto* c = perChannel ? find(false, left) : (k == 0 ? find(false, 0) : nullptr);
      if (!c) continue;
      const int ch = perChannel ? left : 0;
      const std::string label = ch == 0 ? std::string("Output") : pairLabel(k, outs);
      const std::string base = std::format("output.{}", k + 1);
      if (c->hasVolume) {
        addParam(*model_, base + ".volume", ParamKind::Continuous, 0.0f, c->minDb, c->maxDb, "gain", Curve::Linear, label,
                 "Interface");
        hardware_[base + ".volume"] = {false, ch, ch && left + 1 <= outs && find(false, left + 1) ? left + 1 : 0, c->minDb, c->maxDb};
      }
      if (c->hasMute) {
        addParam(*model_, base + ".mute", ParamKind::Toggle, 0.0f, 0, 1, {}, Curve::Linear, label, "Interface");
        hardware_[base + ".mute"] = {false, ch, ch && left + 1 <= outs && find(false, left + 1) ? left + 1 : 0, 0, 0};
      }
    }
    // Inputs: a gain where the driver has an input volume.
    for (int n = 1; n <= ins; ++n) {
      const auto* c = find(true, n);
      if (!c || !c->hasVolume) continue;
      const auto id = std::format("input.{}.gain", n);
      addParam(*model_, id, ParamKind::Continuous, 0.0f, c->minDb, c->maxDb, "gain");
      hardware_[id] = {true, n, 0, c->minDb, c->maxDb};
      model_->caps.preamps = true;
    }
    readHardwareLocked();
  }

  struct Hardware {
    bool input = false;
    int channel = 0, second = 0;  // second: the pair's right channel, set together
    double minDb = 0, maxDb = 0;
  };

  void readHardwareLocked() {
    for (const auto& [id, h] : hardware_) {
      if (hardwareWrites_.contains(id)) continue;  // about to be another
      if (id.ends_with(".mute")) {
        if (auto v = audio::muted(options_.device, h.input, h.channel)) putLocked(id, *v ? 1.0f : 0.0f);
      } else if (auto db = audio::volumeDb(options_.device, h.input, h.channel); db && h.maxDb > h.minDb) {
        putLocked(id, static_cast<float>(std::clamp((*db - h.minDb) / (h.maxDb - h.minDb), 0.0, 1.0)));
      }
    }
  }

  // In 1/2 blocked with what the mixer sends them (`usbNow_`), and with what it is asked to (`next`).
  void blockUsbInputsLocked(const UsbSource& u, std::size_t next) {
    const auto why = blockedWhy(u, next).empty() ? blockedWhy(u, usbNow_) : blockedWhy(u, next);
    for (int n = 1; n <= 2; ++n) putLocked(std::format("input.{}.blocked", n), std::string(why));
    gainsDirty_ = true;
  }

  // The USB send the user chose, to the device, and In 1/2 blocked until it is known not to loop. On
  // connecting (`changed` false) the factory choice isn't sent: the mixer has it unless the
  // user chose another in Tormix (or in Soundcraft's app, which Tormix can't know).
  void sendUsbSourceLocked(bool changed) {
    const auto* u = usbSourceOf(options_.device);
    const auto* p = model_ ? model_->find("device.usbSource") : nullptr;
    if (!u || !p) return;
    const auto index = enumIndex(*p);
    if (!index || *index >= u->choices.size()) return;
    blockUsbInputsLocked(*u, *index);
    if (!changed && *index == u->loops) return;
    const auto& [code, name] = u->choices[*index];
    usbSend_ = UsbSend{u->vendor, u->product, code, std::string(name), *index};  // sent by the thread (flushHardware)
  }

  // The driver's volume or mute: queued (the newest value per control), written by the
  // thread: Core Audio calls can take a while, and set() runs on the UI thread.
  void writeHardwareLocked(std::string_view id, const ParamValue& value) {
    auto it = hardware_.find(std::string(id));
    const auto* f = std::get_if<float>(&value);
    if (it == hardware_.end() || !f) return;
    hardwareWrites_[std::string(id)] = {it->second, *f};
  }

  // The thread: what set() queued for the device, outside the lock.
  void flushHardware() {
    std::map<std::string, std::pair<Hardware, float>> writes;
    std::optional<UsbSend> usb;
    std::string device, shortName;
    std::vector<std::string> done, refused;
    {
      std::scoped_lock lock(mutex_);
      writes.swap(hardwareWrites_);
      usb = std::exchange(usbSend_, std::nullopt);
      device = options_.device;
      shortName = shape_.shortName;
    }
    for (const auto& [id, w] : writes) {
      const auto& [h, f] = w;
      auto write = [&](int ch) {
        return id.ends_with(".mute") ? audio::setMuted(device, h.input, ch, f >= 0.5f)
                                     : audio::setVolumeDb(device, h.input, ch, h.minDb + f * (h.maxDb - h.minDb));
      };
      const bool ok = write(h.channel);
      const bool second = !h.second || write(h.second);
      (ok && second ? done : refused).push_back(id);
    }
    if (!writes.empty()) {
      std::scoped_lock lock(mutex_);
      for (const auto& id : done)
        if (const auto* p = model_->find(id)) events_.push(ValueChangedEvent{model_->info.id, id, p->value});
      for (const auto& id : refused) events_.push(LogEvent{LogEvent::Level::Warn, std::format("{}: {} wasn't taken", shortName, id)});
      if (!refused.empty()) readHardwareLocked();
    }
    if (usb) {
      const std::array<std::uint8_t, 8> data{0, 0, 4, 0, usb->code, 0, 0, 0};
      const auto r = audio::usbVendorOut(usb->vendor, usb->product, 0x10, 0, 0, data);
      std::scoped_lock lock(mutex_);
      const auto* source = usbSourceOf(options_.device);
      if (r) usbNow_ = usb->index;
      if (source && !usbSend_) {  // else another choice was made meanwhile
        if (!r) {
          putLocked("device.usbSource", enumValue(usbNow_, source->choices.size()));
          changedAt_ = Clock::now();
          saveDirty_ = true;
        }
        blockUsbInputsLocked(*source, usbNow_);
      }
      if (!r)
        events_.push(LogEvent{LogEvent::Level::Warn, std::format("{}: couldn't set the USB source: {}", shortName, r.error())});
      else
        events_.push(LogEvent{LogEvent::Level::Info, std::format("{}: In 1/2 now carry {}", shortName, usb->name)});
    }
  }

  // ---- the thread ----
  void run(const std::stop_token& st) {
    auto nextLook = Clock::now(), nextCheck = Clock::now(), nextMeters = Clock::now();
    while (!st.stop_requested()) {
      const auto now = Clock::now();
      if (!mixer_) {
        if (now >= nextLook) {
          nextLook = now + std::chrono::seconds(2);
          connect();
        }
      } else {
        flushHardware();  // before check() reads the driver's controls back
        if (now >= nextCheck) {
          nextCheck = now + std::chrono::seconds(1);
          check();
        }
        if (mixer_) {
          syncComputerVolume();
          applyGains();
          hostStream();
          if (now >= nextMeters) {
            nextMeters = now + std::chrono::milliseconds(50);
            meters();
          }
          std::scoped_lock lock(mutex_);
          if (saveDirty_ && now - changedAt_ > std::chrono::milliseconds(800)) {
            saveDirty_ = false;
            saveStateLocked();
          }
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (mixer_) flushHardware();  // set just before stopping
    disconnect("stopped");
  }

  void connect() {
    auto found = audio::findSystemDevice(options_.device);
    if (!found) {
      if (!missingSaid_) {
        missingSaid_ = true;
        events_.push(LogEvent{LogEvent::Level::Warn, std::format("{} isn't connected", options_.device)});
      }
      return;
    }
    missingSaid_ = false;
    std::scoped_lock lock(mutex_);
    shape_ = *found;
    model_ = makeSystemModel({found->name, found->shortName, found->uid, found->inputNames, found->outputNames});
    scenes_.clear();
    loadStateLocked();
    addHardwareLocked();
    mixer_ = std::make_shared<audio::SoftMixer>(shape_.inputs(), shape_.outputs());
    gainsDirty_ = true;
    applyGainsLocked();
    // Other programs play into Tormix (Linux: its output in PipeWire becomes the default), on
    // Play 1/2; before the mixer is attached, so the stream that opens for it reads that too.
    audio::computer::open(shape_.name);
    computerSent_.reset();  // its volume set from the fader at once
    audio::mixers::attach(shape_.name, mixer_, shape_.isDefaultOutput);
    playing_.open(shape_.name, audio::mixers::bufferFrames());
    // The model below is the whole state: changes queued before it go, messages stay.
    events_.drainInto(discard_);
    for (auto& e : discard_)
      if (std::holds_alternative<LogEvent>(e)) events_.push(std::move(e));
    discard_.clear();
    hardwareWrites_.clear();  // for the device as it was
    if (const auto* u = usbSourceOf(options_.device)) usbNow_ = u->loops;
    sendUsbSourceLocked(false);  // the device may have forgotten it (Soundcraft's app sends it on connect too); its message is kept
    events_.push(ConnectedEvent{*model_});
    pushScenesLocked();
    events_.push(LogEvent{LogEvent::Level::Info,
                          std::format("{}: {} inputs, {} outputs at {} Hz", shape_.shortName, shape_.inputs(), shape_.outputs(), shape_.rate)});
  }

  void disconnect(const std::string& why) {
    if (!mixer_) return;
    ownStream_.close();
    playing_.close();
    audio::mixers::detach(shape_.name);
    audio::computer::close(shape_.name);
    std::scoped_lock lock(mutex_);
    if (saveDirty_) saveStateLocked(), saveDirty_ = false;
    const auto id = model_ ? model_->info.id : std::string{};
    mixer_.reset();
    model_.reset();
    events_.push(DisconnectedEvent{id, why});
  }

  // Every second: still there (with the same channels), the latency, the driver's controls.
  void check() {
    const auto now = audio::findSystemDevice(options_.device);
    if (!now || now->inputs() != shape_.inputs() || now->outputs() != shape_.outputs()) {
      disconnect(now ? "its channels changed" : "unplugged");
      return;
    }
    if (audio::computer::lost(shape_.name) && audio::computer::open(shape_.name)) {  // before its stream, which reads it
      std::scoped_lock lock(mutex_);
      computerSent_.reset();
    }
    if (!playing_.isOpen()) playing_.open(shape_.name, audio::mixers::bufferFrames());  // PipeWire restarted
    const int frames = mixer_->blockFrames() > 0 ? mixer_->blockFrames() : static_cast<int>(audio::mixers::bufferFrames());
    auto lat = audio::latencyOf(shape_.name, static_cast<unsigned>(frames));
    if (lat.outputMs <= 0 && ownStream_.isOpen())  // the system can't tell (Windows): its stream's figures
      lat = {.outputMs = ownStream_.latencyMs(), .inputMs = ownStream_.throughMs() - ownStream_.latencyMs()};
    const double limit = audio::mixers::latencyLimit();
    const bool heard = limit <= 0 || lat.throughMs() <= limit || audio::mixers::playAnyway(shape_.name);
    mixer_->setMonitorInputs(heard);
    std::scoped_lock lock(mutex_);
    putLocked("device.latency", lat.throughMs() > 0 ? std::format("{:.1f} ms ({:.1f} in + {:.1f} out, {} samples)", lat.throughMs(),
                                                                  lat.inputMs, lat.outputMs, frames)
                                                    : std::string("—"));
    putLocked("device.inputsHeard", heard ? 1.0f : 0.0f);
    // Below 100 % (or muted) in the system, the interface plays quieter than the meters say.
    std::string quieter;
    if (audio::computer::device() == shape_.name)
      if (const auto v = audio::computer::interfaceVolume()) {
        if (v->mute) quieter = "muted in the system's sound settings";
        else if (v->linear < 0.995f)  // as the desktop shows it: the cube root, in percent
          quieter = std::format("its volume in the system's sound settings is {:.0f} %, not 100 %", 100.0 * std::cbrt(v->linear));
      }
    putLocked("device.systemVolume", quieter);
    readHardwareLocked();
  }

  // Linux: Tormix's output's volume in the system (the volume keys, the desktop's slider) is
  // the Play 1/2 fader: one moved, the other follows. The fader's own level is what Tormix
  // applies; the output's volume touches no sound.
  void syncComputerVolume() {
    if (shape_.outputs() < 1 || audio::computer::device() != shape_.name) return;
    const int first = shape_.inputs() + 1, second = shape_.outputs() >= 2 ? first + 1 : first;
    const auto level = [](int n) { return std::format("mix.main.input.{}.level", n); };
    const auto mute = [](int n) { return std::format("mix.main.input.{}.mute", n); };
    if (const auto v = audio::computer::takeVolumeChange()) {
      const float pos = v->linear <= 0.0f ? 0.0f : static_cast<float>(dbToFader(platform::gainToDb(static_cast<double>(v->linear))));
      std::scoped_lock lock(mutex_);
      if (!model_) return;
      for (const int n : {first, second}) {
        putLocked(level(n), pos);
        putLocked(mute(n), v->mute ? 1.0f : 0.0f);
      }
      gainsDirty_ = saveDirty_ = true;
      changedAt_ = Clock::now();
      computerSent_ = {pos, v->mute};
      return;
    }
    std::pair<float, bool> now;
    {
      std::scoped_lock lock(mutex_);
      if (!model_) return;
      const auto value = [&](const std::string& id) {
        const auto* p = model_->find(id);
        const auto* f = p ? std::get_if<float>(&p->value) : nullptr;
        return f ? *f : 0.0f;
      };
      now = {value(level(first)), value(mute(first)) >= 0.5f};
    }
    if (computerSent_ == now) return;
    computerSent_ = now;
    const double db = faderToDb(now.first);
    audio::computer::setVolume({.linear = now.first <= 0.0f || db <= kFaderFloorDb ? 0.0f : static_cast<float>(std::pow(10.0, db / 20.0)),
                                .mute = now.second});
  }

  void applyGains() {
    std::scoped_lock lock(mutex_);
    applyGainsLocked();
  }
  void applyGainsLocked() {
    if (!gainsDirty_ || !model_ || !mixer_) return;
    gainsDirty_ = false;
    const auto g = gainsOf(*model_, shape_.inputs());
    mixer_->setMixing(g.mixing);
    for (std::size_t k = 0; k < g.channel.size(); ++k) {
      mixer_->setMixGain(static_cast<int>(k), g.mix[k]);
      for (std::size_t c = 0; c < g.channel[k].size(); ++c)
        mixer_->setGain(static_cast<int>(k), static_cast<int>(c), g.channel[k][c].first, g.channel[k][c].second);
    }
  }

  // The mixer plays in the instruments' stream when that is on this device; else in its own.
  void hostStream() {
    if (mixer_->hostedByRack.load()) {
      if (ownStream_.isOpen()) ownStream_.close();
      return;
    }
    const unsigned frames = audio::mixers::bufferFrames();
    if (ownStream_.isOpen() && ownFrames_ == frames) return;
    if (ownStream_.isOpen()) ownStream_.close();
    if (Clock::now() < retryStreamAt_) return;
    auto* mixer = mixer_.get();
    auto r = ownStream_.open({shape_.name, frames, true}, [mixer](const float* in, int inCh, float* out, int ch, int n) {
      if (!mixer->hostedByRack.load(std::memory_order_relaxed)) mixer->process(in, inCh, nullptr, out, ch, n);
    });
    ownFrames_ = frames;
    if (!r) {
      retryStreamAt_ = Clock::now() + std::chrono::seconds(5);
      if (r.error() != streamError_) events_.push(LogEvent{LogEvent::Level::Warn, r.error()});
      streamError_ = r.error();
    } else {
      streamError_.clear();
    }
  }

  void meters() {
    std::scoped_lock lock(mutex_);
    if (!model_) return;
    MetersEvent ev{model_->info.id, {}};
    for (int c = 0; c < mixer_->channels(); ++c) ev.levels.push_back({std::format("input.{}", c + 1), mixer_->takeChannelPeak(c)});
    for (std::size_t k = 0; k < model_->mixes.size(); ++k) {
      const int m = static_cast<int>(k);
      ev.levels.push_back({std::format("mix.{}.l", model_->mixes[k].id), mixer_->takeMixPeak(m, 0)});
      ev.levels.push_back({std::format("mix.{}.r", model_->mixes[k].id), mixer_->takeMixPeak(m, 1)});
    }
    if (const int n = playing_.channels(); n > 0) {
      const float l = playing_.takePeak(0), r = n > 1 ? playing_.takePeak(1) : l;
      ev.levels.push_back({"device.out.l", l});
      ev.levels.push_back({"device.out.r", r});
    }
    events_.push(std::move(ev));
  }

  BackendOptions options_;
  std::jthread thread_;
  std::mutex mutex_;
  std::optional<DeviceModel> model_;
  audio::SystemDevice shape_;
  std::map<std::string, Hardware> hardware_;
  std::map<std::string, std::pair<Hardware, float>> hardwareWrites_;  // set() -> flushHardware()
  struct UsbSend {
    std::uint16_t vendor = 0, product = 0;
    std::uint8_t code = 0;
    std::string name;
    std::size_t index = 0;  // among the source's choices
  };
  std::optional<UsbSend> usbSend_;
  std::size_t usbNow_ = 0;  // the choice the mixer took last (on connecting: the factory's)
  Scenes scenes_;
  std::shared_ptr<audio::SoftMixer> mixer_;
  audio::Output ownStream_;
  // Everything the device plays, other programs' sound too (Linux: PipeWire's monitor of its
  // outputs), as the meters "device.out.l/r"; never open elsewhere.
  audio::PlayingMeter playing_;
  std::optional<std::pair<float, bool>> computerSent_;  // Play 1/2's level and mute, as last given to Tormix's output
  unsigned ownFrames_ = 0;
  Clock::time_point retryStreamAt_{}, changedAt_{};
  std::string streamError_;
  bool gainsDirty_ = false, saveDirty_ = false, missingSaid_ = false;
  EventQueue<BackendEvent> events_;
  std::vector<BackendEvent> discard_;
};

}  // namespace

std::unique_ptr<IMixerBackend> createSystemBackend(BackendOptions options) {
  return std::make_unique<SystemBackend>(std::move(options));
}

}  // namespace tormix::system
