#include "tormix/surface/help.hpp"

#include <cctype>
#include <format>
#include <utility>
#include <vector>

#include "tormix/surface/mackie.hpp"

namespace tormix::surface {

namespace note = mackie::note;

std::string mackieButtonName(int n) {
  auto strip = [&](int base, const char* name) -> std::string {
    return n >= base && n < base + mackie::kStrips ? std::format("{} {}", name, n - base + 1) : std::string();
  };
  for (const auto& [base, name] : {std::pair{note::Rec, "REC"}, {note::Solo, "SOLO"}, {note::Mute, "MUTE"}, {note::Select, "SELECT"}})
    if (auto s = strip(base, name); !s.empty()) return s;
  if (n >= note::EncoderPush && n < note::EncoderPush + mackie::kStrips) return std::format("Encoder {} (push)", n - note::EncoderPush + 1);
  if (n >= note::F1 && n < note::F1 + 8) return std::format("F{}", n - note::F1 + 1);
  switch (n) {
    case note::AssignTrack: return "TRACK";
    case note::AssignSend: return "SEND";
    case note::AssignPan: return "PAN/SURROUND";
    case note::AssignPlugin: return "PLUG-IN";
    case note::AssignEq: return "EQ";
    case note::AssignInst: return "INST";
    case note::BankLeft: return "FADER BANK <";
    case note::BankRight: return "FADER BANK >";
    case note::ChannelLeft: return "CHANNEL <";
    case note::ChannelRight: return "CHANNEL >";
    case note::Flip: return "FLIP";
    case note::GlobalView: return "GLOBAL VIEW";
    case note::NameValue: return "NAME/VALUE";
    case note::SmpteBeats: return "SMPTE/BEATS";
    case note::MidiTracks: return "MIDI TRACKS";
    case note::Inputs: return "INPUTS";
    case note::AudioTracks: return "AUDIO TRACKS";
    case note::AudioInst: return "AUDIO INST";
    case note::Aux: return "AUX";
    case note::Buses: return "BUSES";
    case note::Outputs: return "OUTPUTS";
    case note::User: return "USER";
    case note::Shift: return "SHIFT";
    case note::Option: return "OPTION";
    case note::Control: return "CONTROL";
    case note::Alt: return "ALT";
    case note::Read: return "READ/OFF";
    case note::Write: return "WRITE";
    case note::Trim: return "TRIM";
    case note::Touch: return "TOUCH";
    case note::Latch: return "LATCH";
    case note::Group: return "GROUP";
    case note::Save: return "SAVE";
    case note::Undo: return "UNDO";
    case note::Cancel: return "CANCEL";
    case note::Enter: return "ENTER";
    case note::Marker: return "MARKER";
    case note::Nudge: return "NUDGE";
    case note::Cycle: return "CYCLE";
    case note::Drop: return "DROP";
    case note::Replace: return "REPLACE";
    case note::Click: return "CLICK";
    case note::TransportSolo: return "SOLO (transport)";
    case note::Rewind: return "<< (rewind)";
    case note::Forward: return ">> (forward)";
    case note::Stop: return "STOP";
    case note::Play: return "PLAY";
    case note::Record: return "RECORD";
    case note::Up: return "Up arrow";
    case note::Down: return "Down arrow";
    case note::Left: return "Left arrow";
    case note::Right: return "Right arrow";
    case note::Zoom: return "ZOOM";
    case note::Scrub: return "SCRUB";
    default: return std::format("Button (note {})", n);
  }
}

namespace {

struct Said {
  Said(std::string t, std::string x, std::optional<Command> c = std::nullopt) : title(std::move(t)), text(std::move(x)), command(c) {}
  std::string title, text;
  std::optional<Command> command;
};

const SurfaceStrip* stripById(const SurfaceSnapshot& s, const std::string& id) {
  for (const auto& st : s.strips)
    if (st.id == id) return &st;
  return nullptr;
}

std::string nameOf(const SurfaceSnapshot& s, const std::string& id) {
  const auto* st = stripById(s, id);
  return st && !st->name.empty() ? st->name : id;
}

// What the encoders do in a mode, on a page (docs/XTOUCH_PLAN.md, "Encoders").
Said encoderSaid(SurfacePage page, EncoderMode mode, const std::string& name) {
  const std::string who = name.empty() ? std::string("each strip") : name;
  const auto modeName = std::string(XTouch::modeName(mode));
  if (page == SurfacePage::Inputs) switch (mode) {
      case EncoderMode::Pan: return {std::format("Pan: {}", who), std::format("Pans {} (on a stereo pair: its width). Push: back to the centre.", who)};
      case EncoderMode::Track: return {std::format("Gain: {}", who), std::format("Sets {}'s input gain (trim on digital inputs). Push: trim back to 0 dB.", who)};
      case EncoderMode::Send: return {std::format("Send: {}", who), std::format("Sets {}'s send to the chosen aux mix. Push: the next aux mix.", who)};
      default: break;
    }
  else switch (mode) {
      case EncoderMode::Pan: return {std::format("Pan: {}", who), std::format("Pans the MIDI track {} (CC 10). Push: back to the centre.", who)};
      case EncoderMode::Track: return {std::format("Transpose: {}", who), std::format("Transposes the MIDI track {}. Push: back to 0.", who)};
      case EncoderMode::Inst: return {std::format("Sound: {}", who), std::format("Turns through {}'s sounds. Push: loads the one shown.", who)};
      case EncoderMode::Plugin: return {std::format("Velocity: {}", who), std::format("Sets how {} answers to how hard you play. Push: back to linear.", who)};
      default: break;
    }
  return {std::format("{}: nothing here", modeName), std::format("In the {} mode the encoders do nothing on this page.", modeName)};
}

// What an action does, in words.
std::optional<Said> said(const SurfaceAction& a, const XTouch& unit) {
  using K = SurfaceAction::Kind;
  const auto& snap = unit.lastSnapshot();
  const bool tracks = a.page == SurfacePage::MidiTracks;
  const std::string who = a.strip.empty() ? std::string() : nameOf(snap, a.strip);
  switch (a.kind) {
    case K::Command:
      if (const auto* info = commandInfo(a.command)) return Said{std::string(info->label), std::string(info->description), a.command};
      return std::nullopt;
    case K::Fader:
    case K::FaderTouch:
      if (tracks) return Said{std::format("Volume: {}", who), std::format("Sets the MIDI track {}'s volume (CC 7; a software instrument's own level).", who)};
      return Said{std::format("Level: {}", who), std::format("Sets {}'s level in the mix the faders show (Main L/R or an aux mix; FLIP switches).", who)};
    case K::Master:
    case K::MasterTouch:
      return Said{"Master level", snap.view == SurfaceSnapshot::View::Recorder ? "Sets the recorder's master: every audio track's playback."
                                                                              : "Sets the level of the mix the faders show (Main L/R or the aux mix)."};
    case K::Mute: return Said{std::format("Mute: {}", who), std::format("Mutes {}; again: unmutes.", who)};
    case K::Solo: return Said{std::format("Solo: {}", who), std::format("Solo on {}: only the soloed ones are heard; again: off.", who)};
    case K::Select: return Said{std::format("Select: {}", who), std::format("Selects {} in the app (its settings show).", who)};
    case K::Record:
      return Said{std::format("Record mark: {}", who), std::format("Marks {} to record (or not): RECORD then records on the marked tracks.", who)};
    case K::Encoder:
    case K::EncoderPush: return encoderSaid(a.page, a.mode, who);
    case K::RecallPerformance: {
      const auto i = static_cast<std::size_t>(a.delta);
      const std::string name = i < snap.performances.size() ? snap.performances[i] : std::string();
      return Said{std::format("Performance {}{}{}", a.delta + 1, name.empty() ? "" : ": ", name),
                  "Loads this performance: its tracks, sounds and levels."};
    }
    case K::RecallScene: return Said{std::format("Scene {}", a.delta + 1), std::format("Recalls the interface's scene {}.", a.delta + 1)};
    case K::RecallSlot:
      return Said{std::format("Sound slot {}", a.delta + 1),
                  a.value > 0.5f ? std::format("Puts the sound stored in slot {} on the selected track only.", a.delta + 1)
                                 : std::format("Puts the sounds stored in slot {} on the tracks.", a.delta + 1)};
    case K::StoreSlot:
      return Said{std::format("Store in sound slot {}", a.delta + 1), "Stores the tracks' sounds in this slot; the same again empties it."};
    case K::SoundBrowse:
      return Said{snap.soundTrack.empty() ? std::string("Sounds") : std::format("Sounds: {}", snap.soundTrack),
                  "Turns through the selected track's sounds; the push loads the one shown."};
    case K::SoundLoad: return Said{"Load the sound", "Loads the sound the jog wheel turned to, on the selected track."};
    case K::Scrub: return Said{"Playhead", "Moves the recorder's playhead (with Shift: finer)."};
    case K::Zoom: return Said{"Zoom", "Zooms the recorder in and out around the playhead (with Shift: finer)."};
    case K::JogZoom: return Said{"Jog wheel: playhead or zoom", "Switches the jog wheel between moving the playhead and zooming."};
    case K::AuxLevel:
      return Said{snap.auxName.empty() ? std::string("Aux level") : std::format("Aux level: {}", snap.auxName),
                  "Sets the level of the aux mix FLIP shows."};
    default: return std::nullopt;
  }
}

std::optional<Said> firstSaid(const std::vector<SurfaceAction>& actions, const XTouch& unit) {
  for (const auto& a : actions)
    if (auto s = said(a, unit)) return s;
  return std::nullopt;
}

// Buttons the surface handles by itself (no action for the app): what they change.
std::optional<Said> ownSaid(int meant, const XTouch& unit) {
  const auto& model = unit.model();
  const auto page = unit.page();
  auto modeOf = [](int n) {
    switch (n) {
      case note::AssignTrack: return EncoderMode::Track;
      case note::AssignSend: return EncoderMode::Send;
      case note::AssignInst: return EncoderMode::Inst;
      case note::AssignPlugin: return EncoderMode::Plugin;
      case note::AssignEq: return EncoderMode::Eq;
      default: return EncoderMode::Pan;
    }
  };
  if (model.modeButtons && (meant == note::Left || meant == note::Right))
    return Said{meant == note::Right ? "Encoders: the next mode" : "Encoders: the previous mode",
                "Changes what the encoders do: pan, transpose, velocity ... (the display says which)."};
  switch (meant) {
    case note::AssignPan:
    case note::AssignTrack:
    case note::AssignSend:
    case note::AssignInst:
    case note::AssignPlugin:
    case note::AssignEq: {
      const auto mode = modeOf(meant);
      auto s = encoderSaid(page, mode, "");
      return Said{std::format("Encoders: {}", XTouch::modeName(mode)), "What all 8 encoders do from now on. " + s.text};
    }
    case note::BankLeft:
    case note::BankRight:
      return Said{meant == note::BankLeft ? "Faders: 8 strips left" : "Faders: 8 strips right", "Moves the faders along by 8 channels or tracks."};
    case note::ChannelLeft:
    case note::ChannelRight:
      return Said{meant == note::ChannelLeft ? "Faders: one strip left" : "Faders: one strip right", "Moves the faders along by one channel or track."};
    case note::GlobalView: return Said{"Faders follow the app", "The faders show what the window shows: the mixer's channels or the MIDI tracks."};
    case note::NameValue: return Said{"Names or values", "The scribble strips' bottom line shows the values, or the names (sounds, inputs)."};
    case note::Cancel: return Said{"Stop browsing", "Stops browsing the setlist with the jog wheel."};
    case note::Enter: return Said{"Load the browsed performance", "After turning the jog wheel through the setlist: loads the performance shown."};
    case note::Zoom: return Said{"Zoom (in the recorder)", "In the recorder the jog wheel then zooms instead of moving the playhead."};
    case note::Shift: return Said{"Shift", "Hold it with another button for that button's second meaning (press one now to see it)."};
    case note::Option: return Said{"Option", "Hold it with F1-F8 in the recorder: a sound slot for the selected track only."};
    default: break;
  }
  if (const auto use = xtouchButtonUse(meant); !use.empty()) {
    std::string t(use);
    t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
    return Said{t, ""};
  }
  return std::nullopt;
}

midi::Message noteMsg(int n, bool down) { return midi::Message::noteOn(1, n, down ? 127 : 0); }

std::vector<SurfaceAction> run(XTouch u, const std::vector<midi::Message>& msgs) {
  std::vector<SurfaceAction> out;
  for (const auto& m : msgs) {
    auto a = u.handle(m);
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}

}  // namespace

std::optional<SurfaceHelp> explainSurface(const XTouch& unit, const midi::Message& m) {
  const auto& model = unit.model();
  const bool auxEncoder = model.auxEncoder && m.bytes.size() == 3 && m.bytes[0] == 0xB0 && m.bytes[1] == 24;
  const auto e = mackie::decode(m);
  if (!e && !auxEncoder) return std::nullopt;
  using K = mackie::Event::Kind;
  SurfaceHelp h;
  auto fill = [&](const Said& s) {
    h.title = s.title;
    h.text = s.text;
    h.command = s.command;
  };
  if (auxEncoder) {
    h.control = "Encoder 9";
    if (auto s = firstSaid(run(unit, {m}), unit)) fill(*s);
    else return std::nullopt;
    return h;
  }
  if ((e->kind == K::Button || e->kind == K::Touch) && !e->down) return std::nullopt;
  if (e->kind == K::Touch && !model.touch) return std::nullopt;

  if (e->kind != K::Button) {
    const bool master = (e->kind == K::Fader || e->kind == K::Touch) && e->index == mackie::kMaster;
    h.control = master                ? std::string("Master fader")
                : e->kind == K::Jog     ? std::string("Jog wheel")
                : e->kind == K::Encoder ? std::format("Encoder {}", e->index + 1)
                                        : std::format("Fader {}", e->index + 1);
    if (auto s = firstSaid(run(unit, {m}), unit)) {
      fill(*s);
      if (e->kind == K::Jog && unit.lastSnapshot().transport.jogMovesTape) h.other = "ZOOM switches it between the playhead and zooming.";
    } else if (e->kind == K::Jog) {
      h.title = "Browse the setlist";
      h.text = "Turns through the performances; ENTER loads the one shown, CANCEL goes back.";
    } else if (e->kind == K::Encoder) {
      fill(encoderSaid(unit.page(), unit.encoderMode(), ""));
      h.text = "No strip on this encoder on this page. " + h.text;
    } else {
      h.title = "Nothing on this page";
      h.text = "No channel or track on this fader here: FADER BANK moves the faders along.";
    }
    return h;
  }

  // A button: pressed and let go on a copy of the surface, with Shift up and with it down.
  const int sent = e->index;
  const auto label = model.labelOf(sent);
  h.control = label.empty() ? mackieButtonName(sent) : std::string(label);
  const auto meant = model.button(sent);
  if (!meant || *meant < 0) {
    h.free = true;
    h.title = "Free";
    h.text = "Tormix leaves this button alone. A command can be learned onto it in Settings > Commands.";
    return h;
  }
  const std::vector<midi::Message> press{noteMsg(sent, true), noteMsg(sent, false)};
  const auto shiftSent = model.light(note::Shift);
  auto withShift = [&](bool down) {
    std::vector<midi::Message> msgs;
    if (shiftSent && *meant != note::Shift) msgs.push_back(noteMsg(*shiftSent, down));
    msgs.insert(msgs.end(), press.begin(), press.end());
    return run(unit, msgs);
  };
  const bool shiftNow = unit.shiftHeld() && *meant != note::Shift;
  const auto mine = firstSaid(withShift(shiftNow), unit);
  if (mine) fill(*mine);
  else if (auto own = ownSaid(*meant, unit)) fill(*own);
  else {
    h.free = true;
    h.title = "Free";
    h.text = "Tormix leaves this button alone. A command can be learned onto it in Settings > Commands.";
    return h;
  }
  if (shiftSent && *meant != note::Shift && *meant != note::Option)
    if (const auto other = firstSaid(withShift(!shiftNow), unit); other && other->title != h.title) {
      h.other = std::format("{} Shift: {}", shiftNow ? "Without" : "With", other->title);
      h.otherCommand = other->command;
    }
  if (*meant >= note::F1 && *meant < note::F1 + 8)
    h.views = std::format("Mixer: scene {0}. MIDI view: performance {0}. Recorder: sound slot {0} (SHIFT stores, OPTION: the selected track only).",
                          *meant - note::F1 + 1);
  return h;
}

}  // namespace tormix::surface
