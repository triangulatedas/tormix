#include "tormix/flow8/flow8_backend.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <iterator>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

#include <nlohmann/json.hpp>

#include "tormix/midi/ports.hpp"
#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/soft_model.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"

namespace tormix::flow8 {

namespace {

constexpr std::string_view kDeviceId = "flow8";
constexpr std::string_view kDeviceName = "FLOW 8";
constexpr std::string_view kStateFile = "flow8.json";

// The MIDI implementation (FLOW8_MIDI.md): every input and bus has a MIDI channel of its own.
constexpr int kInputs = 7;
constexpr std::array<std::string_view, kInputs> kInputLabels{"Ch 1", "Ch 2", "Ch 3", "Ch 4", "Ch 5/6", "Ch 7/8", "USB/BT"};
constexpr int kUsbBt = 7;  // no gain, low cut or compressor
struct Bus {
  std::string_view id, label;
  int channel;
  int sendCc;  // an input's send to it; 0 for Main (the input's level)
  bool processing;  // limiter and 9-band EQ
};
constexpr std::array<Bus, 5> kBuses{{
    {"main", "Main", 8, 0, true},
    {"mon1", "Mon 1", 9, 14, true},
    {"mon2", "Mon 2", 10, 15, true},
    {"fx1", "FX 1", 11, 16, false},
    {"fx2", "FX 2", 12, 17, false},
}};
constexpr std::array<std::string_view, 4> kInputEq{"Low", "Lo Mid", "Hi Mid", "High"};
constexpr std::array<std::string_view, 9> kBusEq{"62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
constexpr int kFxChannel = 13;     // FX 1; FX 2 is 14
constexpr int kGlobalChannel = 16;
constexpr int kFxPresets = 16;
constexpr int kSnapshots = 15;     // program 16 resets the mixer: not offered

// How a normalized value becomes the message's value.
enum class Map : std::uint8_t {
  Level,    // fader taper: 0 = off, 1..127 = -70..+10 dB
  Full,     // 0..127
  Percent,  // 0..100
  Switch,   // 0 or 127
  Program,  // an enum index i: program change i + 1
  Snapshot, // an enum index i: program change i (0 = none, sends nothing)
  None,     // stays in Tormix
};

struct Spec {
  int channel = 0;
  int cc = -1;  // -1: program change
  Map map = Map::None;
};

// One parameter of the model, with its message.
struct Def {
  Param param;
  Spec spec;
};

std::vector<Def> definitions() {
  std::vector<Def> out;
  // `label` alone: listed in the device settings; with a `section`: on its strip, `label` its short name.
  auto add = [&](std::string id, ParamKind kind, ParamValue value, Spec spec, double min = 0, double max = 1,
                 std::string units = {}, Curve curve = Curve::Linear, std::string label = {},
                 std::string_view section = {}) {
    Def d;
    d.param.info = ParamInfo{.id = id, .nativeId = id, .kind = kind, .min = min, .max = max, .units = std::move(units),
                             .curve = curve, .enumLabels = {}, .enumBlocked = {}, .readOnly = false,
                             .label = std::move(label), .group = {}, .transient = false};
    if (!section.empty()) d.param.info.group = std::format("{}{}", kStripGroup, section);
    else if (!d.param.info.label.empty()) d.param.info.group = "Device";
    d.param.value = std::move(value);
    d.spec = spec;
    out.push_back(std::move(d));
    return &out.back();
  };
  const float zeroDb = static_cast<float>(dbToFader(0.0));
  for (int n = 1; n <= kInputs; ++n) {
    const auto& name = kInputLabels[static_cast<std::size_t>(n - 1)];
    const auto in = std::format("input.{}", n);
    add(std::format("mix.main.input.{}.level", n), ParamKind::Continuous, zeroDb, {n, 7, Map::Level}, kFaderFloorDb,
        kFaderTopDb, "gain", Curve::Fader);
    add(std::format("mix.main.input.{}.pan", n), ParamKind::Continuous, 0.5f, {n, 10, Map::Full});
    add(std::format("mix.main.input.{}.mute", n), ParamKind::Toggle, 0.0f, {n, 5, Map::Switch});
    add(std::format("mix.main.input.{}.solo", n), ParamKind::Toggle, 0.0f, {n, 6, Map::Switch});
    for (const auto& bus : kBuses)
      if (bus.sendCc)
        add(std::format("mix.{}.input.{}.level", bus.id, n), ParamKind::Continuous, 0.0f, {n, bus.sendCc, Map::Level},
            kFaderFloorDb, kFaderTopDb, "gain", Curve::Fader);
    if (n != kUsbBt) add(in + ".gain", ParamKind::Continuous, 0.25f, {n, 8, Map::Full}, -20, 60, "gain");  // 0 dB
    if (n <= 2) add(in + ".phantom", ParamKind::Toggle, 0.0f, {n, 12, Map::Switch});
    for (std::size_t b = 0; b < kInputEq.size(); ++b)
      add(std::format("{}.eq.{}", in, b + 1), ParamKind::Continuous, 0.5f, {n, static_cast<int>(b) + 1, Map::Full}, -15, 15,
          "gain", Curve::Linear, std::string(kInputEq[b]), "EQ");
    if (n != kUsbBt) {
      add(in + ".lowcut", ParamKind::Continuous, 0.0f, {n, 9, Map::Full}, 20, 600, "Hz", Curve::Linear, "Cut",
          "Cut / Comp");
      add(in + ".comp", ParamKind::Continuous, 0.0f, {n, 11, Map::Percent}, 0, 100, "%", Curve::Linear, "Comp",
          "Cut / Comp");
    }
    add(in + ".shown", ParamKind::Toggle, 1.0f, {n, 13, Map::Switch}, 0, 1, {}, Curve::Linear,
        std::format("{} shown in the FLOW app", name));
    add(in + ".name", ParamKind::Text, std::string{}, {});
  }
  for (const auto& bus : kBuses) {
    const auto mix = std::format("mix.{}", bus.id);
    add(mix + ".level", ParamKind::Continuous, zeroDb, {bus.channel, 7, Map::Level}, kFaderFloorDb, kFaderTopDb, "gain",
        Curve::Fader);
    add(mix + ".name", ParamKind::Text, std::string{}, {});
    if (bus.id == "main")
      add(mix + ".balance", ParamKind::Continuous, 0.5f, {bus.channel, 10, Map::Full}, -100, 100, "%", Curve::Linear,
          "Balance", "Out");
    if (bus.processing) {
      add(mix + ".limiter", ParamKind::Continuous, 1.0f, {bus.channel, 8, Map::Full}, -30, 0, "gain", Curve::Linear,
          "Limiter", "Out");
      for (std::size_t b = 0; b < kBusEq.size(); ++b)
        add(std::format("{}.eq.{}", mix, b + 1), ParamKind::Continuous, 0.5f,
            {bus.channel, 11 + static_cast<int>(b), Map::Full}, -15, 15, "gain", Curve::Linear, std::string(kBusEq[b]),
            "EQ");
    }
  }
  for (int fx = 1; fx <= 2; ++fx) {
    const int ch = kFxChannel + fx - 1;
    // On the FX bus's strip.
    auto* preset = add(std::format("mix.fx{}.fx.preset", fx), ParamKind::Enum, 0.0f, {ch, -1, Map::Program}, 0, 1, {},
                       Curve::Linear, "Preset", "Effect");
    for (int i = 1; i <= kFxPresets; ++i) preset->param.info.enumLabels.push_back(std::format("Preset {}", i));
    add(std::format("mix.fx{}.fx.param1", fx), ParamKind::Continuous, 0.5f, {ch, 1, Map::Percent}, 0, 100, "%",
        Curve::Linear, "Param 1", "Effect");
    auto* second = add(std::format("mix.fx{}.fx.param2", fx), ParamKind::Enum, 0.0f, {ch, 2, Map::Switch}, 0, 1, {},
                       Curve::Linear, "Param 2", "Effect");
    second->param.info.enumLabels = {"A", "B"};
  }
  add("device.fxMute", ParamKind::Toggle, 0.0f, {kGlobalChannel, 1, Map::Switch}, 0, 1, {}, Curve::Linear,
      "Mute the FX sends");
  auto* snap = add("device.snapshot", ParamKind::Enum, 0.0f, {kGlobalChannel, -1, Map::Snapshot}, 0, 1, {},
                   Curve::Linear, "Load snapshot");
  snap->param.info.enumLabels.emplace_back("-");
  for (int i = 1; i <= kSnapshots; ++i) snap->param.info.enumLabels.push_back(std::format("Snapshot {}", i));
  snap->param.info.transient = true;  // an action: not kept, not sent again
  return out;
}

const std::vector<Def>& defs() {
  static const std::vector<Def> d = definitions();
  return d;
}

const Def* defOf(std::string_view id) {
  const auto& d = defs();
  const auto it = std::ranges::find(d, id, [](const Def& x) -> std::string_view { return x.param.info.id; });
  return it == d.end() ? nullptr : &*it;
}

std::uint8_t clamp7(double v) { return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, 127L)); }

std::optional<std::size_t> indexOf(const Param& p, float v) { return enumIndex(v, p.info.enumLabels.size()); }

class Flow8Backend final : public IMixerBackend {
 public:
  Flow8Backend(BackendOptions options, Opener open, Timings timings)
      : options_(std::move(options)), open_(std::move(open)), timings_(timings) {}
  ~Flow8Backend() override { stop(); }

