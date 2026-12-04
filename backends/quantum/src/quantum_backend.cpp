#include "tormix/quantum/quantum_backend.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "tormix/mixer/event_queue.hpp"
#include "tormix/platform/net.hpp"
#include "tormix/quantum/model.hpp"
#include "tormix/quantum/ucnet.hpp"

namespace tormix::quantum {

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
      {"clientName", "Tormix"},
      {"clientInternalName", "tormix"},
      {"clientType", "Mac"},
      {"clientDescription", "Tormix"},
      {"clientIdentifier", "tormix"},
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
    auto native = nativeFromCanonical(paramId);
    if (!native) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    std::optional<ucnet::Packet> packet;
    if (const auto* f = std::get_if<float>(&value)) {
      packet = ucnet::makeParamValue(kClientMixer, ucnet::kEndpointMixer, *native, std::clamp(*f, 0.0f, 1.0f));
    } else {
      const auto& text = std::get<std::string>(value);
      if (native->ends_with("/color")) {  // colors travel as "#RRGGBB" (or "" for none) and go out as PC
        auto abgr = colorToDevice(text);
        if (!abgr) return std::unexpected(Error{Error::Code::InvalidArgument, "color must be #RRGGBB or empty"});
        packet = ucnet::makeColorValue(kClientMixer, ucnet::kEndpointMixer, *native, *abgr);
      } else {
        packet = ucnet::makeStringValue(kClientMixer, ucnet::kEndpointMixer, *native, text);
      }
    }
    std::scoped_lock lock(mutex_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
    if (deviceId != deviceId_ && !deviceId.empty())
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
    outgoing_.push_back(std::move(*packet));
    return {};
  }

