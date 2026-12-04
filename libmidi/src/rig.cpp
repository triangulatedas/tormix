#include "tormix/midi/rig.hpp"
#include "tormix/platform/text.hpp"

#include <algorithm>
#include <format>
#include <array>
#include <cctype>
#include <cmath>
#include <map>

namespace tormix::midi {

const InputGroup* Rig::group(std::string_view id) const {
  auto it = std::ranges::find(groups, id, &InputGroup::id);
  return it == groups.end() ? nullptr : &*it;
}

const Track* Rig::track(std::string_view id) const {
  auto it = std::ranges::find(tracks, id, &Track::id);
  return it == tracks.end() ? nullptr : &*it;
}

std::string Rig::portName(Direction d, const PortRef& port) const {
  for (const auto& n : portNames)
    if (n.direction == d && n.port == port) return n.name;
  return {};
}

void Rig::setPortName(Direction d, const PortRef& port, std::string name) {
  std::erase_if(portNames, [&](const PortName& n) { return n.direction == d && n.port == port; });
  if (!name.empty()) portNames.push_back({d, port, std::move(name)});
}

std::string Rig::displayName(Direction d, const PortRef& port) const {
  auto n = portName(d, port);
  return n.empty() ? port.label() : n;
}

const InstrumentProfile* Rig::profile(std::string_view id) const {
  if (id.empty()) return nullptr;
  if (auto it = std::ranges::find(profiles, id, &InstrumentProfile::id); it != profiles.end()) return &*it;
  const auto& b = builtinProfiles();
  auto it = std::ranges::find(b, id, &InstrumentProfile::id);
  return it == b.end() ? nullptr : &*it;
}

std::vector<const InstrumentProfile*> Rig::allInstruments() const {
  std::vector<const InstrumentProfile*> out;
  for (const auto& p : profiles) out.push_back(&p);
  for (const auto& p : builtinProfiles())
    if (std::ranges::none_of(profiles, [&](const InstrumentProfile& q) { return q.id == p.id; })) out.push_back(&p);
  return out;
}

bool Rig::instrumentsSetUp(const PortRef& out) const {
  return std::ranges::any_of(portInstruments, [&](const PortInstruments& p) { return p.port == out; });
}

std::vector<const InstrumentProfile*> Rig::instrumentsFor(const PortRef& out) const {
  std::vector<const InstrumentProfile*> list;
  for (const auto& pi : portInstruments)
    if (pi.port == out) {
      for (const auto& id : pi.profiles)
        if (const auto* p = profile(id)) list.push_back(p);
      return list;
    }
  // Not set up: the device's own list, by the port's names (the user's, then the system's)...
  const InstrumentProfile* own = profileForPort(profiles, portName(Direction::Out, out));
  if (!own) own = profileForPort(profiles, out.name);
  // ...or a list named like the device ("U-110" -> "Roland U-110"; letters and digits only).
  if (!own) {
    auto key = [](std::string_view s) {
      std::string k;
      for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c))) k += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return k;
    };
    for (const auto& port : {portName(Direction::Out, out), out.name}) {
      const auto k = key(port);
      if (k.size() < 3) continue;  // too short to tell devices apart
      for (const auto* p : allInstruments())
        if (key(p->name).ends_with(k) || key(p->id) == k) {
          own = p;
          break;
        }
      if (own) break;
    }
  }
  if (own) return {own};
  for (auto id : {kProfileGm, kProfileGs, kProfileXg, kProfileAnalog})
    if (const auto* p = profile(id)) list.push_back(p);
  return list;
}

int Rig::portChannel(const PortRef& out) const {
  const auto it = std::ranges::find(portChannels, out, &PortChannel::port);
  return it == portChannels.end() ? 0 : it->channel;
}

const DeviceReturn* Rig::deviceReturn(std::string_view port) const {
  const auto it = std::ranges::find(deviceReturns, port, &DeviceReturn::port);
  return it == deviceReturns.end() ? nullptr : &*it;
}

void Rig::setDeviceReturn(DeviceReturn r) {
  std::erase_if(deviceReturns, [&](const DeviceReturn& d) { return d.port == r.port; });
  if (!r.channel.empty()) deviceReturns.push_back(std::move(r));
}

