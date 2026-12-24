#include "tormix/scarlett2/alsa_connection.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <utility>

namespace tormix::scarlett2 {

namespace {

constexpr std::string_view kMute = "Mute Playback Switch";
constexpr std::string_view kDim = "Dim Playback Switch";
constexpr std::string_view kKnob = "Master HW Playback Volume";
constexpr std::string_view kStandalone = "Standalone Switch";
constexpr std::string_view kSync = "Sync Status";
constexpr std::string_view kFirmware = "Firmware Version";
constexpr std::string_view kMeters = "Level Meter";

// The driver's name for the choice of what feeds a destination.
std::string destinationControl(Port p) {
  switch (p.type) {
    case PortType::Analogue: return std::format("Analogue Output {:02d} Playback Enum", p.index + 1);
    case PortType::Spdif: return std::format("S/PDIF Output {} Playback Enum", p.index + 1);
    case PortType::Adat: return std::format("ADAT Output {} Playback Enum", p.index + 1);
    case PortType::Mix: return std::format("Mixer Input {:02d} Capture Enum", p.index + 1);
    case PortType::Pcm: return std::format("PCM {:02d} Capture Enum", p.index + 1);
    case PortType::None: break;
  }
  return {};
}

// The driver's name for a source ("Off", "Analogue 1", "Mix A", "PCM 3").
std::string sourceItem(Port p) {
  switch (p.type) {
    case PortType::None: return "Off";
    case PortType::Analogue: return std::format("Analogue {}", p.index + 1);
    case PortType::Spdif: return std::format("S/PDIF {}", p.index + 1);
    case PortType::Adat: return std::format("ADAT {}", p.index + 1);
    case PortType::Mix: return std::format("Mix {}", static_cast<char>('A' + p.index));
    case PortType::Pcm: return std::format("PCM {}", p.index + 1);
  }
  return {};
}

std::string mixControl(int mix, int input) {
  return std::format("Mix {} Input {:02d} Playback Volume", static_cast<char>('A' + mix), input + 1);
}
std::string lineMuteControl(int line) { return std::format("Line {:02d} Mute Playback Switch", line + 1); }
std::string lineKnobControl(int line) { return std::format("Line Out {:02d} Volume Control Playback Enum", line + 1); }

class AlsaConnection final : public Connection {
 public:
  AlsaConnection(std::unique_ptr<mixer::AlsaControls> controls, const Model& model, std::string serial)
      : controls_(std::move(controls)), model_(model), serial_(std::move(serial)) {}

  // Finds every control this model needs; the error names the first one missing.
  std::expected<void, std::string> init() {
    const auto names = controls_->names();
    auto has = [&](std::string_view n) { return std::ranges::find(names, n) != names.end(); };
    std::vector<std::string> needed = {std::string(kMute), std::string(kDim), std::string(kKnob), std::string(kStandalone),
                                       std::string(kSync), std::string(kMeters)};
    for (int d = 0; d < destinationCount(model_); ++d)
      if (const auto p = destinationAt(model_, d)) needed.push_back(destinationControl(*p));
    for (int mix = 0; mix < mixCount(model_); ++mix)
      for (int in = 0; in < mixInputCount(model_); ++in) needed.push_back(mixControl(mix, in));
    for (int line = 0; line < lineOutCount(model_); ++line) {
      needed.push_back(lineMuteControl(line));
      needed.push_back(lineKnobControl(line));
      // "Line 01 (Monitor L) Playback Volume", "Line 03 Playback Volume": named after the output.
      const auto prefix = std::format("Line {:02d} ", line + 1);
      const auto it = std::ranges::find_if(names, [&](const std::string& n) {
        return n.starts_with(prefix) && n.ends_with(" Playback Volume");
      });
      if (it == names.end()) return std::unexpected(std::format("the driver has no volume for line {}", line + 1));
      lineVolume_.push_back(*it);
    }
    for (const auto& n : needed)
      if (!has(n))
        return std::unexpected(std::format("the kernel's Scarlett driver offers no \"{}\" (older kernels turn its "
                                           "controls on with the snd-usb-audio option device_setup=1)",
                                           n));
    if (auto fw = controls_->read(kFirmware); fw && !fw->empty()) firmware_ = static_cast<std::uint32_t>(fw->front());
    // The clock: the USB audio clock selector, named by the device ("Clock Source Clock Source"
    // on the 18i20). Not every model has one.
    if (const auto it = std::ranges::find_if(names, [](const std::string& n) { return n.contains("Clock Source"); });
        it != names.end() && !controls_->items(*it).empty())
      clockControl_ = *it;
    // The sources by the driver's names: every routing choice lists the same.
    for (int s = 0; s < sourceCount(model_); ++s)
      if (const auto p = sourceAt(model_, s)) sourceByItem_[sourceItem(*p)] = s;
    return {};
  }

  [[nodiscard]] const Model& model() const override { return model_; }
  [[nodiscard]] const std::string& serial() const override { return serial_; }
  [[nodiscard]] std::uint32_t firmware() const override { return firmware_; }

