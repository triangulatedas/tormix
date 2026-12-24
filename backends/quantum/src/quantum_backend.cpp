#include "tormix/quantum/quantum_backend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "tormix/audio/devices.hpp"
#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/soft_model.hpp"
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
constexpr auto kPresenceInterval = 1s;  // how often the system is asked whether the Quantum is there
constexpr auto kReconnectDelay = 2s;
constexpr auto kNoStateWait = 5s;  // the Quantum there but no state from ucdaemon this long: connect again
constexpr auto kMeterInterval = 33ms;  // publish meter peaks ~30 times a second
constexpr auto kMeterStale = 300ms;    // no meter datagrams this long: publish silence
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
  QuantumBackend(BackendOptions options, std::chrono::milliseconds announcementWait,
                 std::function<bool(const std::string&)> devicePresent)
      : options_(std::move(options)), announcementWait_(announcementWait), devicePresent_(std::move(devicePresent)) {
    if (!devicePresent_) devicePresent_ = [](const std::string& name) { return audio::systemDevicePresent(name); };
    portGiven_ = options_.port != 0;  // --port: that one only
    if (!portGiven_) options_.port = ucnet::kDefaultPort;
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
    std::scoped_lock lock(mutex_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
    auto checked = checkSet(known_, deviceId, paramId, std::move(value));
    if (!checked) return std::unexpected(checked.error());
    auto native = nativeFromCanonical(paramId);
    if (!native) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    std::optional<ucnet::Packet> packet;
    if (const auto* f = std::get_if<float>(&*checked)) {
      packet = ucnet::makeParamValue(kClientMixer, mixerEp_.load(), *native, *f);
    } else {
      const auto& text = std::get<std::string>(*checked);
      if (native->ends_with("/color")) {  // colors travel as "#RRGGBB" (or "" for none) and go out as PC
        auto abgr = colorToDevice(text);
        if (!abgr) return std::unexpected(Error{Error::Code::InvalidArgument, "color must be #RRGGBB or empty"});
        packet = ucnet::makeColorValue(kClientMixer, mixerEp_.load(), *native, *abgr);
      } else {
        packet = ucnet::makeStringValue(kClientMixer, mixerEp_.load(), *native, text);
      }
    }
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
    outgoing_.push_back(ucnet::makeFileRequest(kClientMixer, mixerEp_.load(), nextFileRequest_++, "Dele" + sceneFile(name)));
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
    outgoing_.push_back(ucnet::makeFileRequest(kClientMixer, mixerEp_.load(), id, "Listscene"));
  }

  std::expected<void, Error> presetCommand(std::string_view command, std::string_view name) {
    if (name.empty() || name.find('/') != std::string_view::npos)
      return std::unexpected(Error{Error::Code::InvalidArgument, "invalid scene name"});
    json msg{{"id", command}, {"url", "presets"}, {"presetTarget", ""}};
    if (command == "RestorePreset") msg["presetTargetSlave"] = 0;
    msg["presetFile"] = sceneFile(name);
    std::scoped_lock lock(mutex_);
    if (deviceId_.empty()) return std::unexpected(Error{Error::Code::NotConnected, "no device"});
    outgoing_.push_back(ucnet::makeJson(kClientMixer, mixerEp_.load(), msg.dump()));
    return {};
  }

  void run(std::stop_token st) {
    while (!st.stop_requested()) {
      auto reason = session(st);
      if (st.stop_requested()) break;
      if (!currentDevice().empty()) events_.push(DisconnectedEvent{currentDevice(), reason});
      else log(reason.ends_with(" is back") ? LogEvent::Level::Info : LogEvent::Level::Warn, reason);
      std::unique_lock lock(mutex_);
      // What was asked of that connection isn't for the next one (it may be another Quantum,
      // or changed meanwhile in Universal Control).
      deviceId_.clear();
      outgoing_.clear();
      sceneListRequests_.clear();
      wake_.wait_for(lock, st, kReconnectDelay, [] { return false; });
    }
  }

  [[nodiscard]] bool onThisComputer() const { return options_.host == "localhost" || options_.host.starts_with("127."); }

  // The next announcement from ucdaemon on `udp` (waiting up to `wait`); nullopt when none came.
  // One from another computer says nothing about the ucdaemon here.
  std::optional<ucnet::Announcement> announcement(platform::UdpSocket& udp, std::chrono::milliseconds wait, std::stop_token st) const {
    std::array<std::byte, 2048> buf{};
    const auto until = Clock::now() + wait;
    do {
      const auto once = std::min<std::chrono::milliseconds>(wait, 200ms);
      auto n = onThisComputer() ? udp.recvLocal(buf, once) : udp.recv(buf, once);
      if (!n) return std::nullopt;
      if (*n > 0)
        if (auto a = ucnet::parseAnnouncement(std::span(buf.data(), *n))) return a;
    } while (!st.stop_requested() && Clock::now() < until);
    return std::nullopt;
  }
  // Takes what an announcement says; true when it differs from what is used now.
  bool follow(const ucnet::Announcement& a) {
    // --port: that daemon only. Another one announcing (Universal Control running on the same
    // machine as a test's fake daemon, say) says nothing about this one's mixer.
    if (portGiven_ && a.port != options_.port) return false;
    bool moved = false;
    if (!portGiven_ && a.port != options_.port) {
      options_.port = a.port;
      moved = true;
    }
    if (a.mixer != mixerEp_.load()) {
      mixerEp_ = a.mixer;
      moved = true;
    }
    return moved;
  }

  // Whether `a` tells of a move, not of a second Quantum. ucdaemon announces each device every few
  // seconds: while the one used here (`working`) is still announced, another one is another device's;
  // when that one comes twice (`others`: those heard since) with nothing of ours between, ours is gone.
  [[nodiscard]] bool movedTo(const ucnet::Announcement& a, bool working, std::vector<ucnet::Announcement>& others) const {
    if (a.port == options_.port && a.mixer == mixerEp_.load()) {
      others.clear();
      return false;
    }
    if (!working || std::ranges::find(others, a) != others.end()) return true;
    others.push_back(a);
    return false;
  }

  // One connection to ucdaemon: what the thread keeps between rounds.
  struct Connection {
    platform::TcpSocket tcp;
    platform::UdpSocket udp;  // the meters
    ucnet::StreamDecoder decoder;
    std::array<std::byte, 64 * 1024> buf{};
    Clock::time_point connectedAt = Clock::now();
    Clock::time_point lastKeepAlive = Clock::now();
    std::optional<json> pendingSync;
    Clock::time_point pendingSince = Clock::now();
    std::optional<DeviceInfo> deviceInfo;
    bool listedEmpty = false;  // ucdaemon said it has no device: no model from a Synchronize
    std::optional<DeviceModel> model;
    std::vector<float> meterPeaks;  // max per meter slot since the last MetersEvent
    Clock::time_point lastMeters = Clock::now();
    bool meterFresh = false;  // datagrams since the last MetersEvent
    // ucdaemon keeps a Quantum that is switched off in its list, with the state it had: the
    // system's USB audio device is what tells. Gone (twice in a row, a second apart): this
    // connection ends, the app shows it lost. Not there when the model came: held back until
    // it is, then a fresh connection (ucdaemon's state from before is stale).
    Clock::time_point lastPresence = Clock::now() - kPresenceInterval;
    int absent = 0;
    bool heldBack = false;
    std::vector<ucnet::Announcement> others;  // movedTo()

    std::expected<void, Error> send(const ucnet::Packet& p) {
      const auto wire = ucnet::encode(p);
      if (wire.empty()) return std::unexpected(Error{Error::Code::Protocol, "a message too long for UCNet"});
      return tcp.sendAll(wire);
    }
  };
  // Why a connection ends; nullopt: it goes on.
  using End = std::optional<std::string>;

  // One connection lifetime; returns the reason it ended.
  std::string session(std::stop_token st) {
    // ucdaemon's announcements: where it listens and where the Quantum's mixer is, both of
    // which change (it started again; the Quantum was switched off and on).
    auto discovery = platform::UdpSocket::bindShared(ucnet::kDiscoveryPort);
    auto tcp = platform::TcpSocket::connect(options_.host, options_.port, 2s);
    if (!tcp && discovery)
      if (const auto a = announcement(*discovery, announcementWait_, st); a && follow(*a)) {
        log(LogEvent::Level::Info, std::format("ucdaemon announces port {}, mixer {:#04x}", options_.port, mixerEp_.load()));
        tcp = platform::TcpSocket::connect(options_.host, options_.port, 2s);
      }
    if (!tcp) return std::format("cannot reach ucdaemon at {}:{}: {}", options_.host, options_.port, tcp.error().message);
    auto udp = platform::UdpSocket::bindLoopback();
    if (!udp) return "cannot open UDP meter socket: " + udp.error().message;
    Connection c{.tcp = std::move(*tcp), .udp = std::move(*udp)};
    if (auto end = subscribe(c)) return *end;
    log(LogEvent::Level::Info, std::format("connected to ucdaemon at {}:{}", options_.host, options_.port));

    while (!st.stop_requested()) {
      auto n = c.tcp.recv(c.buf, 10ms);
      if (!n) return n.error().message;
      if (discovery)
        if (const auto a = announcement(*discovery, 0ms, st); a && movedTo(*a, c.model.has_value(), c.others) && follow(*a))
          return std::format("ucdaemon moved the Quantum (port {}, mixer {:#04x}): connecting there", options_.port, mixerEp_.load());
      c.decoder.feed(std::span(c.buf.data(), *n));
      while (auto packet = c.decoder.next()) {
        // A message of a shape this build doesn't expect (another ucdaemon or firmware) is
        // skipped, not the end of the app.
        try {
          if (auto end = handlePacket(c, *packet)) return *end;
        } catch (const json::exception& e) {
          log(LogEvent::Level::Warn, std::format("skipped a {} message: {}", packet->type, e.what()));
        }
      }
      if (auto end = checkPresence(c)) return *end;
      publishModel(c);
      readMeters(c);
      publishMeters(c);
      if (auto end = sendQueued(c)) return *end;
    }
    return "stopped";
  }

  End subscribe(Connection& c) {
    const auto sub = subscribeJson();
    for (auto [client, endpoint] : {std::pair{kClientDevices, ucnet::kEndpointDevices},
                                    std::pair{kClientMixer, mixerEp_.load()}}) {
      if (auto r = c.send(ucnet::makeUdpAnnounce(endpoint, c.udp.port())); !r) return r.error().message;
      if (auto r = c.send(ucnet::makeJson(client, endpoint, sub)); !r) return r.error().message;
    }
    return std::nullopt;
  }

  End handlePacket(Connection& c, const ucnet::Packet& packet) {
    if (packet.type == "JM" || packet.type == "ZM" || packet.type == "ZB") return handleJson(c, packet);
    if (!c.model) return std::nullopt;
    if (packet.type == "FD") {
      handleFileData(*c.model, packet);
    } else if (packet.type == "PV") {
      if (const auto pv = ucnet::parseParamValue(packet)) valueCame(*c.model, pv->path, pv->value);
    } else if (packet.type == "PS") {
      if (const auto ps = ucnet::parseStringValue(packet)) valueCame(*c.model, ps->path, ps->text);
    } else if (packet.type == "PC") {
      if (const auto pc = ucnet::parseColorValue(packet)) valueCame(*c.model, pc->path, colorFromDevice(pc->value));
    }
    return std::nullopt;
  }

  void valueCame(DeviceModel& model, const std::string& path, ParamValue value) {
    const auto canonical = canonicalFromNative(path);
    if (!canonical) return;
    if (auto* p = model.find(*canonical)) p->value = value;
    events_.push(ValueChangedEvent{model.info.id, *canonical, std::move(value)});
  }

  // For finding out what ucdaemon says: every message to the file TORMIX_UCNET_LOG names.
  static void logMessage(const std::string& id, const json& msg) {
    static const char* logFile = std::getenv("TORMIX_UCNET_LOG");
    if (!logFile) return;
    if (std::FILE* f = std::fopen(logFile, "a")) {
      std::fprintf(f, "%s\n", id == "Synchronize" ? "{\"id\":\"Synchronize\",\"logged\":\"content left out\"}" : msg.dump().c_str());
      std::fclose(f);
    }
  }

  End handleJson(Connection& c, const ucnet::Packet& packet) {
    auto text = ucnet::jsonText(packet);
    if (!text) {
      log(LogEvent::Level::Warn, text.error().message);
      return std::nullopt;
    }
    auto msg = json::parse(*text, nullptr, false);
    if (msg.is_discarded()) return std::nullopt;
    const auto id = msg.value("id", std::string{});
    logMessage(id, msg);
    if (id == "UpdateDevices") {
      // ucdaemon runs on when the Quantum is switched off or unplugged: the device leaves
      // its list then, and comes back to it. Gone: this connection ends (the app shows it
      // lost and connects again). Back: connect again, the subscription brings its state.
      auto listed = parseDeviceInfo(msg, c.model ? c.model->info.id : std::string{});
      if (c.model && (!listed || listed->id != c.model->info.id))
        return std::format("{} is gone (switched off or unplugged)", c.model->info.name);
      if (!c.model && listed && c.listedEmpty) return std::format("{} is back", listed->name);
      c.listedEmpty = !listed;
      c.deviceInfo = std::move(listed);
    } else if (id == "Synchronize") {
      c.pendingSync = std::move(msg);
      c.pendingSince = Clock::now();
    } else if ((id == "StoredPreset" || id == "RecalledPreset" || id == "DeletedPreset") && c.model &&
               msg.value("presetType", std::string{}) == "scene") {
      const auto kind = id == "StoredPreset"    ? SceneEvent::Kind::Stored
                        : id == "DeletedPreset" ? SceneEvent::Kind::Deleted
                                                : SceneEvent::Kind::Recalled;
      events_.push(SceneEvent{c.model->info.id, kind, sceneName(msg.value("presetFile", std::string{}))});
      if (kind != SceneEvent::Kind::Recalled) {
        std::scoped_lock lock(mutex_);
        queueSceneListLocked();
      }
    }
    return std::nullopt;
  }

  // The scenes' list, when Tormix asked for it.
  void handleFileData(const DeviceModel& model, const ucnet::Packet& packet) {
    auto fd = ucnet::parseFileData(packet);
    if (!fd) return;
    {
      std::scoped_lock lock(mutex_);
      if (!sceneListRequests_.erase(fd->requestId)) return;
    }
    auto list = json::parse(fd->content, nullptr, false);
    if (list.is_discarded()) return;
    ScenesEvent ev{model.info.id, {}};
    for (const auto& f : list.value("files", json::array()))
      ev.scenes.push_back(sceneName(f.value("name", std::string{})));
    events_.push(std::move(ev));
  }

  End checkPresence(Connection& c) {
    if (Clock::now() - c.lastPresence < kPresenceInterval || (!c.model && !c.deviceInfo)) return std::nullopt;
    c.lastPresence = Clock::now();
    const auto& name = c.model ? c.model->info.name : c.deviceInfo->name;
    const bool here = devicePresent_(name);
    if (c.model) {
      c.absent = here ? 0 : c.absent + 1;
      if (c.absent >= 2) return std::format("{} is gone (switched off or unplugged)", name);
    } else if (here && (c.heldBack || Clock::now() - c.connectedAt > kNoStateWait)) {
      // Back: a fresh connection gets its state (ucdaemon doesn't send it to a connection
      // made while the Quantum was off).
      return std::format("{} is back", name);
    }
    return std::nullopt;
  }

  // Publishes the model once Synchronize is here (+ the device list, or after a grace period).
  void publishModel(Connection& c) {
    if (c.pendingSync && c.listedEmpty) c.pendingSync.reset();
    if (c.pendingSync && c.deviceInfo && !devicePresent_(c.deviceInfo->name)) {  // switched off: its state is old
      c.pendingSync.reset();
      if (!c.heldBack)
        log(LogEvent::Level::Info, std::format("{}: waiting for it in the system's audio devices (switched off?)", c.deviceInfo->name));
      c.heldBack = true;
    }
    if (c.pendingSync && (c.deviceInfo || Clock::now() - c.pendingSince > kDeviceListGrace)) {
      DeviceInfo info = c.deviceInfo.value_or(DeviceInfo{.id = "quantum-0", .name = "Quantum", .backend = "quantum"});
      auto built = [&]() -> std::expected<DeviceModel, Error> {
        try {
          return buildModel(*c.pendingSync, std::move(info));
        } catch (const json::exception& e) {
          return std::unexpected(Error{Error::Code::Protocol, std::format("Synchronize: {}", e.what())});
        }
      }();
      c.pendingSync.reset();
      if (!built) {
        log(LogEvent::Level::Error, built.error().message);
      } else {
        c.model = std::move(*built);
        setDevice(*c.model);
        events_.push(ConnectedEvent{*c.model});
        std::scoped_lock lock(mutex_);
        queueSceneListLocked();
      }
    }
  }

  // Meter datagrams (~340/s): drains them all, keeping the peak per slot.
  void readMeters(Connection& c) {
    while (true) {
      auto m = c.udp.recv(c.buf, 0ms);
      if (!m || *m == 0) break;
      auto meters = ucnet::parseMeters(std::span<const std::byte>(c.buf.data(), *m));
      if (!meters || !c.model) continue;
      const std::size_t end = meters->offset + meters->levels.size();
      if (c.meterPeaks.size() < end) c.meterPeaks.resize(end, 0.0f);
      for (std::size_t i = 0; i < meters->levels.size(); ++i) {
        float& peak = c.meterPeaks[meters->offset + i];
        peak = std::max(peak, static_cast<float>(meters->levels[i]) / 65535.0f);
      }
      c.meterFresh = true;
    }
  }

  // The peaks, about 30 times a second.
  void publishMeters(Connection& c) {
    // Only levels that came since the last event: on Windows ucdaemon sends the datagrams in
    // batches every ~85 ms, and an event between two batches would show every meter silent.
    // Nothing for a while (the stream stopped): the meters fall to silence.
    if (c.model && !c.meterPeaks.empty() && Clock::now() - c.lastMeters >= kMeterInterval &&
        (c.meterFresh || Clock::now() - c.lastMeters >= kMeterStale)) {
      c.lastMeters = Clock::now();
      c.meterFresh = false;
      MetersEvent ev{c.model->info.id, {}};
      const auto auxCount = static_cast<std::size_t>(std::ranges::count_if(c.model->mixes, [](const Mix& mx) { return mx.id != "main"; }));
      ev.levels.reserve(c.meterPeaks.size());
      for (std::size_t i = 0; i < c.meterPeaks.size(); ++i) {
        ev.levels.push_back({meterId(i, c.model->inputs.size(), auxCount), c.meterPeaks[i]});
        c.meterPeaks[i] = 0.0f;
      }
      events_.push(std::move(ev));
    }
  }

  // Keep-alives, and what the commands queued (once the model is known).
  End sendQueued(Connection& c) {
    if (Clock::now() - c.lastKeepAlive >= kKeepAliveInterval) {
      c.lastKeepAlive = Clock::now();
      if (auto r = c.send(ucnet::makeKeepAlive(kClientDevices, ucnet::kEndpointDevices)); !r) return r.error().message;
      if (auto r = c.send(ucnet::makeKeepAlive(kClientMixer, mixerEp_.load())); !r) return r.error().message;
    }
    std::vector<ucnet::Packet> out;
    if (c.model) {
      std::scoped_lock lock(mutex_);
      out.swap(outgoing_);
    }
    for (const auto& packet : out)
      if (auto r = c.send(packet); !r) return r.error().message;
    return std::nullopt;
  }

  static std::string deviceIdOf(const json& device) {
    const auto serial = device.value("serialNumber", std::string{});
    return "quantum-" + (serial.empty() ? std::string{"0"} : serial);
  }
  // The device `id` in ucdaemon's list, else the first.
  static std::optional<DeviceInfo> parseDeviceInfo(const json& msg, const std::string& id) {
    const auto list = msg.value("deviceList", json::array());
    if (list.empty()) return std::nullopt;
    const auto it = std::ranges::find_if(list, [&](const json& x) { return deviceIdOf(x) == id; });
    const auto& d = it != list.end() ? *it : list.front();  // TODO: several UCNET devices -> several mixer endpoints
    DeviceInfo info;
    info.serial = d.value("serialNumber", std::string{});
    info.name = d.value("name", std::string{"Quantum"});
    info.firmware = d.value("installedVersion", std::string{});
    info.id = deviceIdOf(d);
    info.backend = "quantum";
    return info;
  }

  std::string currentDevice() {
    std::scoped_lock lock(mutex_);
    return deviceId_;
  }
  void setDevice(const DeviceModel& model) {
    std::scoped_lock lock(mutex_);
    deviceId_ = model.info.id;
    known_ = model;
  }

  BackendOptions options_;  // its port: the one ucdaemon was last found on (the backend thread only)
  const std::chrono::milliseconds announcementWait_;
  std::function<bool(const std::string&)> devicePresent_;  // the backend thread only
  bool portGiven_ = false;
  // The Quantum's mixer endpoint in ucdaemon, as last announced (the commands read it too).
  std::atomic<std::uint8_t> mixerEp_{ucnet::kEndpointMixer};
  EventQueue<BackendEvent> events_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::vector<ucnet::Packet> outgoing_;          // guarded by mutex_; sent once the device model is known
  std::uint16_t nextFileRequest_ = 1;           // guarded by mutex_
  std::set<std::uint16_t> sceneListRequests_;   // guarded by mutex_
  std::string deviceId_;                        // guarded by mutex_
  DeviceModel known_;                           // guarded by mutex_: its parameters, for set(); not their values
  std::jthread thread_;                         // last: joins before members above are destroyed
};

}  // namespace

std::unique_ptr<IMixerBackend> createQuantumBackend(BackendOptions options, std::chrono::milliseconds announcementWait,
                                                    std::function<bool(const std::string&)> devicePresent) {
  return std::make_unique<QuantumBackend>(std::move(options), announcementWait, std::move(devicePresent));
}

}  // namespace tormix::quantum
