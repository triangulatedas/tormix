#include "device_set.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <iterator>

#include "tormix/backends/registry.hpp"

namespace tormix::desktop {

namespace {

// "route.adat.10" -> 10; 0 when there is no number.
int trailingNumber(std::string_view id) {
  const auto dot = id.find_last_of('.');
  int n = 0;
  if (dot != std::string_view::npos) std::from_chars(id.data() + dot + 1, id.data() + id.size(), n);
  return n;
}

}  // namespace

std::string DeviceSet::sync(std::vector<std::string>& wanted, const std::string& focusHint, const std::filesystem::path& stateDir) {
  std::erase_if(wanted, [](const std::string& id) {
    const auto* d = backends::findBackend(id);
    return !d || !d->create;
  });
  if (wanted.empty()) wanted.emplace_back("quantum");
  const std::string focused = devices_.empty() ? focusHint : devices_[focus_].backend;
  std::string failed;
  std::vector<Device> next;
  for (const auto& id : wanted) {
    auto it = std::ranges::find(devices_, id, &Device::backend);
    if (it != devices_.end()) {
      next.push_back(std::move(*it));
      continue;
    }
    auto options = backends::optionsFor(id, options_);
    // What a plain interface can't store (its names, mix and scenes) Tormix keeps.
    if (!stateDir.empty()) options.stateDir = stateDir;
    Device d{id, std::make_unique<MixerSession>(backends::findBackend(id)->create(std::move(options))), false};
    if (auto r = d.session->start(); !r) failed = std::format("{} failed to start: {}", id, r.error().message);
    next.push_back(std::move(d));
  }
  devices_ = std::move(next);  // sessions no longer wanted stop with their destructor
  auto f = std::ranges::find(devices_, focused, &Device::backend);
  focus_ = f == devices_.end() ? 0 : static_cast<std::size_t>(f - devices_.begin());
  return failed;
}

void DeviceSet::update(const std::function<void(const DeviceModel&)>& firstModel) {
  for (auto& d : devices_) {
    d.session->update();
    if (const auto& m = d.session->model()) {
      d.wasConnected = true;
      if (prepared_.insert(m->info.id).second) firstModel(*m);
    }
  }
}

bool DeviceSet::setFocus(std::size_t i) {
  if (i >= devices_.size() || i == focus_) return false;
  focus_ = i;
  return true;
}

std::optional<std::size_t> DeviceSet::takeFocusRequest() {
  const auto req = std::exchange(focusRequest_, std::nullopt);
  if (!req || devices_.empty()) return std::nullopt;
  return *req == kNextDevice ? (focus_ + 1) % devices_.size() : *req;
}

std::size_t DeviceSet::controllerDevice() {
  auto hasMixer = [&](std::size_t i) {
    const auto& m = devices_[i].session->model();
    return m && !m->mixes.empty();
  };
  if (devices_.empty()) return 0;
  auto take = [&](std::size_t i) {
    controlled_ = devices_[i].backend;
    return i;
  };
  if (hasMixer(focus_)) return take(focus_);
  const auto last = indexOf(controlled_);
  if (last && hasMixer(*last)) return *last;
  for (std::size_t i = 0; i < devices_.size(); ++i)
    if (hasMixer(i)) return take(i);
  // None has a mixer right now (e.g. the mixer is reconnecting): keep the last one.
  return last.value_or(focus_);
}

std::optional<std::size_t> DeviceSet::indexOf(std::string_view backend) const {
  auto it = std::ranges::find(devices_, backend, &Device::backend);
  return it == devices_.end() ? std::nullopt : std::optional<std::size_t>(static_cast<std::size_t>(it - devices_.begin()));
}

const MixerSession* DeviceSet::sessionFor(std::string_view backend) const {
  const auto i = indexOf(backend);
  return i ? devices_[*i].session.get() : nullptr;
}

MixerSession* DeviceSet::sessionFor(std::string_view backend) {
  const auto i = indexOf(backend);
  return i ? devices_[*i].session.get() : nullptr;
}

MixerSession* DeviceSet::sessionWhere(const std::function<bool(const DeviceModel&)>& match) {
  for (auto& d : devices_)
    if (d.session && d.session->model() && match(*d.session->model())) return d.session.get();
  return nullptr;
}

MixerSession* DeviceSet::sessionOf(const std::string& modelId) {
  return sessionWhere([&](const DeviceModel& m) { return m.info.id == modelId; });
}

MixerSession* DeviceSet::sceneSession() {
  return sessionWhere([](const DeviceModel& m) { return m.caps.scenes; });
}

std::string DeviceSet::nameOf(const Device& d) {
  if (const auto& m = d.session->model()) return m->info.name;
  // A plain interface not (or no longer) there: its own name, not the backend's "Audio".
  if (backends::kindOf(d.backend) == "system") return backends::optionsFor(d.backend, {}).device;
  const auto* desc = backends::findBackend(d.backend);
  return desc && !desc->shortName.empty() ? desc->shortName : d.backend;
}

AudioTarget DeviceSet::audioTarget() const {
  // Software instruments play into the audio interface whose mixer Tormix shows: its USB
  // playback channels, in pairs, named like their strips. A pair the interface doesn't mix
  // (the Quantum in Analog + ADAT mode mixes only USB 1-4) is offered but marked.
  AudioTarget t;
  for (const auto& d : devices_) {
    const auto& m = d.session->model();
    if (!m || d.backend != "quantum") continue;
    t.device = m->info.name;
    std::vector<const Channel*> usb;
    for (const auto& c : m->inputs)
      if (c.kind == ChannelKind::Playback) usb.push_back(&c);
    std::ranges::sort(usb, {}, &Channel::number);
    const auto* mode = m->find("device.mixerMode");
    const std::string modeText = mode ? formatValue(*mode) : std::string{};
    auto disabled = [&](const Channel* c) {
      const auto* p = m->find(c->id + ".x.disabled");
      const auto* v = p ? std::get_if<float>(&p->value) : nullptr;
      return v && *v > 0.5f;
    };
    for (std::size_t i = 0; i + 1 < usb.size(); i += 2) {
      AudioPair pair;
      pair.first = static_cast<int>(i);
      std::string name = usb[i]->userLabel;
      for (const char* tail : {" L", " l", " 1"})
        if (name.ends_with(tail)) name.resize(name.size() - 2);
      pair.name = name;
      pair.usable = !disabled(usb[i]) && !disabled(usb[i + 1]);
      if (!pair.usable)
        pair.why = modeText.empty() ? std::string("The interface's mixer has these channels switched off")
                                    : std::format("Not mixed in the Quantum's \"{}\" mode (only USB 1-4 are)", modeText);
      t.pairs.push_back(std::move(pair));
    }
    break;
  }
  if (!t.device.empty()) return t;
  // Else a plain interface with Tormix's software mixer: the shown one, else the first.
  const Device* plain = nullptr;
  for (std::size_t i = 0; i < devices_.size(); ++i) {
    const auto& d = devices_[i];
    if (backends::kindOf(d.backend) != "system" || !d.session->model()) continue;
    if (!plain || i == focus_) plain = &d;
  }
  if (!plain) return t;
  const auto& m = *plain->session->model();
  t.device = backends::optionsFor(plain->backend, {}).device;
  std::vector<const Channel*> play;
  for (const auto& c : m.inputs)
    if (c.kind == ChannelKind::Playback) play.push_back(&c);
  for (std::size_t i = 0; i + 1 < play.size(); i += 2) {
    AudioPair pair;
    pair.first = static_cast<int>(i);
    pair.name = play[i]->userLabel.empty() ? std::format("Play {}/{}", i + 1, i + 2) : play[i]->userLabel;
    t.pairs.push_back(std::move(pair));
  }
  return t;
}

std::vector<std::string> DeviceSet::problems(const surface::LayoutStore& layouts) const {
  std::vector<std::string> out;
  for (const auto& d : devices_) {
    const auto& m = d.session->model();
    if (!m) {
      if (d.wasConnected) out.push_back(std::format("{} not found", nameOf(d)));
      continue;
    }
    auto low = [&](const char* id) {
      const auto* p = m->find(id);
      const auto* v = p ? std::get_if<float>(&p->value) : nullptr;
      return v && *v < 0.5f;
    };
    if (low("device.clock.locked"))
      out.push_back(std::format("{}: clock not locked", m->info.name));
    // Linux: the interface turned down in the system's sound settings.
    if (const auto* p = m->find("device.systemVolume"))
      if (const auto* t = std::get_if<std::string>(&p->value); t && !t->empty()) out.push_back(std::format("{}: {}", m->info.name, *t));
    // A software mixer whose inputs are too slow to hear (docs/INTERFACES.md, "Latency").
    if (low("device.inputsHeard") && d.session->getFloat("device.mixInTormix").value_or(0.0f) >= 0.5f) {
      const auto* lat = m->find("device.latency");
      const auto* latText = lat ? std::get_if<std::string>(&lat->value) : nullptr;
      out.push_back(std::format("{}: inputs not heard, input to output takes {} (Settings > Audio: latency limit)", m->info.name,
                                latText ? *latText : std::string("too long")));
    }
  }
  // A linked output with nothing routed to it cuts the receiving channel off.
  for (const auto& l : layouts.links) {
    const auto* src = sessionFor(l.from);
    if (!src || !src->model() || !sessionFor(l.to)) continue;
    for (int k = 1; k <= l.count; ++k) {
      const auto* p = src->param(l.fromPrefix + std::to_string(k));
      if (p && enumIndex(*p) == 0)
        out.push_back(std::format("{}: {} gets nothing", src->model()->info.name, p->info.label.empty() ? p->info.id : p->info.label));
    }
  }
  return out;
}

std::optional<DeviceSet::LinkedSource> DeviceSet::linkedSource(const surface::LayoutStore& layouts, const Channel& ch) const {
  const auto& model = session().model();
  if (!model) return std::nullopt;
  const auto& ins = model->inputs;
  for (const auto& l : layouts.links) {
    if (l.to != devices_[focus_].backend) continue;
    const auto first = std::ranges::find(ins, l.toFirst, &Channel::hardwareLabel);
    const auto self = std::ranges::find(ins, ch.number, &Channel::number);
    if (first == ins.end() || self == ins.end()) continue;
    const auto k = self - first;
    if (k < 0 || k >= l.count) continue;
    if (const auto* g = layouts.gearFor(l.from))  // gear Tormix can't read: just where it comes from
      return LinkedSource{nullptr, std::format("{} {}", l.fromPrefix, k + 1), g->name};
    const auto* src = sessionFor(l.from);
    if (!src || !src->model()) continue;
    return LinkedSource{src, l.fromPrefix + std::to_string(k + 1), src->model()->info.name};
  }
  return std::nullopt;
}

std::optional<DeviceSet::Arrival> DeviceSet::linkArrival(surface::LayoutStore& layouts, const std::string& id) const {
  const std::string& self = devices_[focus_].backend;
  for (const auto& l : layouts.links) {
    if (l.from != self || !id.starts_with(l.fromPrefix)) continue;
    const int k = trailingNumber(id);
    if (k < 1 || k > l.count) continue;
    const auto* dst = sessionFor(l.to);
    if (!dst || !dst->model()) return std::nullopt;
    const auto& ins = dst->model()->inputs;
    const auto first = std::ranges::find(ins, l.toFirst, &Channel::hardwareLabel);
    if (first == ins.end() || std::distance(first, ins.end()) < k) return std::nullopt;
    const Channel& ch = *(first + (k - 1));
    const auto* desc = backends::findBackend(l.to);
    return Arrival{desc && !desc->shortName.empty() ? desc->shortName : l.to,
                   layouts.forDevice(dst->model()->info.id).labelFor(ch), ch.hardwareLabel};
  }
  return std::nullopt;
}

}  // namespace tormix::desktop