void Rig::setPortChannel(const PortRef& out, int channel) {
  std::erase_if(portChannels, [&](const PortChannel& p) { return p.port == out; });
  if (channel >= 1 && channel <= 16) portChannels.push_back({out, channel});
}

int Rig::channelFor(const PortRef& out) const {
  if (const int c = portChannel(out)) return c;
  const auto list = instrumentsFor(out);
  return list.empty() ? 0 : list.front()->channel;
}

void Rig::setInstruments(const PortRef& out, std::vector<std::string> profileIds) {
  std::erase_if(portInstruments, [&](const PortInstruments& p) { return p.port == out; });
  if (!profileIds.empty()) portInstruments.push_back({out, std::move(profileIds)});
}

bool Rig::sourceContains(const Source& s, const PortRef& port) const {
  if (s.kind == Source::Kind::None) return false;
  if (port.name == kScreenKeyboard) return true;  // the on-screen keyboard plays every track with an input
  if (s.kind == Source::Kind::Port) return s.port == port;
  const auto* g = group(s.groupId);
  return g && g->members.contains(port);
}

bool Rig::playsIgnoringSelection(const Track& t) const {
  if (!t.enabled || t.mute) return false;
  const bool anySolo = std::ranges::any_of(tracks, [](const Track& x) { return x.enabled && x.solo; });
  return !anySolo || t.solo;
}

Performance Rig::capture(std::string name) const {
  return {.name = std::move(name), .tracks = tracks, .playMode = static_cast<int>(playMode), .selected = selected, .scene = {}};
}

void Rig::recall(std::size_t index) {
  if (index >= performances.size()) return;
  const auto& p = performances[index];
  tracks = p.tracks;
  playMode = p.playMode == static_cast<int>(PlayMode::Selected) ? PlayMode::Selected : PlayMode::All;
  selected = p.selected;
  currentPerformance = static_cast<int>(index);
}

std::set<std::string> Rig::slotStates() const {
  std::set<std::string> out;
  auto add = [&](const std::vector<Track>& ts) {
    for (const auto& t : ts)
      for (const auto& s : t.slots)
        if (s.stored && !s.state.empty()) out.insert(s.state);
  };
  add(tracks);
  for (const auto& p : performances) add(p.tracks);
  return out;
}

bool Rig::performanceModified() const {
  if (currentPerformance < 0 || currentPerformance >= static_cast<int>(performances.size())) return false;
  const auto& p = performances[static_cast<std::size_t>(currentPerformance)];
  return p.tracks != tracks || p.playMode != static_cast<int>(playMode);
}

void Rig::updatePerformance() {
  if (currentPerformance < 0 || currentPerformance >= static_cast<int>(performances.size())) return;
  auto& p = performances[static_cast<std::size_t>(currentPerformance)];
  auto scene = std::move(p.scene);
  p = capture(std::move(p.name));
  p.scene = std::move(scene);
}

bool Rig::isPerformanceSwitch(const PortRef& from, const Message& m) const {
  const auto& s = performanceSwitch;
  return s.enabled && m.type() == Type::ProgramChange && sourceContains(s.source, from) &&
         (s.channel == 0 || s.channel == m.channel());
}

bool Rig::plays(const Track& t) const {
  if (!playsIgnoringSelection(t)) return false;
  return playMode == PlayMode::All || t.pinned || std::ranges::contains(selected, t.id);
}

