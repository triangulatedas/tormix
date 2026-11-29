#include "tormix/scarlett2/scarlett2_backend.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "tormix/mixer/event_queue.hpp"
#include "tormix/scarlett2/client.hpp"
#include "tormix/scarlett2/device_model.hpp"

namespace tormix::scarlett2 {

namespace {

using namespace std::chrono_literals;

class Scarlett2Backend final : public IMixerBackend {
 public:
  Scarlett2Backend(BackendOptions /*options*/, std::vector<platform::ProcessRule> conflicting, UsbOpener open)
      : conflicting_(std::move(conflicting)), open_(open ? std::move(open) : UsbOpener(openUsb)) {}
  ~Scarlett2Backend() override { stop(); }
  Scarlett2Backend(const Scarlett2Backend&) = delete;
  Scarlett2Backend& operator=(const Scarlett2Backend&) = delete;

  [[nodiscard]] std::string_view name() const override { return "scarlett2"; }

  std::expected<void, Error> start() override {
    std::lock_guard lock(m_);
    if (thread_.joinable()) return {};
    stop_ = false;
    thread_ = std::thread([this] { run(); });
    return {};
  }

  void stop() override {
    {
      std::lock_guard lock(m_);
      if (!thread_.joinable()) return;
      stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    std::lock_guard lock(m_);
    if (!model_ || (!deviceId.empty() && deviceId != deviceId_))
      return std::unexpected(Error{Error::Code::NotConnected, "the Scarlett isn't connected"});
    auto change = changeFor(*model_, paramId, value);
    if (!change) return std::unexpected(Error{Error::Code::InvalidArgument, change.error()});
    pending_.emplace_back(std::string(paramId), *change);
    cv_.notify_all();
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  void log(LogEvent::Level level, std::string msg) { events_.push(LogEvent{level, std::move(msg)}); }

  // false when stopping; wakes early for a queued change.
  bool sleepFor(std::chrono::milliseconds d) {
    std::unique_lock lock(m_);
    cv_.wait_for(lock, d, [&] { return stop_ || !pending_.empty(); });
    return !stop_;
  }

  std::string holder() const {
    if (conflicting_.empty()) return {};
    for (const auto& r : platform::checkRules(conflicting_, platform::listProcesses()))
      if (!r.ok) return r.rule->displayName;
    return {};
  }

  void run();

  std::vector<platform::ProcessRule> conflicting_;
  UsbOpener open_;
  EventQueue<BackendEvent> events_;

  std::mutex m_;
  std::condition_variable cv_;
  bool stop_ = false;
  std::thread thread_;
  // Shared with set(): the connected device and changes waiting to be sent.
  const Model* model_ = nullptr;
  std::string deviceId_;
  std::vector<std::pair<std::string, Change>> pending_;
};

void Scarlett2Backend::run() {
  std::optional<UsbDevice> dev;
  std::unique_ptr<Client> client;
  DeviceState state;
  std::map<std::string, ParamValue> values;  // last values sent out, per parameter
  std::string id;
  std::string lastProblem;  // logged once per problem, not every retry

  auto problem = [&](std::string text) {
    if (text != lastProblem) log(LogEvent::Level::Warn, text);
    lastProblem = std::move(text);
  };
  auto close = [&](std::string reason) {
    client.reset();
    dev.reset();
    std::vector<std::pair<std::string, Change>> dropped;
    {
      std::lock_guard lock(m_);
      model_ = nullptr;
      dropped.swap(pending_);
    }
    if (!dropped.empty()) log(LogEvent::Level::Warn, "Scarlett: changes not sent, it isn't connected");
    if (!id.empty()) events_.push(DisconnectedEvent{id, std::move(reason)});
    id.clear();
    values.clear();
  };
  // Reads clock, routing and standalone into `state`.
  auto readState = [&]() -> std::expected<void, std::string> {
    auto sync = client->getSync();
    if (!sync) return std::unexpected("clock: " + sync.error());
    auto routing = client->getRouting();
    if (!routing) return std::unexpected("routing: " + routing.error());
    auto standalone = client->getData(dev->model->config.standalone, 1);
    if (!standalone) return std::unexpected("standalone: " + standalone.error());
    state.locked = *sync;
    state.routing = std::move(*routing);
    state.standalone = !standalone->empty() && (*standalone)[0] != 0;
    return {};
  };
  // Sends ValueChangedEvents for what differs from the last values sent out; `force` also
  // for these parameters (to correct a value a surface set optimistically).
  auto publish = [&](const std::vector<std::string>& force) {
    for (auto& [pid, v] : stateValues(*dev->model, state)) {
      auto it = values.find(pid);
      const bool forced = std::ranges::find(force, pid) != force.end();
      if (it != values.end() && it->second == v && !forced) continue;
      values[pid] = v;
      events_.push(ValueChangedEvent{id, pid, v});
    }
  };

  auto lastSlow = std::chrono::steady_clock::time_point{};
  while (true) {
    {
      std::lock_guard lock(m_);
      if (stop_) break;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool slow = now - lastSlow >= 2s;

    if (slow) {
      if (auto h = holder(); !h.empty()) {
        if (client) close(std::format("{} is running; Tormix lets go of the Scarlett until it quits", h));
        problem(std::format("{} is running: the Scarlett is left to it", h));
        lastSlow = now;
        if (!sleepFor(2s)) break;
        continue;
      }
    }

    if (!client) {
      auto opened = open_();
      if (!opened) {
        problem(opened.error());
        lastSlow = now;
        if (!sleepFor(2s)) break;
        continue;
      }
      dev = std::move(*opened);
      client = std::make_unique<Client>(*dev->transport, *dev->model);
      auto ok = client->init();
      if (ok) ok = readState();
      if (!ok) {
        client.reset();
        dev.reset();
        problem("Scarlett: " + ok.error());
        lastSlow = now;
        if (!sleepFor(2s)) break;
        continue;
      }
      id = deviceIdFor(dev->serial);
      auto model = makeDeviceModel(*dev->model, dev->serial, client->firmware(), state);
      for (const auto& [pid, p] : model.params) values[pid] = p.value;
      {
        std::lock_guard lock(m_);
        model_ = dev->model;
        deviceId_ = id;
      }
      lastProblem.clear();
      log(LogEvent::Level::Info, std::format("connected to {} (firmware {})", dev->model->name, client->firmware()));
      events_.push(ConnectedEvent{std::move(model)});
      lastSlow = now;
      continue;
    }

    std::string error;

    // Changes asked for through set(). Routing: on top of a fresh read, so only the asked-for
    // destinations change; afterwards the device is read back and the values confirmed.
    std::vector<std::pair<std::string, Change>> changes;
    {
      std::lock_guard lock(m_);
      changes.swap(pending_);
    }
    if (!changes.empty()) {
      std::vector<std::string> asked;
      std::string writeError;
      if (auto r = client->getRouting(); !r) {
        error = "routing: " + r.error();
      } else {
        auto routing = std::move(*r);
        std::optional<bool> standalone;
        bool routed = false;
        for (const auto& [pid, c] : changes) {
          asked.push_back(pid);
          if (c.route) {
            routing[static_cast<std::size_t>(c.route->first)] = c.route->second;
            routed = true;
          }
          if (c.standalone) standalone = c.standalone;
        }
        client->allowWrites(true);
        if (routed)
          if (auto w = client->setRouting(routing); !w) writeError = w.error();
        if (standalone && writeError.empty())
          if (auto w = client->setStandalone(*standalone); !w) writeError = w.error();
        client->allowWrites(false);
      }
      if (error.empty()) {
        if (auto r = readState(); !r) error = r.error();
        else publish(asked);
      }
      if (!writeError.empty()) log(LogEvent::Level::Error, "Scarlett: change failed: " + writeError);
      lastSlow = now;
    } else if (slow) {
      lastSlow = now;
      if (auto r = readState(); !r) error = r.error();
      else publish({});
    }

    if (error.empty()) {
      if (auto meters = client->getMeters())
        events_.push(MetersEvent{id, meterLevels(*dev->model, state.routing, *meters)});
      else
        error = "levels: " + meters.error();
    }
    if (!error.empty()) {
      // Unplugged, or someone else took it: start over.
      log(LogEvent::Level::Warn, "Scarlett lost: " + error);
      close(error);
      if (!sleepFor(2s)) break;
      continue;
    }
    if (!sleepFor(50ms)) break;
  }
  if (client) close("stopped");
}

}  // namespace

std::unique_ptr<IMixerBackend> createScarlett2Backend(BackendOptions options,
                                                      std::vector<platform::ProcessRule> conflicting, UsbOpener open) {
  return std::make_unique<Scarlett2Backend>(std::move(options), std::move(conflicting), std::move(open));
}

}  // namespace tormix::scarlett2
