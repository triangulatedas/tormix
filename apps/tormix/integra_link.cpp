#include "integra_link.hpp"

#include <algorithm>
#include <format>

#include <imgui.h>

#include "tormix/midi/profiles.hpp"

namespace tormix::desktop {

namespace integra = midi::integra;

std::optional<std::string> IntegraLink::update(const midi::Rig& rig, std::span<const midi::Engine::Received> sysex) {
  // The INTEGRA-7: an output its profile is meant for (by your name for it, or its own), with an input of the same name.
  auto isIntegra = [&](const midi::PortInfo& p) {
    const auto* prof = midi::profileForPort(rig.profiles, rig.portName(midi::Direction::Out, p.ref));
    if (!prof) prof = midi::profileForPort(rig.profiles, p.ref.name);
    return prof && prof->id == midi::kProfileIntegra7;
  };
  const midi::PortInfo* out = nullptr;
  for (const auto& o : engine_.outputs())
    if (isIntegra(o)) out = &o;
  const midi::PortInfo* in = nullptr;
  if (out)
    for (const auto& i : engine_.inputs())
      if (i.ref.name == out->ref.name) in = &i;
  if (!out || !in) {
    s_.state = State::NotConnected;
    return std::nullopt;
  }
  if (s_.state == State::NotConnected || s_.out != out->ref) {  // (re)connected: check once it has settled
    s_ = {};
    s_.state = State::Waiting;
    s_.in = in->ref;
    s_.out = out->ref;
    s_.askedAt = ImGui::GetTime();
  }
  if (s_.state == State::Waiting && ImGui::GetTime() - s_.askedAt > 1.0) {
    checkExpansions();
    sysex = {};  // anything that came before the first question isn't its answer
  }
  if (s_.state == State::Done) {
    for (const auto& r : sysex) {
      if (r.from != s_.in) continue;
      if (auto n = integra::studioSetNameReply(r.msg)) {
        s_.studioSets.resize(integra::kStudioSets);
        s_.studioSets[static_cast<std::size_t>(n->index)] = n->name;
      } else if (auto p = integra::partReply(r.msg)) {
        s_.parts[static_cast<std::size_t>(p->number - 1)] = *p;
        s_.partReadAt[static_cast<std::size_t>(p->number - 1)] = ImGui::GetTime();
      } else if (auto c = integra::studioSetCurrentNameReply(r.msg)) {
        s_.currentSet = *c;
      } else if (auto l = integra::masterLevelReply(r.msg)) {
        // An answer to a request sent before the newest set would undo it on screen.
        if (ImGui::GetTime() - s_.levelSetAt > 0.5) s_.masterLevel = *l;
      }
    }
    if (!s_.masterAsked) {
      s_.masterAsked = true;
      s_.outbox.push_back(integra::masterLevelRequest());
    }
    if (s_.partsDueAt >= 0 && ImGui::GetTime() >= s_.partsDueAt) readParts();
    if (!s_.outbox.empty() && ImGui::GetTime() - s_.sentAt > 0.02) {
      engine_.sendTo(s_.out, s_.outbox.front());
      s_.outbox.erase(s_.outbox.begin());
      s_.sentAt = ImGui::GetTime();
    }
    return std::nullopt;
  }
  if (s_.state != State::Checking) return std::nullopt;

  const auto all = integra::expansions();
  const auto& current = all[s_.next];
  bool answered = false;
  for (const auto& r : sysex)
    if (r.from == s_.in && integra::probeReply(r.msg, current)) answered = true;
  if (!answered && ImGui::GetTime() - s_.askedAt < 0.4) return std::nullopt;  // still waiting for this one
  if (answered) s_.found.insert(std::string(current.id));
  if (++s_.next < all.size()) {
    engine_.sendTo(s_.out, integra::probeRequest(all[s_.next]));
    s_.askedAt = ImGui::GetTime();
    return std::nullopt;
  }
  s_.state = State::Done;
  s_.loaded = s_.found;
  engine_.sendTo(s_.out, integra::studioSetNamesRequest());
  s_.askedAt = ImGui::GetTime();
  s_.partsDueAt = ImGui::GetTime() + 0.5;  // after the 64 names have come in
  const auto list = loadedList();
  return std::format("INTEGRA-7 expansions loaded: {}", list.empty() ? "none" : list);
}

bool IntegraLink::isOwnReply(const midi::Engine::Received& r) const {
  // Only while an answer may still come: a dump sent from its panel, or one the SysEx window asked
  // for, holds the same blocks, and none of them may be missing there.
  constexpr double kAnswersWithin = 3.0;
  const bool asked = s_.state == State::Checking || !s_.outbox.empty() ||
                     ImGui::GetTime() - std::max(s_.askedAt, s_.sentAt) < kAnswersWithin;
  return asked && r.from == s_.in && (integra::isCatalogReply(r.msg) || integra::partReply(r.msg) ||
                             integra::studioSetCurrentNameReply(r.msg) || integra::masterLevelReply(r.msg));
}

void IntegraLink::checkExpansions() {
  if (s_.state == State::NotConnected) return;
  s_.state = State::Checking;
  s_.next = 0;
  s_.found.clear();
  engine_.sendTo(s_.out, integra::probeRequest(integra::expansions()[0]));
  s_.askedAt = ImGui::GetTime();
}

std::string IntegraLink::loadedList() const {
  std::string list;
  for (const auto& e : integra::expansions())
    if (expansionLoaded(e.id)) list += (list.empty() ? "" : ", ") + std::string(e.id);
  return list;
}

bool IntegraLink::patchUnavailable(const midi::InstrumentProfile* profile, const midi::Patch& p) const {
  if (!profile || profile->id != midi::kProfileIntegra7 || s_.state != State::Done) return false;
  const auto* e = integra::expansionFor(p);
  return e && !expansionLoaded(e->id);
}

void IntegraLink::readParts() {
  s_.partsDueAt = -1;
  if (s_.state != State::Done) return;
  s_.parts = {};
  s_.currentSet.clear();
  // Requests already waiting are replaced; a level set waiting still goes.
  std::vector<midi::Message> requests{integra::studioSetCurrentNameRequest()};
  for (int n = 1; n <= 16; ++n) requests.push_back(integra::partRequest(n));
  std::erase_if(s_.outbox, [&](const midi::Message& m) { return std::ranges::contains(requests, m); });
  s_.outbox.insert(s_.outbox.end(), requests.begin(), requests.end());
}

void IntegraLink::readPart(int number) {
  if (s_.state != State::Done || number < 1 || number > 16) return;
  const auto request = integra::partRequest(number);
  std::erase(s_.outbox, request);
  s_.outbox.insert(s_.outbox.begin(), request);
}

void IntegraLink::readPartsIn(double seconds) { s_.partsDueAt = ImGui::GetTime() + seconds; }

void IntegraLink::readPartsAfterEdit() {
  // A patch or Studio Set change alters the parts; a Studio Set load may have asked for a longer wait.
  if (s_.state == State::Done) s_.partsDueAt = std::max(s_.partsDueAt, ImGui::GetTime() + 0.6);
}

void IntegraLink::setMasterLevel(int value) {
  if (s_.state != State::Done) return;
  // While a knob is dragged: only the newest value waits to go out, and no read of the
  // level before it (its answer would show the old value).
  const auto request = integra::masterLevelRequest();
  std::erase_if(s_.outbox, [&](const midi::Message& m) { return m == request || integra::masterLevelReply(m).has_value(); });
  s_.outbox.push_back(integra::masterLevelSet(value));
  s_.levelSetAt = ImGui::GetTime();
  s_.masterLevel = std::clamp(value, 0, integra::kMasterLevelMax);
}

void IntegraLink::readMasterLevel() {
  if (s_.state != State::Done) return;
  if (auto request = integra::masterLevelRequest(); !std::ranges::contains(s_.outbox, request))
    s_.outbox.push_back(std::move(request));
}

}  // namespace tormix::desktop
