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
#include <vector>

#include "tormix/mixer/event_queue.hpp"
#include "tormix/mixer/soft_model.hpp"
#include "tormix/scarlett2/connection.hpp"
#include "tormix/scarlett2/device_model.hpp"

namespace tormix::scarlett2 {

namespace {

using namespace std::chrono_literals;

// An output pair's own level, noted when it was sent to the monitor knob from here.
struct OwnLevel {
  int db = 0;
  bool mute = false;
};

// The changes to send for `asked`: a pair sent to the knob takes the knob's level (as the Linux
// driver does) and keeps it when it comes back, so its own level and mute are noted in `own` on
// the way there and put back on the way back, right after its switch. Known only for switches
// made here, while connected. `notes`: what was put back, to log.
std::vector<Change> withOwnLevels(const Model& model, const DeviceState& state, const std::vector<Change>& asked,
                                  std::map<int, OwnLevel>& own, std::vector<std::string>& notes) {
  std::vector<Change> batch;
  auto onKnob = state.lineKnob;  // as this batch's own switches leave it (on and off in one batch)
  for (const auto& c : asked) {
    batch.push_back(c);
    if (!c.output || c.output->what != Change::Output::What::Knob) continue;
    const int pair = c.output->pair;
    const auto line = static_cast<std::size_t>(pair - 1) * 2;
    if (line + 1 >= onKnob.size() || line >= state.lineVolume.size() || line >= state.lineMute.size()) continue;
    if (c.output->on && !onKnob[line]) {
      own[pair] = {state.lineVolume[line], state.lineMute[line]};
    } else if (!c.output->on && onKnob[line]) {
      if (const auto it = own.find(pair); it != own.end()) {
        const OwnLevel level = it->second;
        own.erase(it);
        Change volume, mute;
        volume.output = Change::Output{.pair = pair, .what = Change::Output::What::Volume, .db = level.db};
        mute.output = Change::Output{.pair = pair, .what = Change::Output::What::Mute, .on = level.mute};
        batch.push_back(volume);
        batch.push_back(mute);
        notes.push_back(std::format("{} off the knob, back to its own {} dB{}", outputPairName(model, pair), level.db,
                                    level.mute ? ", muted" : ""));
      }
    }
    onKnob[line] = onKnob[line + 1] = c.output->on;
  }
  return batch;
}

class Scarlett2Backend final : public IMixerBackend {
 public:
  Scarlett2Backend(BackendOptions /*options*/, std::vector<platform::ProcessRule> conflicting, ConnectionOpener open,
                   std::chrono::milliseconds saveDelay)
      : conflicting_(std::move(conflicting)), open_(std::move(open)), saveDelay_(saveDelay) {}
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
    if (!model_) return std::unexpected(Error{Error::Code::NotConnected, "the Scarlett isn't connected"});
    auto checked = checkSet(known_, deviceId, paramId, std::move(value));
    if (!checked) return std::unexpected(checked.error());
    auto change = changeFor(*model_, paramId, *checked);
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
  ConnectionOpener open_;
  std::chrono::milliseconds saveDelay_;
  EventQueue<BackendEvent> events_;