  std::expected<void, std::string> readState(DeviceState& state) override {
    auto sync = choice(kSync);
    if (!sync) return std::unexpected("clock: " + sync.error());
    auto routing = readRouting();
    if (!routing) return std::unexpected("routing: " + routing.error());
    auto standalone = value(kStandalone);
    if (!standalone) return std::unexpected("standalone: " + standalone.error());
    auto mute = value(kMute);
    auto dim = value(kDim);
    auto knob = db(kKnob);
    for (const auto* r : {&mute, &dim})
      if (!*r) return std::unexpected("outputs: " + r->error());
    if (!knob) return std::unexpected("outputs: " + knob.error());
    DeviceState s;
    for (int line = 0; line < lineOutCount(model_); ++line) {
      auto volume = db(lineVolume_[static_cast<std::size_t>(line)]);
      auto lineMute = value(lineMuteControl(line));
      auto follows = choice(lineKnobControl(line));
      if (!volume) return std::unexpected("outputs: " + volume.error());
      if (!lineMute) return std::unexpected("outputs: " + lineMute.error());
      if (!follows) return std::unexpected("outputs: " + follows.error());
      s.lineVolume.push_back(lineDb(*volume));
      s.lineMute.push_back(*lineMute != 0);
      s.lineKnob.push_back(*follows == "HW");
    }
    for (int mix = 0; mix < mixCount(model_); ++mix) {
      std::vector<std::uint16_t> gains;
      for (int in = 0; in < mixInputCount(model_); ++in) {
        auto g = db(mixControl(mix, in));
        if (!g) return std::unexpected("mixer: " + g.error());
        gains.push_back(*g <= kMixMinDb ? std::uint16_t{0} : mixDbToValue(*g));
      }
      s.mixes.push_back(std::move(gains));
    }
    s.locked = *sync == "Locked";
    s.routing = std::move(*routing);
    s.standalone = *standalone != 0;
    s.mute = *mute != 0;
    s.dim = *dim != 0;
    s.knobDb = lineDb(*knob);
    if (!clockControl_.empty()) {
      auto clock = value(clockControl_);
      if (!clock) return std::unexpected("clock: " + clock.error());
      s.clockSources = controls_->items(clockControl_);
      s.clockSource = *clock >= 0 && static_cast<std::size_t>(*clock) < s.clockSources.size() ? static_cast<int>(*clock) : -1;
    }
    state = std::move(s);
    return {};
  }

  std::expected<std::vector<int>, std::string> readRouting() override {
    std::vector<int> routing;
    for (int d = 0; d < destinationCount(model_); ++d) {
      const auto p = destinationAt(model_, d);
      if (!p) return std::unexpected(std::format("no destination {}", d));
      auto item = choice(destinationControl(*p));
      if (!item) return std::unexpected(item.error());
      const auto it = sourceByItem_.find(*item);
      routing.push_back(it == sourceByItem_.end() ? -1 : it->second);
    }
    return routing;
  }

  // The driver gives one level per destination, in destination order; the device's meter
  // order is what meterDestination maps.
  std::expected<std::vector<std::uint32_t>, std::string> readMeters() override {
    auto levels = controls_->read(kMeters);
    if (!levels) return std::unexpected(levels.error());
    std::vector<std::uint32_t> meters;
    for (int i = 0;; ++i) {
      const int d = meterDestination(model_, i);
      if (d < 0) break;
      const auto at = static_cast<std::size_t>(d);
      meters.push_back(at < levels->size() ? static_cast<std::uint32_t>(std::max(0L, (*levels)[at])) : 0u);
    }
    return meters;
  }

