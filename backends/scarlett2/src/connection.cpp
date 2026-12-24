#include "tormix/scarlett2/connection.hpp"

#include <utility>

#include "tormix/scarlett2/alsa_connection.hpp"

namespace tormix::scarlett2 {

namespace {

class UsbConnection final : public Connection {
 public:
  explicit UsbConnection(UsbDevice device) : device_(std::move(device)), client_(*device_.transport, *device_.model) {}

  std::expected<void, std::string> init() { return client_.init(); }

  [[nodiscard]] const Model& model() const override { return *device_.model; }
  [[nodiscard]] const std::string& serial() const override { return device_.serial; }
  [[nodiscard]] std::uint32_t firmware() const override { return client_.firmware(); }

  std::expected<void, std::string> readState(DeviceState& state) override {
    auto sync = client_.getSync();
    if (!sync) return std::unexpected("clock: " + sync.error());
    auto routing = client_.getRouting();
    if (!routing) return std::unexpected("routing: " + routing.error());
    const auto& c = model().config;
    auto standalone = client_.getData(c.standalone, 1);
    if (!standalone) return std::unexpected("standalone: " + standalone.error());
    // Monitor section and line outputs.
    const auto outs = static_cast<std::uint32_t>(lineOutCount(model()));
    auto dimMute = client_.getData(c.dimMute, 2);
    auto knob = client_.getData(c.masterVolume, 2);
    auto volumes = client_.getData(c.lineOutVolume, outs * 2);
    auto mutes = client_.getData(c.muteSwitch, outs);
    auto follows = client_.getData(c.swHwSwitch, outs);
    for (const auto* r : {&dimMute, &knob, &volumes, &mutes, &follows})
      if (!*r) return std::unexpected("outputs: " + r->error());
    // The mixer.
    std::vector<std::vector<std::uint16_t>> mixes;
    for (int mix = 0; mix < mixCount(model()); ++mix) {
      auto g = client_.getMix(mix);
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
  }

  std::expected<std::vector<int>, std::string> readRouting() override { return client_.getRouting(); }
  std::expected<std::vector<std::uint32_t>, std::string> readMeters() override { return client_.getMeters(); }

  std::expected<void, std::string> apply(const Plan& plan) override {
    if (plan.clockSource) return std::unexpected("the clock is set through the system's audio driver here");
    Writes on(client_);
    for (const auto& [mix, gains] : plan.mixes)
      if (auto w = client_.setMix(mix, gains); !w) return w;
    if (plan.routing)
      if (auto w = client_.setRouting(*plan.routing); !w) return w;
    for (const auto& cfg : plan.configs)
      if (auto w = client_.setConfig(cfg.offset, cfg.size, cfg.value, cfg.activate); !w) return w;
    if (plan.standalone)
      if (auto w = client_.setStandalone(*plan.standalone); !w) return w;
    return {};
  }

  std::expected<void, std::string> save() override {
    Writes on(client_);
    return client_.saveConfig();
  }

 private:
  // Writes are allowed only while one of these lives.
  struct Writes {
    explicit Writes(Client& c) : client(c) { client.allowWrites(true); }
    ~Writes() { client.allowWrites(false); }
    Writes(const Writes&) = delete;
    Writes& operator=(const Writes&) = delete;
    Client& client;
  };

  UsbDevice device_;
  Client client_;
};

}  // namespace

std::expected<std::unique_ptr<Connection>, std::string> connectUsb(UsbDevice device) {
  auto c = std::make_unique<UsbConnection>(std::move(device));
  if (auto ok = c->init(); !ok) return std::unexpected(ok.error());
  return c;
}

std::expected<std::unique_ptr<Connection>, std::string> openConnection() {
#ifdef __linux__
  return openAlsa();
#else
  auto device = openUsb();
  if (!device) return std::unexpected(device.error());
  return connectUsb(std::move(*device));
#endif
}

}  // namespace tormix::scarlett2
