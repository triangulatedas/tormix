#include "tormix/mock/mock_backend.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <chrono>
#include <cmath>
#include <format>
#include <mutex>
#include <optional>

#include "tormix/mixer/event_queue.hpp"

namespace tormix::mock {

namespace {

void addParam(DeviceModel& m, std::string id, ParamKind kind, float value, double min = 0, double max = 1,
              std::string units = {}, Curve curve = Curve::Linear) {
  Param p;
  p.info = ParamInfo{.id = id, .nativeId = id, .kind = kind, .min = min, .max = max, .units = std::move(units),
                     .curve = curve, .enumLabels = {}, .enumBlocked = {}, .readOnly = false};
  p.value = value;
  m.params.insert_or_assign(std::move(id), std::move(p));
}

// "mix.X.input.N.rest" / "input.N.rest" -> (prefix, N, rest)
struct InputParam {
  std::string prefix;
  int channel = 0;
  std::string rest;
};
std::optional<InputParam> splitInputParam(std::string_view id) {
  const auto pos = id.find("input.");
  if (pos == std::string_view::npos) return std::nullopt;
  auto tail = id.substr(pos + 6);
  const auto dot = tail.find('.');
  if (dot == std::string_view::npos) return std::nullopt;
  int n = 0;
  if (std::from_chars(tail.data(), tail.data() + dot, n).ec != std::errc{}) return std::nullopt;
  return InputParam{std::string(id.substr(0, pos)), n, std::string(tail.substr(dot + 1))};
}

class MockBackend final : public IMixerBackend {
 public:
  [[nodiscard]] std::string_view name() const override { return "mock"; }

  std::expected<void, Error> start() override {
    std::scoped_lock lock(mutex_);
    if (!started_) {
      started_ = true;
      events_.push(ConnectedEvent{model_});
      pushScenesLocked();
    }
    return {};
  }

  // Scenes kept in memory: a snapshot of every numeric parameter.
  std::expected<void, Error> requestScenes() override {
    std::scoped_lock lock(mutex_);
    pushScenesLocked();
    return {};
  }
  std::expected<void, Error> storeScene(std::string_view name) override {
    std::scoped_lock lock(mutex_);
    auto& snap = scenes_[std::string(name)];
    snap.clear();
    for (const auto& [id, p] : model_.params)
      if (std::holds_alternative<float>(p.value)) snap[id] = p.value;
    events_.push(SceneEvent{model_.info.id, SceneEvent::Kind::Stored, std::string(name)});
    pushScenesLocked();
    return {};
  }
  std::expected<void, Error> recallScene(std::string_view name) override {
    std::scoped_lock lock(mutex_);
    auto it = scenes_.find(std::string(name));
    if (it == scenes_.end()) return std::unexpected(Error{Error::Code::NotFound, "no such scene"});
    for (const auto& [id, v] : it->second) {
      auto* p = model_.find(id);
      if (!p || p->value == v) continue;
      p->value = v;
      events_.push(ValueChangedEvent{model_.info.id, id, v});
    }
    events_.push(SceneEvent{model_.info.id, SceneEvent::Kind::Recalled, std::string(name)});
    return {};
  }
  std::expected<void, Error> deleteScene(std::string_view name) override {
    std::scoped_lock lock(mutex_);
    if (!scenes_.erase(std::string(name))) return std::unexpected(Error{Error::Code::NotFound, "no such scene"});
    events_.push(SceneEvent{model_.info.id, SceneEvent::Kind::Deleted, std::string(name)});
    pushScenesLocked();
    return {};
  }

  void stop() override {
    std::scoped_lock lock(mutex_);
    if (started_) events_.push(DisconnectedEvent{model_.info.id, "stopped"});
    started_ = false;
  }

