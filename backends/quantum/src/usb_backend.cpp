#include "tormix/quantum/usb_backend.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/taper.hpp"

namespace tormix::quantum {

namespace {

using namespace std::chrono_literals;

constexpr auto kPollInterval = 33ms;  // status (levels and settings) about 30 times a second
constexpr auto kRetryInterval = 2s;   // looking for the device
constexpr auto kAudioInterval = 1s;   // the clock and rate, from the system's audio side

// Speaker switching as the device numbers it, in the order of its labels.
constexpr std::array kSpeakerModes{0, 26, 30};
constexpr int kSpdifOut = 15;  // S/PDIF source: the S/PDIF input passed through, not a mix

Param makeParam(std::string id, ParamKind kind, float value) {
  Param p;
  p.info.id = std::move(id);
  p.info.kind = kind;
  p.info.readOnly = true;  // writes come later, kind by kind
  p.value = value;
  return p;
}

Param level(std::string id, double min, double max, std::string units, Curve curve, float value) {
  Param p = makeParam(std::move(id), ParamKind::Continuous, value);
  p.info.min = min;
  p.info.max = max;
  p.info.units = std::move(units);
  p.info.curve = curve;
  return p;
}

std::optional<Param> choice(std::string id, std::vector<std::string> labels, std::int32_t index) {
  if (index < 0 || static_cast<std::size_t>(index) >= labels.size()) return std::nullopt;  // a value not known
  Param p = makeParam(std::move(id), ParamKind::Enum, enumValue(static_cast<std::size_t>(index), labels.size()));
  p.info.enumLabels = std::move(labels);
  return p;
}

float linear(double v, double min, double max) { return static_cast<float>(std::clamp((v - min) / (max - min), 0.0, 1.0)); }

Param text(std::string id, std::string value, std::string label = {}) {
  Param p;
  p.info.id = std::move(id);
  p.info.kind = ParamKind::Text;
  p.info.readOnly = true;
  p.info.label = std::move(label);
  if (!p.info.label.empty()) p.info.group = "Device";
  p.value = std::move(value);
  return p;
}

// The message that sets a parameter to `value` (normalised, as the model holds it), for the
// parameters Tormix writes; nullopt for the rest. Its seq is set when it is sent. One kind at a
// time, each read back on the device first (PORT_PLAN.md): the LED brightness so far.
std::optional<usb::Message> writeFor(std::string_view paramId, const ParamValue& value) {
  const auto* v = std::get_if<float>(&value);
  if (!v || !std::isfinite(*v)) return std::nullopt;
  const auto n = std::clamp(*v, 0.0f, 1.0f);
  if (paramId == "device.ledBrightness")
    return usb::makeSetInt(0, usb::kSectionGlobal, 0, 15, static_cast<std::int32_t>(std::lround(n * 100.0f)));
  return std::nullopt;
}

// The parameter a global setting is, for the globals that are one parameter ("" for the rest).
std::string_view globalParamId(std::uint32_t id) {
  switch (id) {
    case 1: return "device.muteButtonMode";
    case 2: return "device.mainOutVolume";
    case 3: return "device.dimLevel";
    case 4: return "device.mainOutVolumeLink";
    case 5: return "device.speakerSelectMode";
    case 7: return "device.phones1_volume";
    case 8: return "device.phones1_src";
    case 9: return "device.phones2_volume";
    case 10: return "device.phones2_src";
    case 11: return "device.spdifSource";
    case 15: return "device.ledBrightness";
    default: return "";
  }
}

// The parameters the status holds, with their values; ids as the UCNET backend's (PROTOCOL.md).
std::vector<Param> statusParams(const usb::Device& d, const usb::StatusLayout& l, const usb::Status& s) {
  const auto mixes = usb::mixNames(l, d.captureChannels, d.playbackChannels);
  std::vector<Param> out;
  auto add = [&](std::optional<Param> p) {
    if (p) out.push_back(std::move(*p));
  };
  for (const auto& g : s.globals) {
    switch (g.id) {
      case 0:
        add(makeParam("device.mute", ParamKind::Toggle, (g.i & 2) ? 1.0f : 0.0f));
        add(makeParam("device.dim", ParamKind::Toggle, (g.i & 1) ? 1.0f : 0.0f));
        break;
      case 1: add(choice("device.muteButtonMode", {"Mute", "Dim"}, g.i)); break;
      case 2: add(level("device.mainOutVolume", kFaderFloorDb, 0.0, "gain", Curve::Volume, static_cast<float>(dbToVolume(g.f)))); break;
      case 3: add(level("device.dimLevel", -30.0, 0.0, "gain", Curve::Linear, linear(g.f, -30.0, 0.0))); break;
      case 4:
        add(choice("device.mainOutVolumeLink", {"None", "All", "1-2", "1-4", "1-6", "1-8", "All + ADAT"}, g.i));
        break;
      case 5: {
        const auto it = std::ranges::find(kSpeakerModes, g.i);
        if (it != kSpeakerModes.end())
          add(choice("device.speakerSelectMode", {"Off", "A - B", "A - A + B"},
                     static_cast<std::int32_t>(it - kSpeakerModes.begin())));
        break;
      }
      case 6:
        add(makeParam("device.speakerA", ParamKind::Toggle, (g.i & 1) ? 1.0f : 0.0f));
        add(makeParam("device.speakerB", ParamKind::Toggle, (g.i & 2) ? 1.0f : 0.0f));
        break;
      case 7: add(level("device.phones1_volume", kFaderFloorDb, 0.0, "gain", Curve::Volume, static_cast<float>(dbToVolume(g.f)))); break;
      case 9: add(level("device.phones2_volume", kFaderFloorDb, 0.0, "gain", Curve::Volume, static_cast<float>(dbToVolume(g.f)))); break;
      case 8: add(choice("device.phones1_src", mixes, g.i)); break;
      case 10: add(choice("device.phones2_src", mixes, g.i)); break;
      case 11: {
        auto labels = mixes;
        labels.emplace_back("S/PDIF Out");
        add(choice("device.spdifSource", std::move(labels), g.i == kSpdifOut ? static_cast<std::int32_t>(mixes.size()) : g.i));
        break;
      }
      case 15: {
        auto p = level("device.ledBrightness", 0.0, 100.0, "%", Curve::Linear, linear(g.i, 0.0, 100.0));
        p.info.readOnly = !writeFor(p.info.id, 0.0f);
        add(std::move(p));
        break;
      }
      default: break;
    }
  }
  // <id>.blocked: why the device ignores a setting now, or "" when it doesn't.
  for (const auto& rule : l.settingRules) {
    const auto setting = std::ranges::find(s.globals, rule.setting, &usb::GlobalValue::id);
    const auto when = std::ranges::find(s.globals, rule.when, &usb::GlobalValue::id);
    const auto id = globalParamId(rule.setting);
    if (setting == s.globals.end() || when == s.globals.end() || id.empty()) continue;
    out.push_back(text(std::format("{}.blocked", id), when->i != rule.whenOff ? rule.why : std::string{}));
  }
  for (std::size_t i = 0; i < s.inputs.size(); ++i) {
    const auto& in = s.inputs[i];
    const auto n = i + 1;
    add(level(std::format("input.{}.gain", n), 0.0, 75.0, "gain", Curve::Linear, linear(in.gain, 0.0, 75.0)));
    add(level(std::format("input.{}.trim", n), -12.0, 12.0, "gain", Curve::Linear, linear(in.trim, -12.0, 12.0)));
    add(makeParam(std::format("input.{}.phantom", n), ParamKind::Toggle, in.phantom ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.pad", n), ParamKind::Toggle, in.pad ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.hpf", n), ParamKind::Toggle, in.hpf ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.link", n), ParamKind::Toggle, in.link ? 1.0f : 0.0f));
    add(makeParam(std::format("input.{}.autogain", n), ParamKind::Toggle, in.autoGain ? 1.0f : 0.0f));
  }
  return out;
}

// The clock and rate, and the channels off at that rate.
std::vector<Param> audioParams(const usb::Device& d, const usb::StatusLayout& l, const usb::AudioState& a) {
  std::vector<Param> out;
  if (!a.clocks.empty() && a.clock >= 0 && static_cast<std::size_t>(a.clock) < a.clocks.size()) {
    auto p = choice("device.clockSource", a.clocks, a.clock);
    p->info.label = "Clock source";
    p->info.group = "Device";
    out.push_back(std::move(*p));
    const auto valid = static_cast<std::size_t>(a.clock) < a.clockValid.size() ? a.clockValid[static_cast<std::size_t>(a.clock)]
                                                                              : std::nullopt;
    if (valid) {
      Param locked = makeParam("device.clock.locked", ParamKind::Toggle, *valid ? 1.0f : 0.0f);
      locked.info.label = "Clock locked";
      locked.info.group = "Device";
      out.push_back(std::move(locked));
    }
  }
  out.push_back(text("device.sampleRate", rateText(a.rate), "Sample rate"));
  for (std::size_t i = 0; i < l.inputs.size(); ++i) {
    const auto& ch = l.inputs[i].channel;
    std::optional<std::string> why;  // nullopt: no limit touches this input
    for (const auto& limit : l.rateLimits) {
      const bool touched = std::ranges::any_of(limit.off, [&](const auto& c) { return c.capture == ch.capture && c.index == ch.index; });
      if (!touched) continue;
      if (!why) why = "";
      if (a.rate > limit.aboveHz && why->empty())
        why = std::format("{} is off above {}", usb::channelName(ch, d.captureChannels, d.playbackChannels),
                          rateText(limit.aboveHz));
    }
    if (why) out.push_back(text(std::format("input.{}.blocked", i + 1), *why));
  }
  return out;
}

ChannelKind channelKind(usb::StatusLayout::Source s) {
  switch (s) {
    case usb::StatusLayout::Source::Analog: return ChannelKind::Analog;
    case usb::StatusLayout::Source::Digital: return ChannelKind::Digital;
    case usb::StatusLayout::Source::Computer: return ChannelKind::Playback;
  }
  return ChannelKind::Other;
}

std::string deviceIdFor(const usb::Device& d) { return "quantum-" + (d.serial.empty() ? std::string("0") : d.serial); }

}  // namespace

std::string rateText(unsigned hz) {
  if (hz == 0) return "not known yet (no audio has run)";
  if (hz % 1000 == 0) return std::format("{} kHz", hz / 1000);
  return std::format("{:.1f} kHz", hz / 1000.0);
}

DeviceModel usbDeviceModel(const usb::Device& d, const usb::StatusLayout& l, const usb::Status& s,
                           const std::optional<usb::AudioState>& audio) {
  DeviceModel m;
  m.info = DeviceInfo{.id = deviceIdFor(d), .name = d.product.empty() ? "Quantum" : d.product, .serial = d.serial,
                      .firmware = s.firmware, .backend = "quantum"};
  m.caps = Capabilities{.preamps = true, .sends = false, .routing = false, .stereoLink = true, .meters = true,
                        .scenes = false};
  for (std::size_t i = 0; i < l.inputs.size(); ++i) {
    const auto& in = l.inputs[i];
    auto name = usb::channelName(in.channel, d.captureChannels, d.playbackChannels);
    if (in.kind == usb::StatusLayout::Source::Computer && !name.empty()) name = "USB " + name;  // what the computer plays there
    const int n = static_cast<int>(i) + 1;
    m.inputs.push_back(Channel{.number = n, .id = std::format("input.{}", n),
                               .hardwareLabel = name.empty() ? std::format("In {}", n) : name, .kind = channelKind(in.kind)});
  }
  const auto mixes = usb::mixNames(l, d.captureChannels, d.playbackChannels);
  for (std::size_t k = 0; k < mixes.size(); ++k)
    m.mixes.push_back(Mix{.id = k == 0 ? std::string("main") : std::format("aux{}", k), .label = mixes[k],
                          .hardwareLabel = mixes[k]});
  for (auto& p : statusParams(d, l, s)) m.params.insert_or_assign(p.info.id, std::move(p));
  if (audio)
    for (auto& p : audioParams(d, l, *audio)) m.params.insert_or_assign(p.info.id, std::move(p));
  m.refreshStereoPairs();
  return m;
}

std::vector<std::pair<std::string, ParamValue>> usbValues(const usb::Device& d, const usb::StatusLayout& l,
                                                          const usb::Status& s, const std::optional<usb::AudioState>& audio) {
  std::vector<std::pair<std::string, ParamValue>> out;
  for (auto& p : statusParams(d, l, s)) out.emplace_back(std::move(p.info.id), std::move(p.value));
  if (audio)
    for (auto& p : audioParams(d, l, *audio)) out.emplace_back(std::move(p.info.id), std::move(p.value));
  return out;
}

std::vector<MeterLevel> usbMeters(const usb::StatusLayout& l, const usb::Status& s) {
  std::vector<MeterLevel> out;
  out.reserve(s.inputMeters.size() + s.outputMeters.size());
  for (std::size_t i = 0; i < s.inputMeters.size(); ++i)
    out.push_back({std::format("input.{}", i + 1), std::clamp(s.inputMeters[i], 0.0f, 1.0f)});
  for (std::size_t i = 0; i < s.outputMeters.size(); ++i) {
    const auto pair = i / 2;
    std::string base;
    if (pair < l.outputMeterPairs.size()) {
      const auto& p = l.outputMeterPairs[pair];
      base = p.spdif ? std::string("output.spdif") : p.mix == 0 ? std::string("mix.main") : std::format("mix.aux{}", p.mix);
    }
    out.push_back({base.empty() ? std::format("x.meter.{}", s.inputMeters.size() + i) : base + (i % 2 ? ".r" : ".l"),
                   std::clamp(s.outputMeters[i], 0.0f, 1.0f)});
  }
  return out;
}

namespace {

class QuantumUsbBackend final : public IMixerBackend {
 public:
  QuantumUsbBackend(BackendOptions /*options*/, UsbOpener open) : open_(open ? std::move(open) : UsbOpener(usb::openUsb)) {}
  ~QuantumUsbBackend() override { stop(); }
  QuantumUsbBackend(const QuantumUsbBackend&) = delete;
  QuantumUsbBackend& operator=(const QuantumUsbBackend&) = delete;