  std::expected<void, Error> requestScenes() override {
    std::scoped_lock lock(mutex_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
    queueSceneListLocked();
    return {};
  }

  std::expected<void, Error> storeScene(std::string_view name) override { return presetCommand("StorePreset", name); }
  std::expected<void, Error> recallScene(std::string_view name) override { return presetCommand("RestorePreset", name); }
  std::expected<void, Error> deleteScene(std::string_view name) override {
    if (name.empty() || name.find('/') != std::string_view::npos)
      return std::unexpected(Error{Error::Code::InvalidArgument, "invalid scene name"});
    std::scoped_lock lock(mutex_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
    outgoing_.push_back(ucnet::makeFileRequest(kClientMixer, ucnet::kEndpointMixer, nextFileRequest_++, "Dele" + sceneFile(name)));
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  void log(LogEvent::Level level, std::string msg) { events_.push(LogEvent{level, std::move(msg)}); }

  // Scene files are "scene/<name>.scene" (PROTOCOL.md "Scenes").
  static std::string sceneFile(std::string_view name) { return std::format("scene/{}.scene", name); }
  static std::string sceneName(std::string file) {
    if (file.starts_with("scene/")) file.erase(0, 6);
    if (file.ends_with(".scene")) file.resize(file.size() - 6);
    return file;
  }

  void queueSceneListLocked() {
    const auto id = nextFileRequest_++;
    sceneListRequests_.insert(id);
    outgoing_.push_back(ucnet::makeFileRequest(kClientMixer, ucnet::kEndpointMixer, id, "Listscene"));
  }

  std::expected<void, Error> presetCommand(std::string_view command, std::string_view name) {
    if (name.empty() || name.find('/') != std::string_view::npos)
      return std::unexpected(Error{Error::Code::InvalidArgument, "invalid scene name"});
    json msg{{"id", command}, {"url", "presets"}, {"presetTarget", ""}};
    if (command == "RestorePreset") msg["presetTargetSlave"] = 0;
    msg["presetFile"] = sceneFile(name);
    std::scoped_lock lock(mutex_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
    outgoing_.push_back(ucnet::makeJson(kClientMixer, ucnet::kEndpointMixer, msg.dump()));
    return {};
  }

  void run(std::stop_token st) {
    while (!st.stop_requested()) {
      auto reason = session(st);
      if (st.stop_requested()) break;
      if (!currentDevice().empty()) events_.push(DisconnectedEvent{currentDevice(), reason});
      else log(LogEvent::Level::Warn, reason);
      std::unique_lock lock(mutex_);
      // What was asked of that connection isn't for the next one (it may be another Quantum,
      // or changed meanwhile in Universal Control).
      deviceId_.clear();
      outgoing_.clear();
      sceneListRequests_.clear();
      wake_.wait_for(lock, st, kReconnectDelay, [] { return false; });
    }
  }

  // One connection lifetime; returns the reason it ended.
  std::string session(std::stop_token st) {
    auto tcp = platform::TcpSocket::connect(options_.host, options_.port, 2s);
    if (!tcp) return std::format("cannot reach ucdaemon at {}:{}: {}", options_.host, options_.port, tcp.error().message);
    auto udp = platform::UdpSocket::bindLoopback();
    if (!udp) return "cannot open UDP meter socket: " + udp.error().message;

    auto send = [&](const ucnet::Packet& p) -> std::expected<void, Error> {
      const auto wire = ucnet::encode(p);
      if (wire.empty()) return std::unexpected(Error{Error::Code::Protocol, "a message too long for UCNet"});
      return tcp->sendAll(wire);
    };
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
        // A message of a shape this build doesn't expect (another ucdaemon or firmware) is
        // skipped, not the end of the app.
        try {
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
            } else if ((id == "StoredPreset" || id == "RecalledPreset" || id == "DeletedPreset") && model &&
                       msg.value("presetType", std::string{}) == "scene") {
              const auto kind = id == "StoredPreset"    ? SceneEvent::Kind::Stored
                                : id == "DeletedPreset" ? SceneEvent::Kind::Deleted
                                                        : SceneEvent::Kind::Recalled;
              events_.push(SceneEvent{model->info.id, kind, sceneName(msg.value("presetFile", std::string{}))});
              if (kind != SceneEvent::Kind::Recalled) {
                std::scoped_lock lock(mutex_);
                queueSceneListLocked();
              }
            }
          } else if (packet->type == "FD" && model) {
            auto fd = ucnet::parseFileData(*packet);
            if (!fd) continue;
            {
              std::scoped_lock lock(mutex_);
              if (!sceneListRequests_.erase(fd->requestId)) continue;
            }
            auto list = json::parse(fd->content, nullptr, false);
            if (list.is_discarded()) continue;
            ScenesEvent ev{model->info.id, {}};
            for (const auto& f : list.value("files", json::array()))
              ev.scenes.push_back(sceneName(f.value("name", std::string{})));
            events_.push(std::move(ev));
          } else if (packet->type == "PV" && model) {
            auto pv = ucnet::parseParamValue(*packet);
            if (!pv) continue;
            auto canonical = canonicalFromNative(pv->path);
            if (!canonical) continue;
            if (auto* p = model->find(*canonical)) p->value = pv->value;
            events_.push(ValueChangedEvent{model->info.id, *canonical, pv->value});
          } else if (packet->type == "PS" && model) {
            auto ps = ucnet::parseStringValue(*packet);
            if (!ps) continue;
            auto canonical = canonicalFromNative(ps->path);
            if (!canonical) continue;
            if (auto* p = model->find(*canonical)) p->value = ps->text;
            events_.push(ValueChangedEvent{model->info.id, *canonical, ps->text});
          } else if (packet->type == "PC" && model) {
            auto pc = ucnet::parseColorValue(*packet);
            if (!pc) continue;
            auto canonical = canonicalFromNative(pc->path);
            if (!canonical) continue;
            ParamValue value = colorFromDevice(pc->value);
            if (auto* p = model->find(*canonical)) p->value = value;
            events_.push(ValueChangedEvent{model->info.id, *canonical, value});
          }
        } catch (const json::exception& e) {
          log(LogEvent::Level::Warn, std::format("skipped a {} message: {}", packet->type, e.what()));
        }
      }

      // Publish the model once we have Synchronize (+ device list, or after a grace period).
      if (pendingSync && (deviceInfo || Clock::now() - pendingSince > kDeviceListGrace)) {
        DeviceInfo info = deviceInfo.value_or(DeviceInfo{.id = "quantum-0", .name = "Quantum", .backend = "quantum"});
        auto built = [&]() -> std::expected<DeviceModel, Error> {
          try {
            return buildModel(*pendingSync, std::move(info));
          } catch (const json::exception& e) {
            return std::unexpected(Error{Error::Code::Protocol, std::format("Synchronize: {}", e.what())});
          }
        }();
        pendingSync.reset();
        if (!built) {
          log(LogEvent::Level::Error, built.error().message);
        } else {
          model = std::move(*built);
          setDevice(model->info.id);
          events_.push(ConnectedEvent{*model});
          std::scoped_lock lock(mutex_);
          queueSceneListLocked();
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

      std::vector<ucnet::Packet> out;
      if (model) {
        std::scoped_lock lock(mutex_);
        out.swap(outgoing_);
      }
      for (const auto& packet : out)
        if (auto r = send(packet); !r) return r.error().message;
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
  std::vector<ucnet::Packet> outgoing_;          // guarded by mutex_; sent once the device model is known
  std::uint16_t nextFileRequest_ = 1;           // guarded by mutex_
  std::set<std::uint16_t> sceneListRequests_;   // guarded by mutex_
  std::string deviceId_;                        // guarded by mutex_
  std::jthread thread_;                         // last: joins before members above are destroyed
};

}  // namespace

std::unique_ptr<IMixerBackend> createQuantumBackend(BackendOptions options) {
  return std::make_unique<QuantumBackend>(std::move(options));
}

}  // namespace tormix::quantum