  std::mutex m_;
  std::condition_variable_any cv_;
  std::jthread thread_;
  // Shared with set(): the connected device and changes waiting to be sent.
  const Model* model_ = nullptr;
  DeviceModel known_;  // its parameters, for set(); not their values
  std::vector<std::pair<std::string, Change>> pending_;
};

void Scarlett2Backend::run(std::stop_token stop) {
  std::unique_ptr<Connection> dev;
  DeviceState state;
  std::map<std::string, ParamValue> values;  // last values sent out, per parameter
  std::string id;
  std::string lastProblem;  // logged once per problem, not every retry

  auto problem = [&](std::string text) {
    if (text != lastProblem) log(LogEvent::Level::Warn, text);
    lastProblem = std::move(text);
  };
  auto lastSlow = std::chrono::steady_clock::time_point{};
  std::optional<std::chrono::steady_clock::time_point> saveAt;  // settings save due
  std::map<int, OwnLevel> ownLevel;  // output pairs sent to the knob from here: their own level then
  auto close = [&](std::string reason) {
    // Both are about the device as it was; whatever comes next reads afresh.
    saveAt.reset();
    ownLevel.clear();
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
  // Sends ValueChangedEvents for what differs from the last values sent out; `force` also
  // for these parameters (to correct a value a surface set optimistically).
  auto publish = [&](const std::vector<std::string>& force) {
    for (auto& [pid, v] : stateValues(dev->model(), state)) {
      auto it = values.find(pid);
      const bool forced = std::ranges::find(force, pid) != force.end();
      if (it != values.end() && it->second == v && !forced) continue;
      values[pid] = v;
      events_.push(ValueChangedEvent{id, pid, v});
    }
  };
  auto save = [&] {
    if (auto w = dev->save(); !w) log(LogEvent::Level::Error, "Scarlett: saving settings failed: " + w.error());
  };

  while (true) {
    if (stop.stop_requested()) break;
    const auto now = std::chrono::steady_clock::now();
    const bool slow = now - lastSlow >= 2s;

    if (slow) {
      if (auto h = holder(); !h.empty()) {
        if (dev && saveAt) save();  // a change made just before is kept over power-off all the same
        if (dev) close(std::format("{} is running; Tormix lets go of the Scarlett until it quits", h));
        problem(std::format("{} is running: the Scarlett is left to it", h));
        lastSlow = now;
        if (!sleepFor(stop, 2s)) break;
        continue;
      }
    }

    if (!dev) {
      auto opened = open_();
      if (opened) {
        dev = std::move(*opened);
        if (auto ok = dev->readState(state); !ok) {
          dev.reset();
          opened = std::unexpected(ok.error());
        }
      }
      if (!opened) {
        problem("Scarlett: " + opened.error());
        lastSlow = now;
        if (!sleepFor(stop, 2s)) break;
        continue;
      }
      id = deviceIdFor(dev->serial());
      auto model = makeDeviceModel(dev->model(), dev->serial(), dev->firmware(), state);
      for (const auto& [pid, p] : model.params) values[pid] = p.value;
      {
        std::lock_guard lock(m_);
        model_ = &dev->model();
        known_ = model;
      }
      lastProblem.clear();
      log(LogEvent::Level::Info, std::format("connected to {} (firmware {})", dev->model().name, dev->firmware()));
      events_.push(ConnectedEvent{std::move(model)});
      lastSlow = now;
      continue;
    }

    std::string error;

    // Settings changed a while ago: keep them over power-off now.
    if (saveAt && now >= *saveAt) {
      saveAt.reset();
      save();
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
      std::vector<Change> askedChanges;
      for (auto& [pid, c] : changes) {
        asked.push_back(pid);
        askedChanges.push_back(c);
      }
      std::vector<std::string> notes;
      const auto batch = withOwnLevels(dev->model(), state, askedChanges, ownLevel, notes);
      for (const auto& n : notes) log(LogEvent::Level::Info, "Scarlett: " + n);
      std::string writeError;
      if (auto r = dev->readRouting(); !r) {
        error = "routing: " + r.error();
      } else {
        state.routing = std::move(*r);
        const auto plan = planChanges(dev->model(), state, batch);
        for (const auto& e : plan.errors) log(LogEvent::Level::Warn, "Scarlett: " + e);
        if (auto w = dev->apply(plan); !w) writeError = w.error();
        if (plan.save) saveAt = now + saveDelay_;  // like the Linux driver: kept over power-off 2 s after the last change
      }
      if (error.empty()) {
        if (auto r = dev->readState(state); !r) error = r.error();
        else publish(asked);
      }
      if (!writeError.empty()) log(LogEvent::Level::Error, "Scarlett: change failed: " + writeError);
      lastSlow = now;
    } else if (slow) {
      lastSlow = now;
      if (auto r = dev->readState(state); !r) error = r.error();
      else publish({});
    }

    if (error.empty()) {
      if (auto meters = dev->readMeters())
        events_.push(MetersEvent{id, meterLevels(dev->model(), state.routing, *meters)});
      else
        error = "levels: " + meters.error();
    }
    if (!error.empty()) {
      // Unplugged, or someone else took it: start over.
      log(LogEvent::Level::Warn, "Scarlett lost: " + error);
      close(error);
      if (!sleepFor(stop, 2s)) break;
      continue;
    }
    if (!sleepFor(stop, 50ms)) break;
  }
  if (dev && saveAt) save();  // quitting within 2 s of a change: it is kept over power-off all the same
  if (dev) close("stopped");
}

}  // namespace

std::unique_ptr<IMixerBackend> createScarlett2Backend(BackendOptions options, std::vector<platform::ProcessRule> conflicting,
                                                      UsbOpener open, std::chrono::milliseconds saveDelay) {
  ConnectionOpener connect = openConnection;
  if (open)
    connect = [open = std::move(open)]() -> std::expected<std::unique_ptr<Connection>, std::string> {
      auto device = open();
      if (!device) return std::unexpected(device.error());
      return connectUsb(std::move(*device));
    };
  return createScarlett2Backend(std::move(options), std::move(conflicting), std::move(connect), saveDelay);
}

std::unique_ptr<IMixerBackend> createScarlett2Backend(BackendOptions options, std::vector<platform::ProcessRule> conflicting,
                                                      ConnectionOpener open, std::chrono::milliseconds saveDelay) {
  return std::make_unique<Scarlett2Backend>(std::move(options), std::move(conflicting), std::move(open), saveDelay);
}

}  // namespace tormix::scarlett2