  [[nodiscard]] std::string_view name() const override { return "quantum"; }

  std::expected<void, Error> start() override {
    std::lock_guard lock(m_);
    if (thread_.joinable()) return {};
    thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
    return {};
  }

  void stop() override {
    std::jthread t;
    {
      std::lock_guard lock(m_);
      t = std::move(thread_);
    }
    if (!t.joinable()) return;
    t.request_stop();  // wakes sleepFor
    t.join();
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    std::lock_guard lock(m_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "the Quantum isn't connected"});
    if (!deviceId.empty() && deviceId != deviceId_)
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
    if (!params_.contains(paramId))
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    if (!writeFor(paramId, 0.0f))
      return std::unexpected(Error{Error::Code::InvalidArgument,
                                   std::format("'{}' is read-only: Tormix doesn't write it to the Quantum yet", paramId)});
    if (!writeFor(paramId, value))
      return std::unexpected(Error{Error::Code::InvalidArgument, std::format("'{}' takes a number from 0 to 1", paramId)});
    pending_.insert_or_assign(std::string(paramId), std::move(value));  // a newer value replaces one not sent yet
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  void log(LogEvent::Level level, std::string msg) { events_.push(LogEvent{level, std::move(msg)}); }

  bool sleepFor(std::stop_token stop, std::chrono::milliseconds d) {
    std::unique_lock lock(m_);
    cv_.wait_for(lock, stop, d, [] { return false; });
    return !stop.stop_requested();
  }

