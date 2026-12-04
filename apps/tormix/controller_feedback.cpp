#include "controller_feedback.hpp"

#include <algorithm>
#include <format>
#include <set>

namespace tormix::desktop {

namespace {

// The output that goes with an input of the same name (a controller's port pair).
std::optional<midi::PortRef> outputFor(const std::vector<midi::PortInfo>& outs, const midi::PortRef& in) {
  for (const auto& o : outs)
    if (o.ref.name == in.name) return o.ref;
  return std::nullopt;
}

}  // namespace

void ControllerFeedback::updateLights(const std::vector<midi::MidiTrigger>& triggers,
                                      const std::function<bool(std::string_view)>& isOn) {
  std::set<std::string> wanted;
  for (const auto& t : triggers) {
    if (t.with) continue;  // the button's light shows its plain command
    const auto* c = midi::controlFor(controllers_, t);
    const auto* p = midi::controllerFor(controllers_, t.port.name);
    if (!c || !p || c->light.empty()) continue;
    const auto out = outputFor(engine_.outputs(), t.port);
    if (!out) continue;
    const auto key = std::format("{}/{}/{}/{}", t.port.name, static_cast<int>(t.kind), t.channel, t.number);
    wanted.insert(key);
    const bool on = isOn(t.command);
    const auto level = on ? midi::Light::On : midi::Light::Dim;
    auto& l = lit_[key];
    if (l.level == level && l.out == *out) continue;
    // Pads in the logo's colours: blue, orange when on.
    if (auto m = midi::lightMessage(*p, *c, level, on ? 0xFFB547u : 0x4FC3FFu); m && engine_.sendTo(*out, *m)) l = {*out, t, level};
  }
  // Pad bank buttons: the chosen bank's lit (A and E share a button), the others dim.
  for (const auto& p : engine_.inputs()) {
    const auto* prof = midi::controllerFor(controllers_, p.ref.name);
    if (!prof || !prof->padBanks) continue;
    const auto out = outputFor(engine_.outputs(), p.ref);
    if (!out) continue;
    const auto& names = prof->padBanks->buttons;
    const int bank = engine_.padBank(p.ref);
    for (std::size_t i = 0; i < names.size(); ++i) {
      const auto c = std::ranges::find(prof->controls, names[i], &midi::ControllerControl::name);
      if (c == prof->controls.end() || c->light.empty()) continue;
      const auto key = std::format("{}/bank/{}", p.ref.name, i);
      wanted.insert(key);
      const auto level = static_cast<std::size_t>(bank) % names.size() == i ? midi::Light::On : midi::Light::Dim;
      auto& l = lit_[key];
      if (l.level == level && l.out == *out) continue;
      if (auto m = midi::lightMessage(*prof, *c, level, 0); m && engine_.sendTo(*out, *m))
        l = {*out, {{}, p.ref, c->message, c->channel, c->number, {}}, level};
    }
  }
  // Lights for commands no longer learned: off.
  for (auto it = lit_.begin(); it != lit_.end();) {
    if (wanted.contains(it->first)) {
      ++it;
      continue;
    }
    const auto* c = midi::controlFor(controllers_, it->second.trigger);
    const auto* p = midi::controllerFor(controllers_, it->second.trigger.port.name);
    if (c && p)
      if (auto m = midi::lightMessage(*p, *c, midi::Light::Off, 0)) engine_.sendTo(it->second.out, *m);
    it = lit_.erase(it);
  }
}

void ControllerFeedback::updateScreens(bool paused, const std::function<NowPlaying()>& tracks) {
  if (paused) {  // a DAW has the devices (the MPC software draws on its own screen)
    screens_.clear();
    return;
  }
  std::set<std::string> present;
  std::optional<midi::screen::Bitmap> frame;  // the same picture for every screen
  const auto now = std::chrono::steady_clock::now();
  for (const auto& o : engine_.outputs()) {
    const auto* p = midi::controllerFor(controllers_, o.ref.name);
    if (!p || p->screen != "mpc") continue;
    present.insert(o.ref.name);
    auto& s = screens_[o.ref.name];
    if (s.out != o.ref) s = {o.ref, {}, {}};
    if (now < s.nextAt) continue;
    if (!frame) frame = drawNowPlaying(screenOverride_ ? *screenOverride_ : tracks(), midi::screen::mpc::kWidth, midi::screen::mpc::kHeight);
    const auto msgs = midi::screen::mpc::frameMessages(*frame, s.shown.width ? &s.shown : nullptr);
    if (msgs.empty()) continue;
    bool sent = true;
    for (const auto& m : msgs) sent = engine_.sendTo(o.ref, m) && sent;
    if (sent) s.shown = *frame;
    s.nextAt = now + kScreenInterval;
  }
  std::erase_if(screens_, [&](const auto& kv) { return !present.contains(kv.first); });
}

void ControllerFeedback::off() {
  lightsOff();
  screensOff();
}

void ControllerFeedback::lightsOff() {
  for (const auto& [key, l] : lit_) {
    const auto* c = midi::controlFor(controllers_, l.trigger);
    const auto* p = midi::controllerFor(controllers_, l.trigger.port.name);
    if (c && p)
      if (auto m = midi::lightMessage(*p, *c, midi::Light::Off, 0)) engine_.sendTo(l.out, *m);
  }
  lit_.clear();
}

void ControllerFeedback::screensOff() {
  const midi::screen::Bitmap black(midi::screen::mpc::kWidth, midi::screen::mpc::kHeight, 0);
  for (const auto& [name, s] : screens_)
    for (const auto& m : midi::screen::mpc::frameMessages(black, s.shown.width ? &s.shown : nullptr)) engine_.sendTo(s.out, m);
  screens_.clear();
}

}  // namespace tormix::desktop
