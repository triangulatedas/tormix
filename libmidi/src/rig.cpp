#include "oqm/midi/rig.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace oqm::midi {

const InputGroup* Rig::group(std::string_view id) const {
  auto it = std::ranges::find(groups, id, &InputGroup::id);
  return it == groups.end() ? nullptr : &*it;
}

const Track* Rig::track(std::string_view id) const {
  auto it = std::ranges::find(tracks, id, &Track::id);
  return it == tracks.end() ? nullptr : &*it;
}

bool Rig::sourceContains(const Source& s, const PortRef& port) const {
  if (s.kind == Source::Kind::Port) return s.port == port;
  const auto* g = group(s.groupId);
  return g && g->members.contains(port);
}

bool Rig::plays(const Track& t) const {
  if (!t.enabled || t.mute) return false;
  const bool anySolo = std::ranges::any_of(tracks, [](const Track& x) { return x.enabled && x.solo; });
  return !anySolo || t.solo;
}

bool isControlSurfacePort(std::string_view name) {
  std::string lower(name);
  std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  // Whole words only: "Quantum HD 8 Control" is a control port, a keyboard called
  // "Controller 49" is not.
  static constexpr std::array<std::string_view, 6> kWords{"daw", "control", "x-touch", "mackie", "mcu", "hui"};
  auto isWordChar = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
  for (auto w : kWords) {
    for (auto pos = lower.find(w); pos != std::string::npos; pos = lower.find(w, pos + 1)) {
      const auto end = pos + w.size();
      const bool startOk = pos == 0 || !isWordChar(lower[pos - 1]);
      const bool endOk = end == lower.size() || !isWordChar(lower[end]);
      if (startOk && endOk) return true;
    }
  }
  return false;
}

InputGroup defaultAllGroup(const std::vector<PortInfo>& inputs) {
  InputGroup g{std::string(kAllInputs), "All MIDI In", {}};
  for (const auto& p : inputs)
    if (p.direction == Direction::In && !isControlSurfacePort(p.ref.name)) g.members.insert(p.ref);
  return g;
}

int setupChannel(const Track& t) {
  if (t.outChannel > 0) return t.outChannel;
  if (t.inChannel > 0) return t.inChannel;
  return 1;
}

}  // namespace oqm::midi