  std::expected<void, Error> set(std::string_view deviceId, std::string_view paramId, ParamValue value) override {
    std::scoped_lock lock(mutex_);
    if (!deviceId.empty() && deviceId != model_.info.id)
      return std::unexpected(Error{Error::Code::NotFound, std::format("unknown device '{}'", deviceId)});
    auto* p = model_.find(paramId);
    if (!p) return std::unexpected(Error{Error::Code::NotFound, std::format("unknown parameter '{}'", paramId)});
    if (p->info.readOnly) return std::unexpected(Error{Error::Code::InvalidArgument, "parameter is read-only"});
    if (!valueFits(p->info, value)) return std::unexpected(Error{Error::Code::InvalidArgument, "a value of another kind"});
    if (auto* f = std::get_if<float>(&value)) value = std::clamp(*f, 0.0f, 1.0f);
    p->value = value;
    events_.push(ValueChangedEvent{model_.info.id, std::string(paramId), value});

    // Like the Quantum: (un)linking applies to both channels and resets their pans.
    if (auto ip = splitInputParam(paramId); ip && ip->prefix.empty() && ip->rest == "link") {
      const int n = ip->channel;
      const int other = pairNeighbour(n);
      const bool linked = std::get<float>(value) >= 0.5f;
      const int first = std::min(n, other);
      auto put = [&](const std::string& id, float v) {
        if (auto* q = model_.find(id)) {
          q->value = v;
          events_.push(ValueChangedEvent{model_.info.id, id, v});
        }
      };
      put(std::format("input.{}.link", other), linked ? 1.0f : 0.0f);
      put(std::format("mix.main.input.{}.pan", first), linked ? 0.0f : 0.5f);
      put(std::format("mix.main.input.{}.pan", first + 1), linked ? 1.0f : 0.5f);
      model_.refreshStereoPairs();
      return {};
    }

    // Like the Quantum: a linked stereo pair mirrors everything except pan and name.
    if (auto ip = splitInputParam(paramId); ip && ip->rest != "pan" && ip->rest != "name" && ip->rest != "link") {
      const auto& ch = model_.inputs.at(static_cast<std::size_t>(ip->channel - 1));
      if (ch.stereoPartner) {
        const auto partnerId = std::format("{}input.{}.{}", ip->prefix, *ch.stereoPartner, ip->rest);
        if (auto* partner = model_.find(partnerId)) {
          partner->value = value;
          events_.push(ValueChangedEvent{model_.info.id, partnerId, value});
        }
      }
    }
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override {
    events_.drainInto(out);
    std::scoped_lock lock(mutex_);  // set() changes the model from other threads
    if (started_) out.emplace_back(fakeMeters());
  }

 private:
  std::mutex mutex_;
  DeviceModel model_ = makeMockModel();
  bool started_ = false;
  // Moving meter levels so the UI has something to show (In 4 stays silent).
  MetersEvent fakeMeters() const {
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - epoch_).count();
    MetersEvent ev{model_.info.id, {}};
    double sum = 0.0;
    for (const auto& ch : model_.inputs) {
      const double n = ch.number;
      const double env = 0.5 + 0.5 * std::sin(t * (0.7 + 0.13 * n) + n);
      const double level = ch.number == 4 ? 0.0 : 0.02 + 0.5 * env * env * (0.8 + 0.2 * std::sin(t * 23.0 + n));
      sum += level * 0.3;
      ev.levels.push_back({ch.id, static_cast<float>(level)});
    }
    for (const auto& mix : model_.mixes) {
      const double scale = mix.id == "main" ? 1.0 : 0.5;
      ev.levels.push_back({std::format("mix.{}.l", mix.id), static_cast<float>(std::min(1.0, sum * scale))});
      ev.levels.push_back({std::format("mix.{}.r", mix.id), static_cast<float>(std::min(1.0, sum * scale * 0.9))});
    }
    return ev;
  }

  void pushScenesLocked() {
    ScenesEvent ev{model_.info.id, {}};
    for (const auto& [name, snap] : scenes_) ev.scenes.push_back(name);
    events_.push(std::move(ev));
  }

