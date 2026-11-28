#include "oqm/quantum/quantum_backend.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "oqm/mixer/event_queue.hpp"
#include "oqm/platform/net.hpp"
#include "oqm/quantum/model.hpp"
#include "oqm/quantum/ucnet.hpp"

namespace oqm::quantum {

namespace {

using namespace std::chrono_literals;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

// Our client ids per endpoint (any value works; these mirror Universal Control).
constexpr std::uint8_t kClientDevices = 0x64;
constexpr std::uint8_t kClientMixer = 0x6a;
constexpr auto kKeepAliveInterval = 1s;
constexpr auto kReconnectDelay = 2s;
constexpr auto kMeterInterval = 33ms;  // publish meter peaks ~30 times a second
constexpr auto kDeviceListGrace = 1s;  // wait this long for UpdateDevices before using defaults

std::string subscribeJson() {
  return json{
      {"id", "Subscribe"},
      {"clientName", "Open Quantum Mixer"},
      {"clientInternalName", "oqm"},
      {"clientType", "Mac"},
      {"clientDescription", "Open Quantum Mixer"},
      {"clientIdentifier", "open-quantum-mixer"},
      {"clientOptions", ""},
      {"clientEncoding", 23106},
  }.dump();
}

class QuantumBackend final : public IMixerBackend {
 public:
  explicit QuantumBackend(BackendOptions options) : options_(std::move(options)) {
    if (options_.port == 0) options_.port = ucnet::kDefaultPort;
  }
  ~QuantumBackend() override { stop(); }

  [[nodiscard]] std::string_view name() const override { return "quantum"; }

  std::expected<void, Error> start() override {
    if (thread_.joinable()) return {};
    thread_ = std::jthread([this](std::stop_token st) { run(st); });
    return {};
  }

  void stop() override {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    wake_.notify_all();
    thread_.join();
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    const auto* f = std::get_if<float>(&value);
    if (!f) return std::unexpected(Error{Error::Code::Unsupported, "text parameters cannot be written yet"});
    auto native = nativeFromCanonical(paramId);
    if (!native) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    std::scoped_lock lock(mutex_);
    if (deviceId != deviceId_ && !deviceId.empty())
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
    outgoing_.push_back({*native, std::clamp(*f, 0.0f, 1.0f)});
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  void log(LogEvent::Level level, std::string msg) { events_.push(LogEvent{level, std::move(msg)}); }

  void run(std::stop_token st) {
    while (!st.stop_requested()) {
      auto reason = session(st);
      if (st.stop_requested()) break;
      if (!currentDevice().empty()) events_.push(DisconnectedEvent{currentDevice(), reason});
      else log(LogEvent::Level::Warn, reason);
      setDevice({});
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, st, kReconnectDelay, [] { return false; });
    }
  }

