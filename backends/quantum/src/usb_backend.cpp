#include "tormix/quantum/usb_backend.hpp"

#include <algorithm>
#include <array>
#include <chrono>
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
      case 15: add(level("device.ledBrightness", 0.0, 100.0, "%", Curve::Linear, linear(g.i, 0.0, 100.0))); break;
      default: break;
    }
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

DeviceModel usbDeviceModel(const usb::Device& d, const usb::StatusLayout& l, const usb::Status& s) {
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
  m.refreshStereoPairs();
  return m;
}

std::vector<std::pair<std::string, ParamValue>> usbValues(const usb::Device& d, const usb::StatusLayout& l,
                                                          const usb::Status& s) {
  std::vector<std::pair<std::string, ParamValue>> out;
  for (auto& p : statusParams(d, l, s)) out.emplace_back(std::move(p.info.id), std::move(p.value));
  return out;
}

std::vector<MeterLevel> usbMeters(const usb::Status& s) {
  std::vector<MeterLevel> out;
  out.reserve(s.inputMeters.size() + s.outputMeters.size());
  for (std::size_t i = 0; i < s.inputMeters.size(); ++i)
    out.push_back({std::format("input.{}", i + 1), std::clamp(s.inputMeters[i], 0.0f, 1.0f)});
  for (std::size_t i = 0; i < s.outputMeters.size(); ++i)
    out.push_back({std::format("x.meter.{}", s.inputMeters.size() + i), std::clamp(s.outputMeters[i], 0.0f, 1.0f)});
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

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue /*value*/) override {
    std::lock_guard lock(m_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "the Quantum isn't connected"});
    if (!deviceId.empty() && deviceId != deviceId_)
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
    if (!params_.contains(std::string(paramId)))
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    return std::unexpected(Error{Error::Code::InvalidArgument,
                                 std::format("'{}' is read-only: Tormix only reads the Quantum over USB so far", paramId)});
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
  // Shared with set(): the connected device's id and its parameters.
  std::string deviceId_;
  std::set<std::string, std::less<>> params_;
};

void QuantumUsbBackend::run(std::stop_token stop) {
  std::optional<usb::Device> dev;
  std::unique_ptr<usb::Client> client;
  const usb::StatusLayout* layout = nullptr;
  std::map<std::string, ParamValue, std::less<>> values;  // last values sent out
  std::string id;
  std::string lastProblem;  // logged once per problem, not every retry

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
    }
    if (!id.empty()) events_.push(DisconnectedEvent{id, std::move(reason)});
    id.clear();
    values.clear();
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
      auto model = usbDeviceModel(*dev, *layout, *status);
      id = model.info.id;
      for (const auto& [pid, p] : model.params) values[pid] = p.value;
      {
        std::lock_guard lock(m_);
        deviceId_ = id;
        params_.clear();
        for (const auto& [pid, p] : model.params) params_.insert(pid);
      }
      lastProblem.clear();
      log(LogEvent::Level::Info, std::format("connected to {} over USB (firmware {}, read-only)", model.info.name,
                                             model.info.firmware));
      events_.push(ConnectedEvent{std::move(model)});
      events_.push(MetersEvent{id, usbMeters(*status)});
      if (!sleepFor(stop, kPollInterval)) break;
      continue;
    }

    auto status = client->readStatus(*layout);
    if (!status) {
      // Unplugged, or someone else took it: start over.
      log(LogEvent::Level::Warn, "Quantum lost: " + status.error());
      close(status.error());
      if (!sleepFor(stop, kRetryInterval)) break;
      continue;
    }
    for (auto& [pid, v] : usbValues(*dev, *layout, *status)) {
      auto it = values.find(pid);
      if (it == values.end() || it->second == v) continue;  // only parameters in the snapshot
      it->second = v;
      events_.push(ValueChangedEvent{id, pid, std::move(v)});
    }
    events_.push(MetersEvent{id, usbMeters(*status)});
    if (!sleepFor(stop, kPollInterval)) break;
  }
  if (client) close("stopped");
}

}  // namespace

std::unique_ptr<IMixerBackend> createQuantumUsbBackend(BackendOptions options, UsbOpener open) {
  return std::make_unique<QuantumUsbBackend>(std::move(options), std::move(open));
}

}  // namespace tormix::quantum