bool isControlSurfacePort(std::string_view name) {
  const std::string lower = platform::lower(name);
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

namespace {

std::optional<PortRef> resolve(const PortRef& saved, const std::vector<PortInfo>& live, int refsWithName) {
  std::vector<const PortRef*> same;
  for (const auto& p : live)
    if (p.ref.name == saved.name) same.push_back(&p.ref);
  if (same.empty()) return std::nullopt;
  for (const auto* r : same)
    if (*r == saved) return *r;  // connected as saved
  if (saved.location != 0) {
    // Its socket is empty. Moved to another socket? Only if there is no twin to confuse it with.
    if (same.size() == 1 && refsWithName <= 1) return *same.front();
    return std::nullopt;
  }
  // Saved without a location: by index among the ports with that name.
  for (const auto* r : same)
    if (r->index == saved.index) return *r;
  return std::nullopt;
}

}  // namespace

std::optional<MidiTrigger> triggerFrom(const PortRef& port, const Message& m) {
  if (m.bytes.empty() || !m.isChannel()) return std::nullopt;
  MidiTrigger t{{}, port, MidiTrigger::Kind::Note, m.channel(), m.data1(), {}};
  switch (m.type()) {
    case Type::NoteOn: t.kind = MidiTrigger::Kind::Note; break;
    case Type::ControlChange:
      if (m.data2() < 64) return std::nullopt;  // going down: the release
      t.kind = MidiTrigger::Kind::Control;
      break;
    case Type::ProgramChange: t.kind = MidiTrigger::Kind::Program; break;
    default: return std::nullopt;
  }
  return t;
}

TriggerHit heldHit(const MidiTrigger& t, const PortRef& from, const Message& m) {
  if (!t.with) return TriggerHit::None;
  MidiTrigger held{{}, t.port, t.with->kind, t.with->channel, t.with->number, {}};
  return hit(held, from, m);
}

TriggerHit hit(const MidiTrigger& t, const PortRef& from, const Message& m) {
  if (!(from == t.port) || m.bytes.empty() || !m.isChannel() || m.channel() != t.channel || m.data1() != t.number) return TriggerHit::None;
  switch (t.kind) {
    case MidiTrigger::Kind::Note:
      if (m.type() == Type::NoteOn) return TriggerHit::Press;
      if (m.type() == Type::NoteOff) return TriggerHit::Release;
      return TriggerHit::None;
    case MidiTrigger::Kind::Control:
      if (m.type() != Type::ControlChange) return TriggerHit::None;
      return m.data2() >= 64 ? TriggerHit::Press : TriggerHit::Release;
    case MidiTrigger::Kind::Program: return m.type() == Type::ProgramChange ? TriggerHit::Press : TriggerHit::None;
  }
  return TriggerHit::None;
}

std::string triggerText(const MidiTrigger& t, std::string_view portName) {
  static constexpr std::array kNames{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  std::string what;
  switch (t.kind) {
    case MidiTrigger::Kind::Note: what = std::format("note {}{}", kNames[static_cast<std::size_t>(t.number % 12)], t.number / 12 - 1); break;
    case MidiTrigger::Kind::Control: what = std::format("CC {}", t.number); break;
    case MidiTrigger::Kind::Program: what = std::format("program {}", t.number + 1); break;
  }
  if (t.with) what = std::format("{} held + {}", t.with->kind == MidiTrigger::Kind::Note ? std::format("note {}{}", kNames[static_cast<std::size_t>(t.with->number % 12)], t.with->number / 12 - 1) : std::format("CC {}", t.with->number), what);
  if (portName.empty()) return std::format("{} · ch {}", t.kind == MidiTrigger::Kind::Note && !t.with ? what.substr(5) : what, t.channel);
  return std::format("{} · ch {} · {}", portName, t.channel, what);
}

int playPair(const SoftInstrument& si, int outputs) {
  return si.outputPair >= 0 && si.outputPair + 1 < outputs ? si.outputPair : 0;
}

std::filesystem::path statePath(const SoftInstrument& si, const std::filesystem::path& rigFolder) {
  return si.state.empty() ? std::filesystem::path{} : rigFolder / si.state;
}

std::string instrumentId(std::string_view name, const std::vector<SoftInstrument>& taken) {
  std::string base;
  for (const char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c))) base += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    else if (!base.empty() && base.back() != '-') base += '-';
  }
  while (!base.empty() && base.back() == '-') base.pop_back();
  if (base.empty()) base = "instrument";
  auto isTaken = [&](const std::string& id) { return std::ranges::any_of(taken, [&](const SoftInstrument& i) { return i.id == id; }); };
  std::string id = base;
  for (int n = 2; isTaken(id); ++n) id = std::format("{}-{}", base, n);
  return id;
}

const SoftInstrument* Rig::instrument(std::string_view id) const {
  for (const auto& i : instruments)
    if (i.id == id) return &i;
  return nullptr;
}

