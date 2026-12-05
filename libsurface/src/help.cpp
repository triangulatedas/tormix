#include "tormix/surface/help.hpp"

#include <algorithm>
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

// What the encoders do in a mode, on a page (docs/CONTROLLERS.md, "Encoders").
Said encoderSaid(SurfacePage page, EncoderMode mode, const std::string& name) {
  const std::string who = name.empty() ? std::string("each strip") : name;
  const auto modeName = std::string(XTouch::modeName(mode));
  if (page == SurfacePage::Inputs) switch (mode) {
      case EncoderMode::Pan:
        return {std::format("Pan: {}", who), std::format("Pans {} (on a stereo pair: its width). Push: back to the centre (a pair: full width).", who)};
      case EncoderMode::Track:
        return {std::format("Gain: {}", who),
                std::format("Sets {}'s input gain (trim on digital inputs). Push: trim back to 0 dB; the gain stays as it is.", who)};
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
// `who` names the strip where the snapshot can't (a page the app doesn't show).
std::optional<Said> said(const SurfaceAction& a, const XTouch& unit, const std::string& whoElse = {}) {
  using K = SurfaceAction::Kind;
  const auto& snap = unit.lastSnapshot();
  const bool tracks = a.page == SurfacePage::MidiTracks;
  const std::string who = !whoElse.empty() ? whoElse : a.strip.empty() ? std::string() : nameOf(snap, a.strip);
  // The recorder: no solo; an audio track has its playback volume and pan only.
  const bool recorder = snap.view == SurfaceSnapshot::View::Recorder && tracks;
  const auto* strip = a.strip.empty() ? nullptr : stripById(snap, a.strip);
  if (recorder && a.kind == K::Solo) return Said{"Solo: not in the recorder", "The recorder has no solo: mute the other tracks instead."};
  if (recorder && strip && strip->audio) switch (a.kind) {
      case K::Fader:
      case K::FaderTouch: return Said{std::format("Volume: {}", who), std::format("Sets the audio track {}'s playback volume.", who)};
      case K::Encoder:
      case K::EncoderPush:
        if (a.mode == EncoderMode::Pan) return Said{std::format("Pan: {}", who), std::format("Pans the audio track {}'s playback. Push: back to the centre.", who)};
        return Said{std::format("{}: nothing here", XTouch::modeName(a.mode)), "On an audio track the encoders only pan (PAN)."};
      default: break;
    }
  const bool slotsHere = unit.model().selectSlots && (snap.view == SurfaceSnapshot::View::Midi || snap.view == SurfaceSnapshot::View::Recorder);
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
    case K::Select:
      return Said{std::format("Select: {}", who),
                  std::format("Selects {} in the app (its settings show).{}", who,
                              slotsHere ? " Held a second: the select buttons become the selected track's 8 sound slots." : "")};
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
    case K::RecallScene: return Said{std::format("Scene {}", a.delta + 1), std::format("Recalls the interface's scene {}: its mix and the channels it shows.", a.delta + 1)};
    case K::RecallSlot:
      return Said{std::format("Sound slot {}", a.delta + 1),
                  std::format("Puts the selected track's sound from slot {} on it. Each track has 8; a performance keeps them. "
                              "SAVE, then a slot: stores a sound there. Held a second: back to selecting tracks.",
                              a.delta + 1)};
    case K::StoreSlot:
      return Said{std::format("Store in sound slot {}", a.delta + 1), "Stores the selected track's sound in this slot; the same again empties it."};
    case K::SoundBrowse:
      return Said{snap.soundTrack.empty() ? std::string("Sounds") : std::format("Sounds: {}", snap.soundTrack),
                  "Turns through the selected track's sounds; the push loads the one shown."};
    case K::SoundLoad: return Said{"Load the sound", "Loads the sound the jog wheel turned to, on the selected track."};
    case K::Scrub: return Said{"Playhead", "Moves the recorder's playhead (with Shift: finer)."};
    case K::Zoom: return Said{"Zoom", "Zooms the recorder in and out around the playhead (with Shift: finer)."};
    case K::JogMode:
      return Said{"Jog wheel: playhead, zoom or sound",
                  "Switches what the jog wheel does in the recorder. ZOOM: the playhead or zooming. A keyboard's jog push: the playhead, zooming, then the selected track's sound (it changes as you turn)."};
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
  // In slot mode, SAVE waits for the slot to store in (the next select button).
  if (meant == note::Save && unit.selectsAreSlots())
    return Said{"Store a sound in a slot",
                "Then press a slot (a select button) within 4 seconds: the selected track's sound is stored there; the same sound again empties it."};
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
    case note::GlobalView:
      return Said{"Faders follow the app",
                  "Always on: the faders show what the window shows (the mixer's channels, the MIDI tracks or the recorder's tracks). "
                  "Pressing it changes nothing."};
    case note::NameValue: return Said{"Names or values", "The scribble strips' bottom line shows the values, or the names (sounds, inputs)."};
    case note::Cancel: return Said{"Stop browsing", "Stops browsing the setlist with the jog wheel."};
    case note::Enter: return Said{"Load the browsed performance", "After turning the jog wheel through the setlist: loads the performance shown."};
    case note::Zoom: return Said{"Zoom (in the recorder)", "In the recorder the jog wheel then zooms instead of moving the playhead."};
    case note::Shift: return Said{"Shift", "Hold it with another button for that button's second meaning (press one now to see it)."};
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

namespace {

// What one message means on `u` as it stands: the title and text, and with Shift.
struct Meaning {
  std::string title, text, other;
  std::optional<Command> command, otherCommand;
  bool free = false;
};

constexpr const char* kFreeText = "Tormix leaves this button alone. A command can be learned onto it in Settings > Commands.";

// A strip control on a page the app doesn't show (another view, GLOBAL VIEW on): no strip
// names there, so it says which strip.
std::optional<Said> stripElsewhere(const XTouch& u, const mackie::Event& e, int meant) {
  if (u.lastSnapshot().page == u.page()) return std::nullopt;
  using K = SurfaceAction::Kind;
  using E = mackie::Event::Kind;
  std::optional<K> kind;
  int strip = e.index;
  if (e.kind == E::Fader && e.index < mackie::kStrips) kind = K::Fader;
  else if (e.kind == E::Touch && e.index < mackie::kStrips) kind = K::FaderTouch;
  else if (e.kind == E::Encoder) kind = K::Encoder;
  else if (e.kind == E::Button && meant >= 0 && meant < note::EncoderPush + mackie::kStrips) {
    strip = meant % mackie::kStrips;
    kind = meant < note::Solo ? K::Record : meant < note::Mute ? K::Solo : meant < note::Select ? K::Mute : meant < note::EncoderPush ? K::Select : K::EncoderPush;
  }
  if (!kind) return std::nullopt;
  SurfaceAction a{*kind, u.page(), {}};
  a.mode = u.encoderMode();
  const bool tracks = u.page() == SurfacePage::MidiTracks;
  return said(a, u, std::format("the {} on strip {}", tracks ? "MIDI track" : "channel", strip + 1));
}

std::optional<Meaning> meaningOn(const XTouch& u, const midi::Message& m, const std::optional<mackie::Event>& e, bool auxEncoder) {
  Meaning r;
  auto fill = [&](const Said& s) {
    r.title = s.title;
    r.text = s.text;
    r.command = s.command;
  };
  if (auxEncoder) {
    if (auto s = firstSaid(run(u, {m}), u)) fill(*s);
    else return std::nullopt;
    return r;
  }
  using K = mackie::Event::Kind;
  if (e->kind != K::Button) {
    if (auto s = firstSaid(run(u, {m}), u)) {
      fill(*s);
      if (e->kind == K::Jog && u.lastSnapshot().transport.jogMovesTape) r.other = "ZOOM switches it between the playhead and zooming; a keyboard's jog push also to the selected track's sound.";
    } else if (auto o = stripElsewhere(u, *e, -1)) {
      fill(*o);
    } else if (e->kind == K::Jog) {
      r.title = "Browse the setlist";
      r.text = "Turns through the performances; ENTER loads the one shown, CANCEL goes back.";
    } else if (e->kind == K::Encoder) {
      fill(encoderSaid(u.page(), u.encoderMode(), ""));
      r.text = "No strip on this encoder on this page. " + r.text;
    } else {
      r.title = "Nothing on this page";
      r.text = "No channel or track on this fader here: FADER BANK moves the faders along.";
    }
    return r;
  }
  // A button: pressed and let go on a copy of the surface, with Shift up and with it down.
  const auto& model = u.model();
  const int sent = e->index;
  const auto meant = model.button(sent);
  if (!meant || *meant < 0) {
    r.free = true;
    r.title = "Free";
    r.text = kFreeText;
    return r;
  }
  const std::vector<midi::Message> press{noteMsg(sent, true), noteMsg(sent, false)};
  const auto shiftSent = model.light(note::Shift);
  auto withShift = [&](bool down) {
    std::vector<midi::Message> msgs;
    if (shiftSent && *meant != note::Shift) msgs.push_back(noteMsg(*shiftSent, down));
    msgs.insert(msgs.end(), press.begin(), press.end());
    return run(u, msgs);
  };
  const bool fKey = *meant >= note::F1 && *meant < note::F1 + 8;
  const int f = *meant - note::F1 + 1;
  const auto view = u.lastSnapshot().view;
  const bool shiftNow = u.shiftHeld() && *meant != note::Shift;
  if (const auto mine = firstSaid(withShift(shiftNow), u)) fill(*mine);
  else if (auto o = stripElsewhere(u, *e, *meant)) fill(*o);
  else if (fKey && view == SurfaceSnapshot::View::Midi) {
    r.title = std::format("Performance {}: none yet", f);
    r.text = std::format("Loads performance {} of the setlist, once there is one.", f);
  } else if (auto own = !(fKey && view == SurfaceSnapshot::View::Recorder) ? ownSaid(*meant, u) : std::nullopt) fill(*own);
  else {  // F1-F8 in the recorder: nothing (the sound slots are a KeyLab's select buttons)
    r.free = true;
    r.title = "Free";
    r.text = kFreeText;
    return r;
  }
  if (shiftSent && *meant != note::Shift && *meant != note::Option)
    if (const auto other = firstSaid(withShift(!shiftNow), u); other && other->title != r.title) {
      r.other = std::format("{} Shift: {}", shiftNow ? "Without" : "With", other->title);
      r.otherCommand = other->command;
    }
  return r;
}

}  // namespace

std::optional<SurfaceHelp> explainSurface(const XTouch& unit, const midi::Message& m) {
  const auto& model = unit.model();
  const bool auxEncoder = model.auxEncoder && m.bytes.size() == 3 && m.bytes[0] == 0xB0 && m.bytes[1] == 24;
  const auto e = mackie::decode(m);
  if (!e && !auxEncoder) return std::nullopt;
  using K = mackie::Event::Kind;
  SurfaceHelp h;
  if (auxEncoder) h.control = "Encoder 9";
  else {
    if ((e->kind == K::Button || e->kind == K::Touch) && !e->down) return std::nullopt;
    if (e->kind == K::Touch && !model.touch) return std::nullopt;
    const bool master = (e->kind == K::Fader || e->kind == K::Touch) && e->index == mackie::kMaster;
    if (e->kind == K::Button) {
      const auto label = model.labelOf(e->index);
      h.control = label.empty() ? mackieButtonName(e->index) : std::string(label);
    } else
      h.control = master                ? std::string("Master fader")
                  : e->kind == K::Jog     ? std::string("Jog wheel")
                  : e->kind == K::Encoder ? std::format("Encoder {}", e->index + 1)
                                          : std::format("Fader {}", e->index + 1);
  }
  const auto now = meaningOn(unit, m, e, auxEncoder);
  if (!now) return std::nullopt;
  h.title = now->title;
  h.text = now->text;
  h.other = now->other;
  h.command = now->command;
  h.otherCommand = now->otherCommand;
  h.free = now->free;
  if (h.free) return h;

  // The other views: the same press on a copy of the unit as if the app showed them. Listed
  // only where something differs; the open view first.
  using V = SurfaceSnapshot::View;
  const V open = unit.lastSnapshot().view == V::Aux ? V::Mixer : unit.lastSnapshot().view;
  std::vector<SurfaceHelp::InView> views;
  bool differs = false;
  const std::pair<V, const char*> all[] = {{V::Mixer, "Mixer"}, {V::Midi, "MIDI"}, {V::Recorder, "Recorder"}};
  for (const auto& [v, name] : all) {
    if (v == open) {
      views.push_back({name, now->title, now->text, now->other, true});
      continue;
    }
    XTouch copy = unit;
    copy.viewAs(v);
    const auto there = meaningOn(copy, m, e, auxEncoder);
    if (!there) continue;
    if (there->free) views.push_back({name, "Nothing", "Does nothing in this view.", "", false});
    else views.push_back({name, there->title, there->text, there->other, false});
    differs = differs || views.back().title != now->title || views.back().other != now->other;
  }
  if (differs) {
    std::ranges::stable_partition(views, &SurfaceHelp::InView::current);
    h.views = std::move(views);
  }
  return h;
}

}  // namespace tormix::surface