  [[nodiscard]] std::string_view name() const override { return "flow8"; }

  std::expected<void, Error> start() override {
    std::scoped_lock lock(mutex_);
    if (thread_.joinable()) return {};
    thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
    return {};
  }

  void stop() override {
    {
      std::scoped_lock lock(mutex_);
      if (!thread_.joinable()) return;
    }
    thread_.request_stop();
    thread_.join();
    std::scoped_lock lock(mutex_);
    if (saveAt_) save();
    saveAt_.reset();
    if (connected_) events_.push(DisconnectedEvent{std::string(kDeviceId), "stopped"});
    connected_ = false;
    queue_.clear();
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    std::scoped_lock lock(mutex_);
    if (!connected_) return std::unexpected(Error{Error::Code::NotConnected, "the FLOW 8 isn't connected"});
    auto checked = checkSet(model_, deviceId, paramId, std::move(value));
    if (!checked) return std::unexpected(checked.error());
    auto messages = flow8Messages(paramId, *checked);
    if (!messages) return std::unexpected(Error{Error::Code::NotFound, messages.error()});
    auto* p = model_.find(paramId);
    p->value = *checked;
    const std::string id(paramId);
    if (!p->info.transient) {
      values_[id] = *checked;
      saveAt_ = std::chrono::steady_clock::now() + timings_.save;
    }
    if (id.ends_with(".name")) model_.refreshLabel(id);
    // The FLOW 8 answers nothing: sent is confirmed (at once for what stays in Tormix).
    if (messages->empty()) events_.push(ValueChangedEvent{std::string(kDeviceId), id, *checked});
    for (auto& m : *messages) queue_.push_back({std::move(m), {}});
    if (!messages->empty()) queue_.back().confirms = id;
    wake_.notify_all();
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  void log(LogEvent::Level level, std::string message) { events_.push(LogEvent{level, std::move(message)}); }

  [[nodiscard]] std::filesystem::path stateFile() const {
    return options_.stateDir.empty() ? std::filesystem::path{} : options_.stateDir / kStateFile;
  }

  // Tormix's copy: {"values": {id: number or text}}. Only ids the model has, of their kind.
  [[nodiscard]] Values load() {
    Values out;
    std::string unreadable;
    const auto root = platform::readJsonObject<nlohmann::json>(stateFile(), unreadable);
    if (!unreadable.empty()) log(LogEvent::Level::Warn, "FLOW 8: " + unreadable);
    if (!root.contains("values") || !root["values"].is_object()) return out;
    for (const auto& [stored, v] : root["values"].items()) {
      std::string id = stored;
      if (id.starts_with("device.fx") && id.size() > 11) id = std::format("mix.fx{}.fx.{}", id[9], id.substr(11));  // the first build kept them as device.fxN.*
      const auto* d = defOf(id);
      if (!d || d->param.info.transient) continue;
      ParamValue value;
      if (v.is_string()) value = v.get<std::string>();
      else if (v.is_number()) value = std::clamp(v.get<float>(), 0.0f, 1.0f);
      else continue;
      if (valueFits(d->param.info, value)) out[id] = std::move(value);
    }
    return out;
  }

  void save() {  // under mutex_
    const auto file = stateFile();
    if (file.empty()) return;
    nlohmann::ordered_json values = nlohmann::ordered_json::object();
    for (const auto& [id, v] : values_) {
      if (const auto* f = std::get_if<float>(&v)) values[id] = *f;
      else values[id] = std::get<std::string>(v);
    }
    nlohmann::ordered_json root{{"values", std::move(values)}};
    if (auto r = platform::writeFileAtomic(file, platform::jsonText(root) + "\n"); !r)
      log(LogEvent::Level::Warn, std::format("FLOW 8: keeping the mix in {}: {}", file.string(), r.error()));
  }

  void run(const std::stop_token& stop) {
    using clock = std::chrono::steady_clock;
    std::unique_ptr<Link> link;
    bool told = false;  // that it isn't there, once until it is
    auto nextCheck = clock::now();
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
      if (saveAt_ && clock::now() >= *saveAt_) {
        save();
        saveAt_.reset();
      }
      if (!link) {
        lock.unlock();
        auto opened = open_();
        lock.lock();
        if (stop.stop_requested()) break;
        if (!opened) {
          if (!told) log(LogEvent::Level::Info, std::format("FLOW 8: {}", opened.error()));
          told = true;
          wake_.wait_for(lock, stop, timings_.retry, [] { return false; });
          continue;
        }
        told = false;
        link = std::move(*opened);
        values_ = load();
        model_ = flow8Model(values_);
        connected_ = true;
        queue_.clear();
        for (const auto& [id, v] : values_)
          if (auto m = flow8Messages(id, v))
            for (auto& x : *m) queue_.push_back({std::move(x), {}});
        events_.push(ConnectedEvent{model_});
        log(LogEvent::Level::Info, std::format("FLOW 8 connected: sending the {} values set from Tormix", values_.size()));
        nextCheck = clock::now() + timings_.check;
        continue;
      }
      if (clock::now() >= nextCheck) {
        lock.unlock();
        const bool there = link->present();
        lock.lock();
        nextCheck = clock::now() + timings_.check;
        if (!there) {
          link.reset();
          connected_ = false;
          queue_.clear();
          events_.push(DisconnectedEvent{std::string(kDeviceId), "the FLOW 8's MIDI port is gone"});
          continue;
        }
      }
      if (!queue_.empty()) {
        auto message = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();
        const bool sent = link->send(message.bytes);
        std::this_thread::sleep_for(timings_.gap);
        lock.lock();
        if (!sent) log(LogEvent::Level::Warn, "FLOW 8: a MIDI message could not be sent");
        else if (const auto* p = message.confirms.empty() ? nullptr : model_.find(message.confirms))
          events_.push(ValueChangedEvent{std::string(kDeviceId), message.confirms, p->value});  // the newest, also when more follow
        continue;
      }
      auto until = nextCheck;
      if (saveAt_) until = std::min(until, *saveAt_);
      wake_.wait_until(lock, stop, until, [&] { return !queue_.empty(); });
    }
  }