std::string Rig::sinkName(const Sink& s) const {
  if (s.none()) return "No output";
  if (s.isPort()) return displayName(Direction::Out, s.port);
  if (const auto* i = instrument(s.instrument)) return i->name;
  return s.instrument + " (missing)";
}

bool resolvePorts(Rig& rig, const std::vector<PortInfo>& inputs, const std::vector<PortInfo>& outputs) {
  // How many different ports of each name the rig refers to, per direction.
  std::map<std::string, std::set<PortRef>> inNames, outNames;
  for (const auto& g : rig.groups)
    for (const auto& m : g.members) inNames[m.name].insert(m);
  for (const auto& t : rig.tracks) {
    if (t.in.kind == Source::Kind::Port) inNames[t.in.port.name].insert(t.in.port);
    if (t.out.isPort()) outNames[t.out.port.name].insert(t.out.port);
  }
  for (const auto& n : rig.portNames) (n.direction == Direction::In ? inNames : outNames)[n.port.name].insert(n.port);
  for (const auto& pc : rig.portChannels) outNames[pc.port.name].insert(pc.port);
  for (const auto& p : rig.performances)
    for (const auto& t : p.tracks) {
      if (t.in.kind == Source::Kind::Port) inNames[t.in.port.name].insert(t.in.port);
      if (t.out.isPort()) outNames[t.out.port.name].insert(t.out.port);
    }
  if (rig.performanceSwitch.source.kind == Source::Kind::Port)
    inNames[rig.performanceSwitch.source.port.name].insert(rig.performanceSwitch.source.port);
  for (const auto& t : rig.triggers) inNames[t.port.name].insert(t.port);
  for (const auto& p : rig.clockOutputs) outNames[p.name].insert(p);
  bool changed = false;
  auto fix = [&](PortRef& ref, const std::vector<PortInfo>& live, const std::map<std::string, std::set<PortRef>>& names) {
    const auto it = names.find(ref.name);
    const int count = it == names.end() ? 0 : static_cast<int>(it->second.size());
    auto r = resolve(ref, live, count);
    if (!r || (r->index == ref.index && r->location == ref.location)) return;
    ref.index = r->index;
    ref.location = r->location;
    changed = true;
  };
  for (auto& g : rig.groups) {
    std::set<PortRef> members;
    for (auto m : g.members) {
      fix(m, inputs, inNames);
      members.insert(std::move(m));
    }
    g.members = std::move(members);
  }
  for (auto& t : rig.tracks) {
    if (t.in.kind == Source::Kind::Port) fix(t.in.port, inputs, inNames);
    if (t.out.isPort()) fix(t.out.port, outputs, outNames);
  }
  for (auto& n : rig.portNames)
    fix(n.port, n.direction == Direction::In ? inputs : outputs, n.direction == Direction::In ? inNames : outNames);
  for (auto& pc : rig.portChannels) fix(pc.port, outputs, outNames);
  for (auto& p : rig.performances)
    for (auto& t : p.tracks) {
      if (t.in.kind == Source::Kind::Port) fix(t.in.port, inputs, inNames);
      if (t.out.isPort()) fix(t.out.port, outputs, outNames);
    }
  if (rig.performanceSwitch.source.kind == Source::Kind::Port) fix(rig.performanceSwitch.source.port, inputs, inNames);
  for (auto& t : rig.triggers) fix(t.port, inputs, inNames);
  for (auto& p : rig.clockOutputs) fix(p, outputs, outNames);
  return changed;
}

int velocityOut(const Track& t, int played) {
  const int lo = std::clamp(t.velMin, 1, 127);
  const int hi = std::clamp(t.velMax, lo, 127);
  const double x = (std::clamp(played, 1, 127) - 1) / 126.0;
  // Curve 100 = x^0.25 (soft), -100 = x^4 (hard).
  const double y = std::pow(x, std::pow(4.0, -std::clamp(t.velCurve, -100, 100) / 100.0));
  return std::clamp(static_cast<int>(std::lround(lo + y * (hi - lo))), 1, 127);
}

int setupChannel(const Track& t) {
  if (t.outChannel > 0) return t.outChannel;
  if (t.inChannel > 0) return t.inChannel;
  return 1;
}

}  // namespace tormix::midi
