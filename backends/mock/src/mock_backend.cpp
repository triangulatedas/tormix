#include "oqm/mock/mock_backend.hpp"

#include <algorithm>
#include <format>
#include <mutex>

#include "oqm/mixer/event_queue.hpp"

namespace oqm::mock {

namespace {

void addParam(DeviceModel& m, std::string id, ParamKind kind, float value, double min = 0, double max = 1,
              std::string units = {}, Curve curve = Curve::Linear) {
  Param p;
  p.info = ParamInfo{.id = id, .nativeId = id, .kind = kind, .min = min, .max = max, .units = std::move(units),
                     .curve = curve, .enumLabels = {}, .readOnly = false};
  p.value = value;
  m.params.insert_or_assign(std::move(id), std::move(p));
}

class MockBackend final : public IMixerBackend {
 public:
  [[nodiscard]] std::string_view name() const override { return "mock"; }

  std::expected<void, Error> start() override {
    std::scoped_lock lock(mutex_);
    if (!started_) {
      started_ = true;
      events_.push(ConnectedEvent{model_});
    }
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
    if (auto* f = std::get_if<float>(&value)) value = std::clamp(*f, 0.0f, 1.0f);
    p->value = value;
    events_.push(ValueChangedEvent{model_.info.id, std::string(paramId), std::move(value)});
    return {};
  }

  void poll(std::vector<BackendEvent>& out) override { events_.drainInto(out); }

 private:
  std::mutex mutex_;
  DeviceModel model_ = makeMockModel();
  bool started_ = false;
  EventQueue<BackendEvent> events_;
};

}  // namespace

DeviceModel makeMockModel() {
  DeviceModel m;
  m.info = DeviceInfo{.id = "mock-0", .name = "Mock Mixer 8", .serial = "MOCK0001", .firmware = "1.0", .backend = "mock"};
  m.caps = Capabilities{.preamps = true, .sends = true, .routing = false, .stereoLink = true, .meters = false, .scenes = false};
  m.mixes = {{"main", "Main L/R"}, {"aux1", "Phones 1"}, {"aux2", "Phones 2"}};
  for (int n = 1; n <= 8; ++n) {
    m.inputs.push_back(Channel{.number = n, .id = std::format("input.{}", n), .hardwareLabel = std::format("In {}", n),
                               .userLabel = {}, .kind = ChannelKind::Analog, .stereoPartner = std::nullopt});
    addParam(m, std::format("input.{}.gain", n), ParamKind::Continuous, 0.0f, 0, 75, "gain.0");
    addParam(m, std::format("input.{}.phantom", n), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("input.{}.pad", n), ParamKind::Toggle, 0.0f);
    addParam(m, std::format("input.{}.link", n), ParamKind::Toggle, 0.0f);
    for (const auto& mix : m.mixes) {
      addParam(m, std::format("mix.{}.input.{}.level", mix.id, n), ParamKind::Continuous, 0.75f, -96, 10, "gain",
               Curve::Fader);
      if (mix.id == "main") {
        addParam(m, std::format("mix.main.input.{}.mute", n), ParamKind::Toggle, 0.0f);
        addParam(m, std::format("mix.main.input.{}.solo", n), ParamKind::Toggle, 0.0f);
        addParam(m, std::format("mix.main.input.{}.pan", n), ParamKind::Continuous, 0.5f);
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

}  // namespace oqm::mock