  // One connection lifetime; returns the reason it ended.
  std::string session(std::stop_token st) {
    auto tcp = platform::TcpSocket::connect(options_.host, options_.port, 2s);
    if (!tcp) return std::format("cannot reach ucdaemon at {}:{}: {}", options_.host, options_.port, tcp.error().message);
    auto udp = platform::UdpSocket::bindLoopback();
    if (!udp) return "cannot open UDP meter socket: " + udp.error().message;

    auto send = [&](const ucnet::Packet& p) { return tcp->sendAll(ucnet::encode(p)); };
    const auto sub = subscribeJson();
    for (auto [client, endpoint] : {std::pair{kClientDevices, ucnet::kEndpointDevices},
                                    std::pair{kClientMixer, ucnet::kEndpointMixer}}) {
      if (auto r = send(ucnet::makeUdpAnnounce(endpoint, udp->port())); !r) return r.error().message;
      if (auto r = send(ucnet::makeJson(client, endpoint, sub)); !r) return r.error().message;
    }
    log(LogEvent::Level::Info, std::format("connected to ucdaemon at {}:{}", options_.host, options_.port));

    ucnet::StreamDecoder decoder;
    std::array<std::byte, 64 * 1024> buf{};
    auto lastKeepAlive = Clock::now();
    std::optional<json> pendingSync;
    auto pendingSince = Clock::now();
    std::optional<DeviceInfo> deviceInfo;
    std::optional<DeviceModel> model;
    std::vector<float> meterPeaks;  // max per meter slot since the last MetersEvent
    auto lastMeters = Clock::now();

    while (!st.stop_requested()) {
      auto n = tcp->recv(buf, 10ms);
      if (!n) return n.error().message;
      decoder.feed(std::span(buf.data(), *n));

      while (auto packet = decoder.next()) {
        if (packet->type == "JM" || packet->type == "ZM" || packet->type == "ZB") {
          auto text = ucnet::jsonText(*packet);
          if (!text) {
            log(LogEvent::Level::Warn, text.error().message);
            continue;
          }
          auto msg = json::parse(*text, nullptr, false);
          if (msg.is_discarded()) continue;
          const auto id = msg.value("id", std::string{});
          if (id == "UpdateDevices") {
            deviceInfo = parseDeviceInfo(msg);
          } else if (id == "Synchronize") {
            pendingSync = std::move(msg);
            pendingSince = Clock::now();
          }
        } else if (packet->type == "PV" && model) {
          auto pv = ucnet::parseParamValue(*packet);
          if (!pv) continue;
          auto canonical = canonicalFromNative(pv->path);
          if (!canonical) continue;
          if (auto* p = model->find(*canonical)) p->value = pv->value;
          events_.push(ValueChangedEvent{model->info.id, *canonical, pv->value});
        } else if (packet->type == "PC" && model) {
          auto pc = ucnet::parseColorValue(*packet);
          if (!pc) continue;
          auto canonical = canonicalFromNative(pc->path);
          if (!canonical) continue;
          ParamValue value = colorFromDevice(pc->value);
          if (auto* p = model->find(*canonical)) p->value = value;
          events_.push(ValueChangedEvent{model->info.id, *canonical, value});
        }
      }

      // Publish the model once we have Synchronize (+ device list, or after a grace period).
      if (pendingSync && (deviceInfo || Clock::now() - pendingSince > kDeviceListGrace)) {
        DeviceInfo info = deviceInfo.value_or(DeviceInfo{.id = "quantum-0", .name = "Quantum", .backend = "quantum"});
        auto built = buildModel(*pendingSync, std::move(info));
        pendingSync.reset();
        if (!built) {
          log(LogEvent::Level::Error, built.error().message);
        } else {
          model = std::move(*built);
          setDevice(model->info.id);
          events_.push(ConnectedEvent{*model});
        }
      }

      // Meter datagrams (~340/s): drain them all, keep the peak per slot, publish ~30 times a second.
      while (true) {
        auto m = udp->recv(buf, 0ms);
        if (!m || *m == 0) break;
        auto meters = ucnet::parseMeters(std::span<const std::byte>(buf.data(), *m));
        if (!meters || !model) continue;
        const std::size_t end = meters->offset + meters->levels.size();
        if (meterPeaks.size() < end) meterPeaks.resize(end, 0.0f);
        for (std::size_t i = 0; i < meters->levels.size(); ++i) {
          float& peak = meterPeaks[meters->offset + i];
          peak = std::max(peak, static_cast<float>(meters->levels[i]) / 65535.0f);
        }
      }
      if (model && !meterPeaks.empty() && Clock::now() - lastMeters >= kMeterInterval) {
        lastMeters = Clock::now();
        MetersEvent ev{model->info.id, {}};
        const auto auxCount = static_cast<std::size_t>(std::ranges::count_if(model->mixes, [](const Mix& mx) { return mx.id != "main"; }));
        ev.levels.reserve(meterPeaks.size());
        for (std::size_t i = 0; i < meterPeaks.size(); ++i) {
          ev.levels.push_back({meterId(i, model->inputs.size(), auxCount), meterPeaks[i]});
          meterPeaks[i] = 0.0f;
        }
        events_.push(std::move(ev));
      }

      if (Clock::now() - lastKeepAlive >= kKeepAliveInterval) {
        lastKeepAlive = Clock::now();
        if (auto r = send(ucnet::makeKeepAlive(kClientDevices, ucnet::kEndpointDevices)); !r) return r.error().message;
        if (auto r = send(ucnet::makeKeepAlive(kClientMixer, ucnet::kEndpointMixer)); !r) return r.error().message;
      }

      std::vector<ucnet::ParamValueMsg> out;
      {
        std::scoped_lock lock(mutex_);
        out.swap(outgoing_);
      }
      for (const auto& pv : out) {
        if (!model) break;
        if (auto r = send(ucnet::makeParamValue(kClientMixer, ucnet::kEndpointMixer, pv.path, pv.value)); !r)
          return r.error().message;
      }
    }
    return "stopped";
  }

  static std::optional<DeviceInfo> parseDeviceInfo(const json& msg) {
    const auto list = msg.value("deviceList", json::array());
    if (list.empty()) return std::nullopt;
    const auto& d = list.front();  // TODO: several UCNET devices -> several mixer endpoints
    DeviceInfo info;
    info.serial = d.value("serialNumber", std::string{});
    info.name = d.value("name", std::string{"Quantum"});
    info.firmware = d.value("installedVersion", std::string{});
    info.id = "quantum-" + (info.serial.empty() ? std::string{"0"} : info.serial);
    info.backend = "quantum";
    return info;
  }

  std::string currentDevice() {
    std::scoped_lock lock(mutex_);
    return deviceId_;
  }
  void setDevice(std::string id) {
    std::scoped_lock lock(mutex_);
    deviceId_ = std::move(id);
  }

  BackendOptions options_;
  EventQueue<BackendEvent> events_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::vector<ucnet::ParamValueMsg> outgoing_;  // guarded by mutex_
  std::string deviceId_;                        // guarded by mutex_
  std::jthread thread_;                         // last: joins before members above are destroyed
};

}  // namespace

std::unique_ptr<IMixerBackend> createQuantumBackend(BackendOptions options) {
  return std::make_unique<QuantumBackend>(std::move(options));
}

}  // namespace oqm::quantum
