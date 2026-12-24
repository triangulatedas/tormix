#include "surface_bridge.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>

#include "tormix/surface/mackie.hpp"
#include "tormix/version.hpp"
#include "xtouch_link.hpp"

namespace tormix::desktop {

SurfaceBridge::SurfaceBridge(bool midiAllowed)
    : midiAllowed_(midiAllowed), portProbe_(std::make_unique<XTouchLink>(midiAllowed, "")) {}

SurfaceBridge::~SurfaceBridge() {
  for (auto& s : surfaces_)
    if (s->link->connected()) s->link->send(s->unit.blank());  // no lights left on a unit nothing drives
}

void SurfaceBridge::sync(const surface::ControllerSettings& cs, bool dawHolds) {
  portProbe_->poll();  // the port list in the settings follows units coming and going
  while (surfaces_.size() > cs.surfaces.size()) {
    auto& s = *surfaces_.back();
    if (s.link->connected()) s.link->send(s.unit.blank());
    surfaces_.pop_back();
  }
  while (surfaces_.size() < cs.surfaces.size()) {
    auto s = std::make_unique<Surface>();
    s->link = std::make_unique<XTouchLink>(midiAllowed_, cs.surfaces[surfaces_.size()].port);
    surfaces_.push_back(std::move(s));
  }
  for (std::size_t i = 0; i < surfaces_.size(); ++i) {
    auto& s = *surfaces_[i];
    const auto& set = cs.surfaces[i];
    const auto* model = surface::surfaceModel(set.unit);
    if (model && model->id != s.unit.model().id) {
      if (s.link->connected()) s.link->send(s.unit.blank());
      s.unit.setModel(*model);
    }
    // The same port twice: only the first one opens it.
    const bool dup = std::ranges::any_of(cs.surfaces.begin(), cs.surfaces.begin() + static_cast<std::ptrdiff_t>(i),
                                         [&](const surface::SurfaceSettings& o) { return o.enabled && o.port == set.port; });
    const bool use = set.enabled && model && !dup && !(cs.releaseForDaw && dawHolds);
    if (s.link->inUse() && (!use || set.port != s.link->portName()) && s.link->connected()) s.link->send(s.unit.blank());
    s.link->configure(use, set.port);
  }
}

void SurfaceBridge::update(const Frame& f) {
  inputRanges_.clear();
  trackRanges_.clear();
  // The controllers bank together (the user's choice, 2026-12-04): the one that moved this
  // frame leads; else the first connected one.
  std::optional<std::array<int, 2>> banked, first;
  for (auto& sp : surfaces_) {
    auto& s = *sp;
    const auto banksBefore = s.unit.banks();
    if (s.link->poll()) {
      s.unit.setGreeting(std::format("TOR  {}", tormix::version()));
      s.unit.reset();
      f.status(std::format("{} connected", s.unit.model().name));
    }
    s.unit.setTime(f.now);
    s.unit.setAppPage(f.appPage);
    for (const auto& msg : s.link->take()) {
      if (f.explaining()) {  // only what it would do (Shift and Option still count as held)
        f.explain(s.link->portName(), s.unit, msg);
        if (const auto e = surface::mackie::decode(msg); e && e->kind == surface::mackie::Event::Kind::Button)
          if (const auto meant = s.unit.model().button(e->index);
              meant && (*meant == surface::mackie::note::Shift || *meant == surface::mackie::note::Option))
            (void)s.unit.handle(msg);  // held, nothing done
        continue;
      }
      for (const auto& act : s.unit.handle(msg)) f.apply(act);
    }
    if (!s.link->connected()) continue;
    s.link->send(s.unit.update(f.snapshot(s.unit)));
    if (s.unit.banks() != banksBefore) banked = s.unit.banks();
    if (!first) first = s.unit.banks();
    if (s.unit.page() == surface::SurfacePage::Inputs) inputRanges_.emplace_back(s.unit.bankStart(), s.unit.shownCount());
    else trackRanges_.emplace_back(s.unit.bankStart(), s.unit.shownCount());
  }
  if (const auto to = banked ? banked : first)
    for (auto& sp : surfaces_) sp->unit.setBanks(*to);
}

bool SurfaceBridge::anyConnected() const {
  return std::ranges::any_of(surfaces_, [](const auto& s) { return s->link->connected(); });
}

bool SurfaceBridge::connected(std::size_t setting) const {
  return setting < surfaces_.size() && surfaces_[setting]->link->connected();
}

std::vector<std::string> SurfaceBridge::connectedUnits() const {
  std::vector<std::string> out;
  for (const auto& s : surfaces_)
    if (s->link->connected()) out.emplace_back(s->unit.model().id);
  return out;
}

bool SurfaceBridge::usesPort(const std::string& port) const {
  return std::ranges::any_of(surfaces_, [&](const auto& sp) { return sp->link->inUse() && sp->link->portName() == port; });
}

std::vector<std::string> SurfaceBridge::portChoices() const { return portProbe_->portChoices(); }

}  // namespace tormix::desktop
