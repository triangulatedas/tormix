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
  Scarlett2Backend(BackendOptions /*options*/, std::vector<platform::ProcessRule> conflicting, UsbOpener open,
                   std::chrono::milliseconds saveDelay)
      : conflicting_(std::move(conflicting)), open_(open ? std::move(open) : UsbOpener(openUsb)), saveDelay_(saveDelay) {}
  ~Scarlett2Backend() override { stop(); }
  Scarlett2Backend(const Scarlett2Backend&) = delete;
  Scarlett2Backend& operator=(const Scarlett2Backend&) = delete;

  [[nodiscard]] std::string_view name() const override { return "scarlett2"; }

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
  bool sleepFor(std::stop_token stop, std::chrono::milliseconds d) {
    std::unique_lock lock(m_);
    cv_.wait_for(lock, stop, d, [&] { return !pending_.empty(); });
    return !stop.stop_requested();
  }

  std::string holder() const {
    if (conflicting_.empty()) return {};
    for (const auto& r : platform::checkRules(conflicting_, platform::listProcesses()))
      if (!r.ok) return r.rule->displayName;
    return {};
  }

  void run(std::stop_token stop);

  std::vector<platform::ProcessRule> conflicting_;
  UsbOpener open_;
  std::chrono::milliseconds saveDelay_;
  EventQueue<BackendEvent> events_;

  std::mutex m_;
  std::condition_variable_any cv_;
  std::jthread thread_;
  // Shared with set(): the connected device and changes waiting to be sent.
  const Model* model_ = nullptr;
  std::string deviceId_;
  std::vector<std::pair<std::string, Change>> pending_;
};

void Scarlett2Backend::run(std::stop_token stop) {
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
    // Monitor section and line outputs.
    const auto& c = dev->model->config;
    const auto outs = static_cast<std::uint32_t>(lineOutCount(*dev->model));
    auto dimMute = client->getData(c.dimMute, 2);
    auto knob = client->getData(c.masterVolume, 2);
    auto volumes = client->getData(c.lineOutVolume, outs * 2);
    auto mutes = client->getData(c.muteSwitch, outs);
    auto follows = client->getData(c.swHwSwitch, outs);
    for (const auto* r : {&dimMute, &knob, &volumes, &mutes, &follows})
      if (!*r) return std::unexpected("outputs: " + r->error());
    // The mixer.
    std::vector<std::vector<std::uint16_t>> mixes;
    for (int mix = 0; mix < mixCount(*dev->model); ++mix) {
      auto g = client->getMix(mix);
      if (!g) return std::unexpected("mixer: " + g.error());
      mixes.push_back(std::move(*g));
    }
    auto s16 = [](const std::vector<std::uint8_t>& b, std::size_t at) {
      return static_cast<int>(static_cast<std::int16_t>(readLe16(b, at)));
    };
    state.locked = *sync;
    state.routing = std::move(*routing);
    state.standalone = !standalone->empty() && (*standalone)[0] != 0;
    state.mute = (*dimMute)[0] != 0;
    state.dim = (*dimMute)[1] != 0;
    state.knobDb = s16(*knob, 0);
    state.lineVolume.clear();
    state.lineMute.clear();
    state.lineKnob.clear();
    for (std::size_t i = 0; i < outs; ++i) {
      state.lineVolume.push_back(s16(*volumes, i * 2));
      state.lineMute.push_back((*mutes)[i] != 0);
      state.lineKnob.push_back((*follows)[i] != 0);
    }
    state.mixes = std::move(mixes);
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
  std::optional<std::chrono::steady_clock::time_point> saveAt;  // settings save due
  while (true) {
    if (stop.stop_requested()) break;
    const auto now = std::chrono::steady_clock::now();
    const bool slow = now - lastSlow >= 2s;

    if (slow) {
      if (auto h = holder(); !h.empty()) {
        if (client) close(std::format("{} is running; Tormix lets go of the Scarlett until it quits", h));
        problem(std::format("{} is running: the Scarlett is left to it", h));
        lastSlow = now;
        if (!sleepFor(stop, 2s)) break;
        continue;
      }
    }

    if (!client) {
      auto opened = open_();
      if (!opened) {
        problem(opened.error());
        lastSlow = now;
        if (!sleepFor(stop, 2s)) break;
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
        if (!sleepFor(stop, 2s)) break;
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

    // Settings changed a while ago: keep them over power-off now.
    if (saveAt && now >= *saveAt) {
      saveAt.reset();
      client->allowWrites(true);
      if (auto w = client->saveConfig(); !w) log(LogEvent::Level::Error, "Scarlett: saving settings failed: " + w.error());
      client->allowWrites(false);
    }

    // Changes asked for through set(): planned on top of a fresh routing (so only the asked-for
    // destinations change), sent, then the device is read back and the values confirmed.
    std::vector<std::pair<std::string, Change>> changes;
    {
      std::lock_guard lock(m_);
      changes.swap(pending_);
    }
    if (!changes.empty()) {
      std::vector<std::string> asked;
      std::vector<Change> batch;
      for (auto& [pid, c] : changes) {
        asked.push_back(pid);
        batch.push_back(c);
      }
      std::string writeError;
      if (auto r = client->getRouting(); !r) {
        error = "routing: " + r.error();
      } else {
        state.routing = std::move(*r);
        const auto plan = planChanges(*dev->model, state, batch);
        for (const auto& e : plan.errors) log(LogEvent::Level::Warn, "Scarlett: " + e);
        client->allowWrites(true);
        auto step = [&](std::expected<void, std::string> w) {
          if (!w && writeError.empty()) writeError = w.error();
        };
        if (plan.routing) step(client->setRouting(*plan.routing));
        for (const auto& [mix, gains] : plan.mixes)
          if (writeError.empty()) step(client->setMix(mix, gains));
        for (const auto& cfg : plan.configs)
          if (writeError.empty()) step(client->setConfig(cfg.offset, cfg.size, cfg.value, cfg.activate));
        if (plan.standalone && writeError.empty()) step(client->setStandalone(*plan.standalone));
        client->allowWrites(false);
        if (plan.save) saveAt = now + saveDelay_;  // like the Linux driver: kept over power-off 2 s after the last change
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
      saveAt.reset();  // a save due was for the device as it was; whatever comes next reads afresh
      close(error);
      if (!sleepFor(stop, 2s)) break;
      continue;
    }
    if (!sleepFor(stop, 50ms)) break;
  }
  if (client && saveAt) {  // quitting within 2 s of a change: it is kept over power-off all the same
    client->allowWrites(true);
    if (auto w = client->saveConfig(); !w) log(LogEvent::Level::Error, "Scarlett: saving settings failed: " + w.error());
    client->allowWrites(false);
  }
  if (client) close("stopped");
}

}  // namespace

std::unique_ptr<IMixerBackend> createScarlett2Backend(BackendOptions options, std::vector<platform::ProcessRule> conflicting,
                                                      UsbOpener open, std::chrono::milliseconds saveDelay) {
  return std::make_unique<Scarlett2Backend>(std::move(options), std::move(conflicting), std::move(open), saveDelay);
}

}  // namespace tormix::scarlett2