  std::map<std::string, std::map<std::string, ParamValue>> scenes_;
  std::chrono::steady_clock::time_point epoch_ = std::chrono::steady_clock::now();
  EventQueue<BackendEvent> events_;
};

}  // namespace

DeviceModel makeMockModel() {
  DeviceModel m;
  m.info = DeviceInfo{.id = "mock-0", .name = "Mock Mixer 8", .serial = "MOCK0001", .firmware = "1.0", .backend = "mock"};
  m.caps = Capabilities{.preamps = true, .sends = true, .routing = false, .stereoLink = true, .meters = true, .scenes = false};
  m.mixes = {{"main", "Main L/R", "Main L/R"}, {"aux1", "Monitor", "Out 3/4"}, {"aux2", "Out 5/6", "Out 5/6"}};
  constexpr std::array kLabels{"Kick", "Snare", "Bass DI", "Vocal", "Guitar L", "Guitar R", "Keys L", "Keys R"};
  for (int n = 1; n <= 8; ++n) {
    std::optional<int> partner;
    if (n >= 5) partner = (n % 2 == 1) ? n + 1 : n - 1;  // 5/6 and 7/8 are stereo pairs
    m.inputs.push_back(Channel{.number = n, .id = std::format("input.{}", n), .hardwareLabel = std::format("In {}", n),
                               .userLabel = kLabels[static_cast<std::size_t>(n - 1)], .kind = ChannelKind::Analog,
                               .stereoPartner = partner});
    addParam(m, std::format("input.{}.gain", n), ParamKind::Continuous, 0.0f, 0, 75, "gain.0");
    addParam(m, std::format("input.{}.trim", n), ParamKind::Continuous, 0.5f, -12, 12, "gain");
    addParam(m, std::format("input.{}.phantom", n), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("input.{}.pad", n), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("input.{}.link", n), ParamKind::Toggle, partner ? 1.0f : 0.0f);
    {
      // Device-style ARGB colors; In 4 has none. Pairs share a color, as on the Quantum.
      constexpr std::array<std::uint32_t, 8> kColors{0xFFFF2D1E, 0xFFFF8C1E, 0xFFF2D21E, 0, 0xFF3E914C,
                                                     0xFF3E914C, 0xFFCA2AFF, 0xFFCA2AFF};
      Param c;
      c.info = ParamInfo{.id = std::format("input.{}.color", n), .nativeId = std::format("input.{}.color", n),
                         .kind = ParamKind::Color};
      c.value = colorText(kColors[static_cast<std::size_t>(n - 1)]);
      m.params.insert_or_assign(c.info.id, std::move(c));
    }
    for (const auto& mix : m.mixes) {
      addParam(m, std::format("mix.{}.input.{}.level", mix.id, n), ParamKind::Continuous, 0.75f, -96, 10, "gain",
               Curve::Fader);
      if (mix.id == "main") {
        addParam(m, std::format("mix.main.input.{}.mute", n), ParamKind::Toggle, 0.0f);
        addParam(m, std::format("mix.main.input.{}.solo", n), ParamKind::Toggle, 0.0f);
        addParam(m, std::format("mix.main.input.{}.pan", n), ParamKind::Continuous,
                 partner ? (n % 2 == 1 ? 0.0f : 1.0f) : 0.5f);
      }
    }
  }
  for (const auto& mix : m.mixes) {
    addParam(m, std::format("mix.{}.level", mix.id), ParamKind::Continuous, 0.75f, -96, 10, "gain", Curve::Fader);
    addParam(m, std::format("mix.{}.mute", mix.id), ParamKind::Toggle, 0.0f);
  }
  return m;
}

std::unique_ptr<IMixerBackend> createMockBackend(BackendOptions) { return std::make_unique<MockBackend>(); }

}  // namespace tormix::mock