  BackendOptions options_;
  Opener open_;
  Timings timings_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::jthread thread_;
  bool connected_ = false;
  DeviceModel model_;
  Values values_;
  struct Outgoing {
    Bytes bytes;
    std::string confirms;  // the parameter that is set once this is sent; "" none
  };
  std::deque<Outgoing> queue_;
  std::optional<std::chrono::steady_clock::time_point> saveAt_;
  EventQueue<BackendEvent> events_;
};

// The FLOW 8's MIDI output through libmidi.
class MidiLink final : public Link {
 public:
  MidiLink(std::shared_ptr<midi::Ports> ports, midi::PortRef ref, std::unique_ptr<midi::Output> out)
      : ports_(std::move(ports)), ref_(std::move(ref)), out_(std::move(out)) {}
  bool send(const Bytes& message) override {
    midi::Message m;
    m.bytes = message;
    return out_->send(m);
  }
  bool present() override {
    return std::ranges::any_of(ports_->outputs(), [&](const midi::PortInfo& p) { return p.ref == ref_; });
  }

 private:
  std::shared_ptr<midi::Ports> ports_;
  midi::PortRef ref_;
  std::unique_ptr<midi::Output> out_;
};

Opener midiOpener() {
  // One list of ports, made on the backend's thread at its first look.
  return [ports = std::shared_ptr<midi::Ports>()]() mutable -> std::expected<std::unique_ptr<Link>, std::string> {
    if (!ports) ports = std::make_shared<midi::Ports>();
    for (const auto& p : ports->outputs()) {
      if (!p.ref.name.contains(kDeviceName) && !p.device.contains(kDeviceName)) continue;
      auto out = ports->openOutput(p.ref);
      if (!out) return std::unexpected(std::format("opening {}: {}", p.ref.label(), out.error()));
      return std::make_unique<MidiLink>(ports, p.ref, std::move(*out));
    }
    return std::unexpected("no FLOW 8 MIDI port");
  };
}

}  // namespace