  std::expected<void, std::string> apply(const Plan& plan) override {
    for (const auto& [mix, gains] : plan.mixes)
      for (std::size_t in = 0; in < gains.size(); ++in) {
        const auto name = mixControl(mix, static_cast<int>(in));
        const double target = gains[in] == 0 ? kMixMinDb : std::max(kMixMinDb, mixValueToDb(gains[in]));
        if (auto w = writeDb(name, target); !w) return w;
      }
    if (plan.routing) {
      auto now = readRouting();
      if (!now) return std::unexpected(now.error());
      for (int d = 0; d < destinationCount(model_) && static_cast<std::size_t>(d) < plan.routing->size(); ++d) {
        const int source = (*plan.routing)[static_cast<std::size_t>(d)];
        if (static_cast<std::size_t>(d) < now->size() && (*now)[static_cast<std::size_t>(d)] == source) continue;
        const auto dest = destinationAt(model_, d);
        const auto src = sourceAt(model_, source);
        if (!dest || !src) return std::unexpected(std::format("routing: no source {} for destination {}", source, d));
        if (auto w = choose(destinationControl(*dest), sourceItem(*src)); !w) return w;
      }
    }
    // Which lines follow the knob once the plan's switches are made: the driver makes such a
    // line's volume and mute the knob's itself, and doesn't take them.
    std::vector<bool> follows;
    for (int line = 0; line < lineOutCount(model_); ++line) {
      auto f = choice(lineKnobControl(line));
      if (!f) return std::unexpected(f.error());
      follows.push_back(*f == "HW");
    }
    const auto& c = model_.config;
    const auto lines = static_cast<std::uint32_t>(lineOutCount(model_));
    for (const auto& cfg : plan.configs)
      if (cfg.offset >= c.swHwSwitch && cfg.offset < c.swHwSwitch + lines) {
        const auto line = cfg.offset - c.swHwSwitch;
        if (auto w = choose(lineKnobControl(static_cast<int>(line)), cfg.value ? "HW" : "SW"); !w) return w;
        follows[line] = cfg.value != 0;
      }
    for (const auto& cfg : plan.configs) {
      if (cfg.offset >= c.swHwSwitch && cfg.offset < c.swHwSwitch + lines) continue;
      std::expected<void, std::string> w;
      if (cfg.offset == c.dimMute) {
        w = controls_->write(kMute, cfg.value ? 1 : 0);
      } else if (cfg.offset == c.dimMute + 1) {
        w = controls_->write(kDim, cfg.value ? 1 : 0);
      } else if (cfg.offset >= c.lineOutVolume && cfg.offset < c.lineOutVolume + lines * 2) {
        const auto line = (cfg.offset - c.lineOutVolume) / 2;
        if (follows[line]) continue;
        const int dbValue = static_cast<std::int16_t>(static_cast<std::uint16_t>(cfg.value));
        w = writeDb(lineVolume_[line], dbValue);
      } else if (cfg.offset >= c.muteSwitch && cfg.offset < c.muteSwitch + lines) {
        const auto line = cfg.offset - c.muteSwitch;
        if (follows[line]) continue;
        w = controls_->write(lineMuteControl(static_cast<int>(line)), cfg.value ? 1 : 0);
      } else {
        w = std::unexpected(std::format("no control for setting 0x{:x}", cfg.offset));
      }
      if (!w) return w;
    }
    if (plan.standalone)
      if (auto w = controls_->write(kStandalone, *plan.standalone ? 1 : 0); !w) return w;
    if (plan.clockSource) {
      if (clockControl_.empty()) return std::unexpected("the driver offers no clock source for this Scarlett");
      if (auto w = controls_->write(clockControl_, *plan.clockSource); !w) return w;
    }
    return {};
  }

  // The driver saves the settings itself, a while after the last change.
  std::expected<void, std::string> save() override { return {}; }

 private:
  std::expected<long, std::string> value(std::string_view name) {
    auto v = controls_->read(name);
    if (!v) return std::unexpected(v.error());
    if (v->empty()) return std::unexpected(std::format("\"{}\" has no value", name));
    return v->front();
  }
  // A choice's item, by name.
  std::expected<std::string, std::string> choice(std::string_view name) {
    auto v = value(name);
    if (!v) return std::unexpected(v.error());
    const auto items = controls_->items(name);
    if (*v < 0 || static_cast<std::size_t>(*v) >= items.size())
      return std::unexpected(std::format("\"{}\" has no item {}", name, *v));
    return items[static_cast<std::size_t>(*v)];
  }
  std::expected<void, std::string> choose(std::string_view name, std::string_view item) {
    const auto items = controls_->items(name);
    const auto it = std::ranges::find(items, item);
    if (it == items.end()) return std::unexpected(std::format("\"{}\" has no choice \"{}\"", name, item));
    return controls_->write(name, static_cast<long>(it - items.begin()));
  }
  std::expected<double, std::string> db(std::string_view name) {
    auto v = value(name);
    if (!v) return std::unexpected(v.error());
    const auto d = controls_->toDb(name, *v);
    if (!d) return std::unexpected(std::format("\"{}\" has no dB information", name));
    return *d;
  }
  std::expected<void, std::string> writeDb(std::string_view name, double dbValue) {
    const auto v = controls_->fromDb(name, dbValue);
    if (!v) return std::unexpected(std::format("\"{}\" has no dB information", name));
    return controls_->write(name, *v);
  }
  static int lineDb(double dbValue) {
    return std::clamp(static_cast<int>(std::lround(dbValue)), kLineOutMinDb, 0);
  }

  std::unique_ptr<mixer::AlsaControls> controls_;
  const Model& model_;
  std::string serial_;
  std::uint32_t firmware_ = 0;
  std::vector<std::string> lineVolume_;  // per line out
  std::string clockControl_;             // "" = none
  std::map<std::string, int, std::less<>> sourceByItem_;
};

}  // namespace

std::expected<std::unique_ptr<Connection>, std::string> connectAlsa(std::unique_ptr<mixer::AlsaControls> controls,
                                                                    const Model& model, std::string serial) {
  auto c = std::make_unique<AlsaConnection>(std::move(controls), model, std::move(serial));
  if (auto ok = c->init(); !ok) return std::unexpected(ok.error());
  return c;
}

}  // namespace tormix::scarlett2