  void run(std::stop_token stop);

  UsbOpener open_;
  EventQueue<BackendEvent> events_;
  std::mutex m_;
  std::condition_variable_any cv_;
  std::jthread thread_;
  // Shared with set(): the connected device's id, its parameters, and the changes to send.
  std::string deviceId_;
  std::set<std::string, std::less<>> params_;
  std::map<std::string, ParamValue, std::less<>> pending_;
};

void QuantumUsbBackend::run(std::stop_token stop) {
  std::optional<usb::Device> dev;
  std::unique_ptr<usb::Client> client;
  const usb::StatusLayout* layout = nullptr;
  std::map<std::string, ParamValue, std::less<>> values;  // last values sent out
  std::string id;
  std::string lastProblem;  // logged once per problem, not every retry
  std::optional<usb::AudioState> audio;  // the clock and rate, when the audio side could be read
  unsigned lastRate = 0;                 // the device keeps its rate while no audio runs
  auto lastAudioRead = std::chrono::steady_clock::time_point{};

  auto problem = [&](std::string text) {
    if (text != lastProblem) log(LogEvent::Level::Warn, text);
    lastProblem = std::move(text);
  };
  auto close = [&](std::string reason) {
    client.reset();
    dev.reset();
    {
      std::lock_guard lock(m_);
      deviceId_.clear();
      params_.clear();
      pending_.clear();
    }
    if (!id.empty()) events_.push(DisconnectedEvent{id, std::move(reason)});
    id.clear();
    values.clear();
    audio.reset();
    lastRate = 0;  // another device, or the same after a power cycle: its rate is read anew
  };
  // Reads the audio side into `audio`; a failed read keeps what was read before.
  auto readAudio = [&] {
    lastAudioRead = std::chrono::steady_clock::now();
    if (!dev || !dev->audio) return;
    auto a = dev->audio->read();
    if (!a) {
      problem("Quantum's audio side: " + a.error());
      return;
    }
    if (a->rate) lastRate = a->rate;
    else a->rate = lastRate;
    audio = std::move(*a);
  };

  while (!stop.stop_requested()) {
    if (!client) {
      auto opened = open_();
      if (!opened) {
        problem(opened.error());
        if (!sleepFor(stop, kRetryInterval)) break;
        continue;
      }
      layout = usb::findLayout(opened->productId);
      if (!layout) {
        problem(std::format("{} (USB {:04x}:{:04x}): Tormix doesn't know this model's status yet", opened->product,
                            opened->vendorId, opened->productId));
        if (!sleepFor(stop, kRetryInterval)) break;
        continue;
      }
      dev = std::move(*opened);
      client = std::make_unique<usb::Client>(*dev->link);  // writes stay off
      auto ok = client->open();
      std::expected<usb::Status, std::string> status = std::unexpected(std::string());
      if (ok) status = client->readStatus(*layout);
      if (!ok || !status) {
        problem(std::format("{}: {}", dev->product, ok ? status.error() : ok.error()));
        client.reset();
        dev.reset();
        if (!sleepFor(stop, kRetryInterval)) break;
        continue;
      }
      readAudio();
      auto model = usbDeviceModel(*dev, *layout, *status, audio);
      id = model.info.id;
      for (const auto& [pid, p] : model.params) values[pid] = p.value;
      {
        std::lock_guard lock(m_);
        deviceId_ = id;
        params_.clear();
        for (const auto& [pid, p] : model.params) params_.insert(pid);
      }
      lastProblem.clear();
      log(LogEvent::Level::Info, std::format("connected to {} over USB (firmware {})", model.info.name,
                                             model.info.firmware));
      events_.push(ConnectedEvent{std::move(model)});
      events_.push(MetersEvent{id, usbMeters(*layout, *status)});
      if (!sleepFor(stop, kPollInterval)) break;
      continue;
    }

    // The changes asked for since the last read, each its own message with writes on for it
    // alone; the status read after them confirms the values (sent even when unchanged).
    std::map<std::string, ParamValue, std::less<>> writes;
    {
      std::lock_guard lock(m_);
      writes.swap(pending_);
    }
    std::set<std::string, std::less<>> confirm;
    for (const auto& [pid, v] : writes) {
      auto message = writeFor(pid, v);
      if (!message) continue;
      client->allowWrites(true);
      auto answer = client->exchange(std::move(*message));
      client->allowWrites(false);
      if (!answer) log(LogEvent::Level::Warn, std::format("Quantum: setting {}: {}", pid, answer.error()));
      else if (answer->op != 0) log(LogEvent::Level::Warn, std::format("Quantum: setting {}: no ack", pid));
      confirm.insert(pid);
    }

    auto status = client->readStatus(*layout);
    if (!status) {
      // Unplugged, or someone else took it: start over.
      log(LogEvent::Level::Warn, "Quantum lost: " + status.error());
      close(status.error());
      if (!sleepFor(stop, kRetryInterval)) break;
      continue;
    }
    if (std::chrono::steady_clock::now() - lastAudioRead >= kAudioInterval) readAudio();
    for (auto& [pid, v] : usbValues(*dev, *layout, *status, audio)) {
      auto it = values.find(pid);
      if (it == values.end() || (it->second == v && !confirm.contains(pid))) continue;  // only parameters in the snapshot
      it->second = v;
      events_.push(ValueChangedEvent{id, pid, std::move(v)});
    }
    events_.push(MetersEvent{id, usbMeters(*layout, *status)});
    if (!sleepFor(stop, kPollInterval)) break;
  }
  if (client) close("stopped");
}

}  // namespace

std::unique_ptr<IMixerBackend> createQuantumUsbBackend(BackendOptions options, UsbOpener open) {
  return std::make_unique<QuantumUsbBackend>(std::move(options), std::move(open));
}

}  // namespace tormix::quantum