bool isFlow8(std::string_view name) { return name.contains(kDeviceName); }

std::uint8_t levelValue(float normalized) {
  if (normalized <= 0.0f) return 0;
  const double db = faderToDb(normalized);
  if (db < -70.0) return 0;
  return static_cast<std::uint8_t>(std::clamp(1L + std::lround((db + 70.0) * 126.0 / 80.0), 1L, 127L));
}

DeviceModel flow8Model(const Values& values) {
  DeviceModel m;
  m.info = DeviceInfo{.id = std::string(kDeviceId), .name = std::string(kDeviceName), .serial = {}, .firmware = {},
                      .backend = "flow8", .audioCard = {}, .audioInputs = {}, .audioOutputs = {}};
  m.caps = Capabilities{.preamps = true, .sends = true, .routing = false, .stereoLink = false, .meters = false,
                        .scenes = false};
  for (int n = 1; n <= kInputs; ++n)
    m.inputs.push_back(Channel{.number = n, .id = std::format("input.{}", n),
                               .hardwareLabel = std::string(kInputLabels[static_cast<std::size_t>(n - 1)]),
                               .userLabel = {}, .kind = n == kUsbBt ? ChannelKind::Playback : ChannelKind::Analog,
                               .stereoPartner = std::nullopt});
  for (const auto& bus : kBuses) m.mixes.push_back(Mix{std::string(bus.id), std::string(bus.label), std::string(bus.label)});
  for (const auto& d : defs()) m.params.insert_or_assign(d.param.info.id, d.param);
  for (const auto& [id, v] : values)
    if (auto* p = m.find(id); p && valueFits(p->info, v)) {
      p->value = v;
      if (id.ends_with(".name")) m.refreshLabel(id);
    }
  return m;
}

