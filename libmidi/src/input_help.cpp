#include "tormix/midi/input_help.hpp"

#include <algorithm>
#include <format>

#include "tormix/midi/router.hpp"
#include "tormix/midi/tape.hpp"

namespace tormix::midi {

std::optional<InputHelp> explainInput(const Rig& rig, const std::vector<ControllerProfile>& profiles, const PortRef& from,
                                      const Message& m, const Message& played, bool held) {
  const auto type = m.type();
  MidiTrigger::Kind kind{};
  switch (type) {
    case Type::NoteOn:
      if (m.velocity() == 0) return std::nullopt;
      kind = MidiTrigger::Kind::Note;
      break;
    case Type::ControlChange: kind = MidiTrigger::Kind::Control; break;
    case Type::ProgramChange: kind = MidiTrigger::Kind::Program; break;
    case Type::PitchBend: break;
    default: return std::nullopt;
  }
  InputHelp h;
  h.port = from.name;
  const auto* profile = controllerFor(profiles, from.name);
  h.device = from.name == kScreenKeyboard ? std::string("On-screen keyboard")
             : profile                    ? (profile->shortName.empty() ? profile->name : profile->shortName)
                                          : from.name;
  const MidiTrigger as{{}, from, kind, m.channel(), type == Type::PitchBend ? 0 : m.data1(), {}};
  const ControllerControl* control = type == Type::PitchBend ? nullptr : controlFor(profiles, as);
  // A button let go: nothing to explain (its press was). A learned one counts as let go below
  // 64, as the engine takes it; a named button of the profile sends 0. Knobs, faders and
  // wheels go on.
  if (type == Type::ControlChange) {
    if (std::ranges::any_of(rig.triggers, [&](const MidiTrigger& t) { return hit(t, from, m) == TriggerHit::Release; }))
      return std::nullopt;
    if (m.value() == 0 && control && control->kind == ControllerControl::Kind::Button) return std::nullopt;
  }
  if (control) h.control = control->name;
  else if (type == Type::NoteOn) h.control = std::format("{} · ch {}", noteName(m.note()), m.channel());
  else if (type == Type::ControlChange) h.control = std::format("{} · ch {}", controlName({ControlKind::Type::Controller, m.controller()}), m.channel());
  else if (type == Type::ProgramChange) h.control = std::format("Program {} · ch {}", m.program() + 1, m.channel());
  else h.control = std::format("Pitch bend · ch {}", m.channel());

  // A learned command: the plain one, and one held with another button ("Shift + Stop").
  const MidiTrigger* plain = nullptr;
  const MidiTrigger* withHeld = nullptr;
  for (const auto& t : rig.triggers) {
    if (t.port != from || t.kind != kind || t.channel != m.channel() || t.number != as.number || type == Type::PitchBend) continue;
    auto& slot = t.with ? withHeld : plain;
    if (!slot) slot = &t;
  }
  if (plain || withHeld) {
    h.kind = InputHelp::Kind::Command;
    if (plain) h.command = plain->command;
    if (withHeld) {
      h.heldCommand = withHeld->command;
      const MidiTrigger heldAs{{}, from, withHeld->with->kind, withHeld->with->channel, withHeld->with->number, {}};
      h.heldWith = controlText(profiles, heldAs);
      if (const auto* c = controlFor(profiles, heldAs)) h.heldWith = c->name;
      h.heldFirst = held || !plain;
    }
    return h;
  }
  if (rig.isPerformanceSwitch(from, m)) {
    h.kind = InputHelp::Kind::Performance;
    h.title = std::format("Performance {}", m.program() + 1);
    h.text = std::format("The performance switch: loads performance {} of the setlist.", m.program() + 1);
    return h;
  }
  // What the controller does in Tormix by itself: pad banks, a sound knob.
  if (profile && control) {
    if (const auto& pb = profile->padBanks) {
      if (const auto it = std::ranges::find(pb->buttons, control->name); it != pb->buttons.end()) {
        const auto i = it - pb->buttons.begin();
        h.kind = InputHelp::Kind::Own;
        h.title = std::format("Pad bank {}", static_cast<char>('A' + i));
        h.text = std::format("The pads play bank {}'s notes (with {}: bank {}).", static_cast<char>('A' + i), pb->shift.empty() ? "Shift" : pb->shift,
                             static_cast<char>('E' + i));
        return h;
      }
      if (control->name == pb->shift) {
        h.kind = InputHelp::Kind::Own;
        h.title = "Pad banks E-H";
        h.text = "Held with a pad bank button: banks E to H.";
        return h;
      }
    }
    if (control->name == profile->soundTurn) {
      h.kind = InputHelp::Kind::Own;
      h.title = "Sounds";
      h.text = "Turns through the selected track's sounds" + (profile->soundPush.empty() ? std::string(".") : std::format("; {} loads the one shown.", profile->soundPush));
      return h;
    }
    if (control->name == profile->soundPush) {
      h.kind = InputHelp::Kind::Own;
      h.title = "Load the sound";
      h.text = std::format("Loads the sound {} turned to, on the selected track.", profile->soundTurn);
      return h;
    }
    if (control->kind == ControllerControl::Kind::Button || control->kind == ControllerControl::Kind::Encoder) {
      h.kind = InputHelp::Kind::Free;
      h.title = "Free";
      h.text = "It does nothing yet (it never plays). A command can be learned onto it in Settings > Commands.";
      return h;
    }
  }
  // It plays: the tracks it reaches as the rig routes it now (key ranges, layers, channels).
  h.kind = InputHelp::Kind::Plays;
  if (played.type() == Type::NoteOn) h.note = played.note();
  Router router;
  std::vector<Routed> out;
  router.route(rig, from, played, out);
  for (const auto& r : out)
    if (!r.track.empty() && !std::ranges::contains(h.tracks, r.track)) h.tracks.push_back(r.track);
  return h;
}

}  // namespace tormix::midi