std::expected<std::vector<Bytes>, std::string> flow8Messages(std::string_view paramId, const ParamValue& value) {
  const auto* d = defOf(paramId);
  if (!d) return std::unexpected(std::format("{}: no such parameter on the FLOW 8", paramId));
  const auto& s = d->spec;
  if (s.map == Map::None) return std::vector<Bytes>{};
  const auto* f = std::get_if<float>(&value);
  if (!f) return std::unexpected(std::format("{}: needs a number", paramId));
  const float v = std::clamp(*f, 0.0f, 1.0f);
  const auto status = [&](std::uint8_t kind) { return static_cast<std::uint8_t>(kind | (s.channel - 1)); };
  std::uint8_t data = 0;
  switch (s.map) {
    case Map::Level: data = levelValue(v); break;
    case Map::Full: data = clamp7(v * 127.0); break;
    case Map::Percent: data = clamp7(v * 100.0); break;
    case Map::Switch: data = v >= 0.5f ? 127 : 0; break;
    case Map::Program:
    case Map::Snapshot: {
      const auto i = indexOf(d->param, v);
      if (!i) return std::unexpected(std::format("{}: not one of its choices", paramId));
      const auto program = s.map == Map::Program ? *i + 1 : *i;
      if (program == 0) return std::vector<Bytes>{};  // no snapshot chosen
      return std::vector<Bytes>{{status(0xC0), static_cast<std::uint8_t>(program)}};
    }
    case Map::None: break;
  }
  return std::vector<Bytes>{{status(0xB0), static_cast<std::uint8_t>(s.cc), data}};
}

std::unique_ptr<IMixerBackend> createFlow8Backend(BackendOptions options, Opener open, Timings timings) {
  if (!open) open = midiOpener();
  return std::make_unique<Flow8Backend>(std::move(options), std::move(open), timings);
}

}  // namespace tormix::flow8
