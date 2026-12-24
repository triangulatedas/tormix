#include "tormix/surface/xtouch.hpp"
#include "tormix/platform/levels.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace tormix::surface {

std::string_view XTouch::modeName(EncoderMode m) {
  switch (m) {
    case EncoderMode::Pan: return "Pan";
    case EncoderMode::Track: return "Track";
    case EncoderMode::Send: return "Send";
    case EncoderMode::Inst: return "Sound";
    case EncoderMode::Plugin: return "Plug-in";
    case EncoderMode::Eq: return "EQ";
  }
  return {};
}

const SurfaceModel* surfaceModel(std::string_view id) {
  for (const auto& m : kSurfaceModels)
    if (m.id == id) return &m;
  return nullptr;
}

std::string_view xtouchButtonUse(int n) {
  using namespace mackie::note;
  if (n >= Rec && n < Rec + 8) return "record on its track";
  if (n >= Solo && n < Solo + 8) return "solo on its strip";
  if (n >= Mute && n < Mute + 8) return "mute on its strip";
  if (n >= Select && n < Select + 8) return "select on its strip";
  if (n >= EncoderPush && n < EncoderPush + 8) return "its encoder's push";
  if (n >= F1 && n < F1 + 8) return "mixer: a scene; MIDI: a performance; recorder: nothing";
  switch (n) {
    case AssignTrack: case AssignSend: case AssignPan: case AssignPlugin: case AssignEq: case AssignInst: return "what the encoders do";
    case BankLeft: case BankRight: case ChannelLeft: case ChannelRight: return "moving the faders along";
    case Flip: return "mixer: the faders on Main L/R or the last aux mix";
    case GlobalView: return "the faders follow the app";
    case MidiTracks: case Inputs: case Aux: case AudioTracks: return "the app's view (MIDI, mixer, aux mix, recorder)";
    case NameValue: return "what the scribble strips show";
    case Shift: return "Shift";
    case Save: return "save: mixer the scene, MIDI the performance, recorder the reel";
    case Cancel: case Enter: return "browsing the setlist";
    case Rewind: return "wind back (with Shift: the previous performance)";
    case Forward: return "wind forward (with Shift: the next performance)";
    case Stop: return "stop; stopped: back to the start (with Shift: panic)";
    case Play: return "play; again: pause";
    case Record: return "record (with Shift: ARMED)";
    case Drop: return "punch in / out";
    case PunchIn: return "punch in";
    case PunchOut: return "punch out";
    case Marker: return "the left marker (with Shift: the right one)";
    case Cycle: return "loop between the markers";
    case Click: return "the click (metronome) on/off";
    case SmpteBeats: return "the recorder in seconds or in bars";
    case Undo: return "undo the last take";
    case Zoom: return "the jog wheel: playhead or zoom (in the recorder)";
    default: return "";
  }
}

namespace {

namespace note = mackie::note;

// A short label for 7 characters: as is when it fits, else without spaces and vowels
// after the first letter ("Strings Pad" -> "StrngsP").
std::string fit7(const std::string& s) {
  if (s.size() <= 7) return s;
  std::string out;
  for (std::size_t i = 0; i < s.size() && out.size() < 7; ++i) {
    const char c = s[i];
    if (c == ' ') continue;
    const bool vowel = std::string_view("aeiouAEIOU").find(c) != std::string_view::npos;
    if (i > 0 && vowel && s.size() - i > 7 - out.size()) continue;
    out += c;
  }
  return out;
}

// Arturia's display (KeyLab mkII): two lines of 16 characters. Not in Arturia's manuals;
// the message Arturia's own Cubase and Bitwig scripts send, checked live 2026-12-01.
// A KeyLab mkII button's colour (0-127 each), as Arturia's own DAW scripts send it: select
// buttons 1-8 are 0x22-0x29. Not in Arturia's manuals; the user approved trying it (2026-12-02).
midi::Message arturiaColor(int button, std::uint32_t rgb) {
  midi::Message m;
  m.bytes = {0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x02, 0x00, 0x16, static_cast<std::uint8_t>(button),
             static_cast<std::uint8_t>(((rgb >> 16) & 0xFF) >> 1), static_cast<std::uint8_t>(((rgb >> 8) & 0xFF) >> 1),
             static_cast<std::uint8_t>((rgb & 0xFF) >> 1), 0xF7};
  return m;
}

midi::Message arturiaLcd(const std::string& top, const std::string& bottom) {
  std::vector<std::uint8_t> b{0xF0, 0x00, 0x20, 0x6B, 0x7F, 0x42, 0x04, 0x00, 0x60, 0x01};
  auto line = [&](const std::string& t) {
    for (const char c : t.substr(0, 16)) b.push_back(c >= 0x20 && c < 0x7F ? static_cast<std::uint8_t>(c) : '?');
    b.push_back(0x00);
  };
  line(top);
  b.push_back(0x02);
  line(bottom);
  b.push_back(0xF7);
  midi::Message m;
  m.bytes = std::move(b);
  return m;
}

}  // namespace

int XTouch::shownCount() const {
  const int total = static_cast<int>(last_.page == page() ? last_.strips.size() : 0);
  return std::clamp(total - bankStart(), 0, mackie::kStrips);
}

void XTouch::moveBank(int by) {
  auto& b = bank_[pageIndex()];
  const int total = last_.page == page() ? static_cast<int>(last_.strips.size()) : 0;
  // Pages of 8 (1-8, 9-16 ...: the last one may be short), or a step at a time up to the
  // last 8.
  const int lastPage = total > 0 ? (total - 1) / mackie::kStrips * mackie::kStrips : 0;
  b = std::clamp(b + by, 0, std::max({0, total - mackie::kStrips, lastPage}));
}

bool* XTouch::slotModeHere() {
  using V = SurfaceSnapshot::View;
  return last_.view == V::Midi ? &slotMode_[0] : last_.view == V::Recorder ? &slotMode_[1] : nullptr;
}

bool XTouch::selectsAreSlots() const {
  using V = SurfaceSnapshot::View;
  return model_.selectSlots && (last_.view == V::Midi ? slotMode_[0] : last_.view == V::Recorder && slotMode_[1]);
}

void XTouch::fKey(int i, bool store, std::vector<SurfaceAction>& out) const {
  // F1-F8 do what fits the app's view: the mixer's scenes, the MIDI view's performances (in
  // setlist order); nothing in the recorder. (The sound slots are a KeyLab's select buttons.)
  const SurfacePage pg = page();
  auto act = [&](SurfaceAction::Kind k, float value = 0.0f) {
    out.push_back({k, pg, {}, value});
    out.back().delta = i;
  };
  using V = SurfaceSnapshot::View;
  switch (last_.view) {
    case V::Mixer:
    case V::Aux: act(SurfaceAction::Kind::RecallScene); break;
    case V::Midi:
      // Not with SHIFT: that stores a sound slot in the recorder, and a performance loaded by
      // mistake replaces the tracks.
      if (!store && i < static_cast<int>(last_.performances.size())) act(SurfaceAction::Kind::RecallPerformance);
      break;
    case V::Recorder: break;
  }
}

// The app's strip at fader position i, if the last snapshot is of the current page.
const SurfaceStrip* XTouch::stripAt(int i) const {
  if (last_.page != page()) return nullptr;
  const auto idx = static_cast<std::size_t>(bankStart() + i);
  return i >= 0 && i < mackie::kStrips && idx < last_.strips.size() ? &last_.strips[idx] : nullptr;
}

std::vector<SurfaceAction> XTouch::handle(const midi::Message& m) {
  std::vector<SurfaceAction> out;
  if (model_.auxEncoder && m.bytes.size() == 3 && m.bytes[0] == 0xB0 && m.bytes[1] == 24) {
    const int v = m.bytes[2] & 0x3F;  // Mackie encoder format: 1.. = right, 65.. = left
    if (v == 0) return out;
    out.push_back({SurfaceAction::Kind::AuxLevel, page(), {}});
    out.back().delta = (m.bytes[2] & 0x40) ? -v : v;
    auxUntil_ = now_ + 2.0;
    modeUntil_ = soundUntil_ = 0;
    return out;
  }
  auto e = mackie::decode(m);
  if (!e) return out;
  using K = mackie::Event::Kind;
  if (e->kind == K::Touch && !model_.touch) return out;
  if (e->kind == K::Button) {
    const auto meant = model_.button(e->index);
    if (!meant || *meant < 0) return out;
    e->index = *meant;
  }
  if ((e->kind == K::Fader || e->kind == K::Encoder) && e->index < mackie::kStrips) {
    focus_ = e->index;
    focusFader_ = e->kind == K::Fader;
    focusUntil_ = now_ + 2.0;
  }
  switch (e->kind) {
    case K::Fader: handleFader(*e, out); break;
    case K::Touch: handleTouch(*e, out); break;
    case K::Button: handleButton(*e, out); break;
    case K::Encoder:
      if (const auto* st = stripAt(e->index)) {
        out.push_back({SurfaceAction::Kind::Encoder, page(), st->id});
        out.back().delta = e->delta;
        out.back().mode = mode_;
      }
      break;
    case K::Jog: handleJog(e->delta, out); break;
  }
  return out;
}

void XTouch::handleFader(const mackie::Event& e, std::vector<SurfaceAction>& out) {
  const auto i = static_cast<std::size_t>(std::clamp(e.index, 0, mackie::kMaster));
  handUntil_[i] = now_ + kHandHold;
  handAt_[i] = e.value;
  if (e.index < mackie::kStrips) faderValueUntil_[static_cast<std::size_t>(e.index)] = now_ + 1.5;  // show the level while it moves
  if (e.index == mackie::kMaster) out.push_back({SurfaceAction::Kind::Master, page(), {}, e.value});
  else if (const auto* s = stripAt(e.index); s && s->fader) out.push_back({SurfaceAction::Kind::Fader, page(), s->id, e.value});
}

void XTouch::handleTouch(const mackie::Event& e, std::vector<SurfaceAction>& out) {
  const auto i = static_cast<std::size_t>(std::clamp(e.index, 0, mackie::kMaster));
  handUntil_[i] = now_ + kHandHold;
  // When a touch ends, tell the unit where the hand left the fader at once, or its motor
  // drives it back to the last position sent. (A fader that reports no touch gets it once
  // it has been still: sending while it moves makes the motor drag against the hand.)
  if (!e.down && handAt_[i]) {
    pending_.push_back(mackie::fader(e.index, *handAt_[i]));
    shown_.fader[i] = static_cast<int>(std::lround(*handAt_[i] * 1000.0f));
    handLeft_[i] = true;
    handAt_[i].reset();
  }
  if (e.index > mackie::kMaster) return;
  touched_[i] = e.down;
  if (e.index == mackie::kMaster) {
    out.push_back({e.down ? SurfaceAction::Kind::MasterTouch : SurfaceAction::Kind::MasterRelease, page(), {}});
    return;
  }
  auto& held = touchedStrip_[i];
  if (held) out.push_back({SurfaceAction::Kind::FaderRelease, held->first, held->second});
  held.reset();
  if (const auto* s = stripAt(e.index); e.down && s && s->fader) {
    held.emplace(page(), s->id);
    out.push_back({SurfaceAction::Kind::FaderTouch, page(), s->id});
  }
}

// A select button while they are sound slots: a long press switches (see update()); a short one
// acts when let go (a long one only switches). True: that was all it does.
bool XTouch::handleSlotButton(const mackie::Event& e, std::vector<SurfaceAction>& out) {
  if (!model_.selectSlots || e.index < note::Select || e.index >= note::Select + 8) return false;
  const auto i = static_cast<std::size_t>(e.index - note::Select);
  if (e.down) {
    selectDown_[i] = now_;
    selectSwitched_[i] = false;
    return selectsAreSlots();  // waits for the release
  }
  const bool wasSlot = selectsAreSlots() && !selectSwitched_[i] && selectDown_[i] >= 0;
  selectDown_[i] = -1;
  if (!wasSlot) return true;
  const bool store = now_ < storeUntil_;
  storeUntil_ = 0;
  out.push_back({store ? SurfaceAction::Kind::StoreSlot : SurfaceAction::Kind::RecallSlot, page(), {}});
  out.back().delta = static_cast<int>(i);
  return true;
}

// The buttons that change what the encoders and the jog wheel do, and the jog wheel's push.
bool XTouch::handleModeButton(int n, std::vector<SurfaceAction>& out) {
  const SurfacePage pg = page();
  if (model_.modeButtons && (n == note::Left || n == note::Right)) {
    constexpr int kModes = static_cast<int>(EncoderMode::Eq) + 1;
    do  // with the jog wheel on sounds, the Sound mode would only double it
      mode_ = static_cast<EncoderMode>((static_cast<int>(mode_) + (n == note::Right ? 1 : kModes - 1)) % kModes);
    while (model_.jogSounds && !last_.transport.jogMovesTape && mode_ == EncoderMode::Inst);  // the recorder: its jog wheel is the tape's
    modeUntil_ = now_ + 1.5;
    soundUntil_ = 0;
    return true;
  }
  // In the recorder, ZOOM switches the jog wheel between the playhead and the zoom; a
  // keyboard's jog push goes playhead, zoom, the selected track's sound.
  if (last_.transport.jogMovesTape && (n == note::Zoom || (model_.jogSounds && n == note::Enter))) {
    if (n == note::Zoom) jog_ = jog_ == Jog::Zoom ? Jog::Playhead : Jog::Zoom;
    else jog_ = jog_ == Jog::Playhead ? Jog::Zoom : jog_ == Jog::Zoom ? Jog::Sound : Jog::Playhead;
    out.push_back({SurfaceAction::Kind::JogMode, pg, {}, static_cast<float>(jog_)});
    jogUntil_ = now_ + 1.5;  // the display says which
    modeUntil_ = soundUntil_ = 0;
    return true;
  }
  if (model_.jogSounds && n == note::Enter) {
    out.push_back({SurfaceAction::Kind::SoundLoad, pg, {}});
    soundUntil_ = now_ + 1.5;  // show what was loaded
    return true;
  }
  switch (n) {
    case note::AssignPan: mode_ = EncoderMode::Pan; return true;
    case note::AssignTrack: mode_ = EncoderMode::Track; return true;
    case note::AssignSend: mode_ = EncoderMode::Send; return true;
    case note::AssignInst: mode_ = EncoderMode::Inst; return true;
    case note::AssignPlugin: mode_ = EncoderMode::Plugin; return true;
    case note::AssignEq: mode_ = EncoderMode::Eq; return true;
    default: return false;
  }
}

// Record, mute, solo, select and the encoders' push, on their strips.
void XTouch::handleStripButton(int n, std::vector<SurfaceAction>& out) const {
  auto stripButton = [&](int base, SurfaceAction::Kind k) {
    if (n >= base && n < base + mackie::kStrips)
      if (const auto* s = stripAt(n - base)) out.push_back({k, page(), s->id});
  };
  stripButton(note::Rec, SurfaceAction::Kind::Record);
  stripButton(note::Mute, SurfaceAction::Kind::Mute);
  stripButton(note::Solo, SurfaceAction::Kind::Solo);
  stripButton(note::Select, SurfaceAction::Kind::Select);
  if (n >= note::EncoderPush && n < note::EncoderPush + mackie::kStrips)
    if (const auto* st = stripAt(n - note::EncoderPush)) {
      out.push_back({SurfaceAction::Kind::EncoderPush, page(), st->id});
      out.back().mode = mode_;
    }
}

// The transport; with Shift, what these buttons did before the recorder. False: another button.
bool XTouch::handleTransportButton(int n, std::vector<SurfaceAction>& out) const {
  auto command = [&](Command c) { out.push_back({SurfaceAction::Kind::Command, page(), {}, 0.0f, c}); };
  auto recall = [&](int index) {
    out.push_back({SurfaceAction::Kind::RecallPerformance, page(), {}});
    out.back().delta = index;
  };
  switch (n) {
    case note::Stop:
      command(shift_ ? Command::MidiPanic : Command::TransportStop);
      break;
    case note::Play:  // play; again: pause (stop where it is)
      command(Command::TransportPlay);
      break;
    case note::Record:
      command(shift_ ? Command::TransportArmed : Command::TransportRecord);
      break;
    case note::Drop: command(Command::TransportPunch); break;
    case note::Marker:  // the left marker here; with Shift the right one
      command(shift_ ? Command::TransportMarkerRight : Command::TransportMarkerLeft);
      break;
    case note::Cycle: command(Command::TransportLoop); break;
    case note::Click: command(Command::TransportClick); break;
    case note::SmpteBeats: command(Command::TransportTimeBase); break;
    case note::Undo: command(Command::TransportUndo); break;
    case note::PunchIn: command(Command::TransportPunchIn); break;
    case note::PunchOut: command(Command::TransportPunchOut); break;
    case note::Rewind:  // with OPTION: the marker before; with Shift: the performance before
      if (option_) command(Command::TransportPrevMarker);
      else if (!shift_) command(Command::TransportRewind);
      else if (last_.currentPerformance > 0) recall(last_.currentPerformance - 1);
      break;
    case note::Forward:
      if (option_) command(Command::TransportNextMarker);
      else if (!shift_) command(Command::TransportForward);
      else if (last_.currentPerformance + 1 < static_cast<int>(last_.performances.size())) recall(last_.currentPerformance + 1);
      break;
    default: return false;
  }
  return true;
}

void XTouch::handleButton(const mackie::Event& e, std::vector<SurfaceAction>& out) {
  if (e.index == note::Shift) shift_ = e.down;
  if (e.index == note::Option) option_ = e.down;
  if (!e.down && (e.index == note::Rewind || e.index == note::Forward)) {
    out.push_back({SurfaceAction::Kind::WindRelease, page(), {}});
    return;
  }
  // The KeyLab resets its select buttons' lights by itself (a select press, Live): colour
  // them all again after any button.
  if (model_.arturiaColors) shown_.selectColor = {};
  if (handleSlotButton(e, out) || !e.down) return;
  const int n = e.index;
  if (handleModeButton(n, out)) return;
  if (n >= note::F1 && n < note::F1 + 8) fKey(n - note::F1, shift_, out);
  // In slot mode, Save asks which slot to store in (the next select button).
  if (model_.selectSlots && selectsAreSlots() && n == note::Save) {
    storeUntil_ = now_ + 4.0;
    return;
  }
  handleStripButton(n, out);
  if (handleTransportButton(n, out)) return;
  auto command = [&](Command c) { out.push_back({SurfaceAction::Kind::Command, page(), {}, 0.0f, c}); };
  switch (n) {
    case note::BankLeft: moveBank(-mackie::kStrips); break;
    case note::BankRight: moveBank(mackie::kStrips); break;
    case note::ChannelLeft:
    case note::ChannelRight:
      if (model_.trackButtons) command(n == note::ChannelLeft ? Command::TrackPrev : Command::TrackNext);
      else moveBank(n == note::ChannelLeft ? -1 : 1);
      break;
    // The view buttons switch the app's view; the faders follow it.
    case note::Inputs:
    case note::Aux:
    case note::MidiTracks:
    case note::AudioTracks:
      command(n == note::Inputs ? Command::ShowMixer : n == note::Aux ? Command::ShowAux
              : n == note::MidiTracks ? Command::ShowMidi : Command::ShowRecorder);
      break;
    case note::GlobalView: break;  // the surface always follows the app (lit)
    case note::Flip:  // the mixer's faders only (the MIDI tracks and the recorder have no aux mixes)
      if (last_.view == SurfaceSnapshot::View::Mixer || last_.view == SurfaceSnapshot::View::Aux)
        command(Command::ToggleMainAux);
      break;
    case note::Save: command(Command::Save); break;  // what the view shows
    case note::Enter:
      if (browse_ && *browse_ < static_cast<int>(last_.performances.size())) {
        out.push_back({SurfaceAction::Kind::RecallPerformance, page(), {}});
        out.back().delta = *browse_;
      }
      browse_.reset();
      break;
    case note::Cancel: browse_.reset(); break;
    case note::NameValue: names_ = !names_; break;
    default: break;
  }
}

void XTouch::handleJog(int delta, std::vector<SurfaceAction>& out) {
  const SurfacePage pg = page();
  if (last_.transport.jogMovesTape && jog_ == Jog::Sound) {  // the recorder: the sound, as it turns
    out.push_back({SurfaceAction::Kind::SoundBrowse, pg, {}, 1.0f});
    out.back().delta = delta;
    soundUntil_ = now_ + 4.0;
    return;
  }
  if (last_.transport.jogMovesTape) {  // the recorder: move the playhead, or zoom
    out.push_back({jog_ == Jog::Zoom ? SurfaceAction::Kind::Zoom : SurfaceAction::Kind::Scrub, pg, {}, shift_ ? 1.0f : 0.0f});
    out.back().delta = delta;
    return;
  }
  if (model_.jogSounds) {
    out.push_back({SurfaceAction::Kind::SoundBrowse, pg, {}});
    out.back().delta = delta;
    soundUntil_ = now_ + 4.0;
    modeUntil_ = 0;
    return;
  }
  // Browse the setlist; ENTER recalls, CANCEL (or 8 s without a turn) goes back.
  const int count = static_cast<int>(last_.performances.size());
  if (count == 0) return;
  const int from = browse_ ? *browse_ : std::max(0, last_.currentPerformance);
  browse_ = std::clamp(from + delta, 0, count - 1);
  browseUntil_ = now_ + 8.0;
}

std::vector<midi::Message> XTouch::blank() {
  std::vector<midi::Message> out;
  for (int i = 0; i < mackie::kStrips; ++i) {
    if (model_.display) {
      out.push_back(mackie::scribble(i, false, ""));
      out.push_back(mackie::scribble(i, true, ""));
    }
    if (model_.rings) out.push_back(mackie::ringOff(i));
  }
  if (model_.colors) {
    std::array<mackie::Color, mackie::kStrips> off{};
    out.push_back(mackie::scribbleColors(off));
  }
  if (model_.arturiaLcd) out.push_back(arturiaLcd("", ""));
  if (model_.arturiaColors)
    for (std::size_t i = 0; i < shown_.selectColor.size(); ++i)
      if (shown_.selectColor[i].value_or(0) != 0) out.push_back(arturiaColor(0x22 + static_cast<int>(i), 0));
  for (const auto& [note, on] : shown_.leds)
    if (const auto n = model_.light(note); on && n) out.push_back(mackie::led(*n, false));
  reset();
  return out;
}

void XTouch::reset() {
  greet_ = !greeting_.empty();
  colorRefreshAt_ = -1;  // set at the next update (the time isn't set yet when a unit connects)
  shown_ = {};
  touched_ = {};
  touchedStrip_ = {};
  handUntil_ = {};
  handAt_ = {};
  handLeft_ = {};
  meterSent_ = {};
  meterAgain_ = {};
  pending_.clear();
}

// ---- what the unit shows: only changes are sent ----

void XTouch::sendLed(int note, bool on, std::vector<midi::Message>& out) {
  auto it = shown_.leds.find(note);
  if (it != shown_.leds.end() && it->second == on) return;
  shown_.leds[note] = on;
  if (const auto n = model_.light(note)) {
    out.push_back(mackie::led(*n, on));
    // The KeyLab resets its select buttons to its own lights on a strip's light (record,
    // solo, mute): colour them all again.
    if (model_.arturiaColors && note < note::Select + mackie::kStrips) shown_.selectColor = {};
  }
}

void XTouch::sendFader(int index, std::optional<float> v, std::vector<midi::Message>& out) {
  if (!model_.motors) return;
  const auto i = static_cast<std::size_t>(index);
  if (touched_[i] || now_ < handUntil_[i]) return;  // a hand is on it: don't fight it
  if (auto at = std::exchange(handAt_[i], std::nullopt)) {
    // The hand has just left it (no touch was reported): send where it is, once.
    const int atPos = static_cast<int>(std::lround(*at * 1000.0f));
    if (shown_.fader[i] != atPos) {
      shown_.fader[i] = atPos;
      out.push_back(mackie::fader(index, *at));
    }
    handLeft_[i] = true;
  }
  const float target = v.value_or(0.0f);
  const int pos = static_cast<int>(std::lround(target * 1000.0f));
  if (shown_.fader[i] == pos) return;
  // Where the hand left it, give or take a little (the app rounds levels): leave it there.
  if (handLeft_[i] && shown_.fader[i] && std::abs(*shown_.fader[i] - pos) <= 10) return;
  handLeft_[i] = false;
  shown_.fader[i] = pos;
  out.push_back(mackie::fader(index, v.value_or(0.0f)));
}

void XTouch::sendText(int strip, bool bottom, const std::string& t, std::vector<midi::Message>& out) {
  if (!model_.display) return;
  auto& cur = shown_.text[static_cast<std::size_t>(strip * 2 + (bottom ? 1 : 0))];
  const std::string fitted = fit7(t);
  if (cur == fitted) return;
  cur = fitted;
  out.push_back(mackie::scribble(strip, bottom, fitted));
}

// A newly selected strip outside the bank (Channel < >, the app): the bank moves to show it.
void XTouch::followSelection() {
  if (const auto sel = std::ranges::find_if(last_.strips, &SurfaceStrip::selected); sel != last_.strips.end()) {
    if (sel->id != selectedSeen_) {
      selectedSeen_ = sel->id;
      const int idx = static_cast<int>(sel - last_.strips.begin());
      if (idx < bankStart() || idx >= bankStart() + mackie::kStrips) moveBank(idx / mackie::kStrips * mackie::kStrips - bankStart());
    }
  }
}

// A select button held long: the select buttons switch between tracks and slots.
void XTouch::switchSlots() {
  if (model_.selectSlots)
    for (std::size_t i = 0; i < selectDown_.size(); ++i)
      if (selectDown_[i] >= 0 && !selectSwitched_[i] && now_ - selectDown_[i] >= kLongPress) {
        selectSwitched_[i] = true;
        bool* mode = slotModeHere();
        if (!mode) continue;  // the mixer: channel select only
        *mode = !*mode;
        storeUntil_ = 0;
        slotsUntil_ = now_ + 1.5;
      }
}

// The meter: -60 dB .. 0 dB over its 12 steps. The unit lets a lit meter fall by itself, so a
// level is sent when it rises and repeated while it lasts.
void XTouch::showMeter(int i, const SurfaceStrip* st, std::vector<midi::Message>& out) {
  const auto si = static_cast<std::size_t>(i);
  const float level = st ? st->level : 0.0f;
  const float db = platform::gainToDb(level);
  const int step = std::clamp(static_cast<int>(std::lround((db + 60.0f) / 60.0f * 12.0f)), 0, 12);
  if (step > 0 && (step > meterSent_[si] || now_ >= meterAgain_[si])) {
    out.push_back(mackie::meter(i, static_cast<float>(step) / 12.0f));
    meterAgain_[si] = now_ + kMeterRepeat;
    meterSent_[si] = step;
  } else if (now_ >= meterAgain_[si]) {
    meterSent_[si] = 0;
  }
}

void XTouch::showStrip(int i, const SurfaceStrip* st, std::vector<midi::Message>& out) {
  sendFader(i, st ? st->fader : std::nullopt, out);
  sendLed(note::Rec + i, st && st->record, out);
  sendLed(note::Mute + i, st && st->mute, out);
  sendLed(note::Solo + i, st && st->solo, out);
  // With Arturia's colours, only those: the unit's own on/off would undo them.
  if (!model_.arturiaColors) sendLed(note::Select + i, selectsAreSlots() ? last_.slotLit[static_cast<std::size_t>(i)] : st && st->selected, out);
  sendText(i, false, st ? st->name : std::string{}, out);
  // Bottom line: the encoder's value, or the level while the fader moves.
  std::string bottom;
  if (st) {
    const bool moving = now_ < faderValueUntil_[static_cast<std::size_t>(i)];
    if (moving) bottom = st->fader ? st->value : std::string("no vol");
    else if (names_) bottom = st->detail;
    else if (st->knob) bottom = st->knobText;
    else bottom = st->fader ? st->value : std::string("no vol");
  }
  sendText(i, true, bottom, out);
  // The encoder's ring.
  if (model_.rings) {
    const midi::Message r = st && st->knob ? mackie::ring(i, *st->knob, st->knobCentred) : mackie::ringOff(i);
    auto& cur = shown_.ring[static_cast<std::size_t>(i)];
    if (cur != r.data2()) {
      cur = r.data2();
      out.push_back(r);
    }
  }
  if (model_.meters) showMeter(i, st, out);
}

void XTouch::showSelectColors(std::vector<midi::Message>& out) {
  // The select buttons' colour says what they are: tracks blue (the selected one white:
  // full blue looks deep, a dim one pale, so brightness doesn't tell them apart), slots
  // red-orange (dim when empty). Once more after the greeting: one sent while the display
  // draws is lost.
  // One message at a time: the unit lags when flooded.
  // Again after the greeting (the unit is busy drawing it), then every few seconds: Live
  // resets them and sends nothing Tormix could see.
  if (colorRefreshAt_ < 0) colorRefreshAt_ = now_ + kGreetingSeconds + 0.5;
  if (colorRefreshAt_ > 0 && now_ >= colorRefreshAt_) {
    colorRefreshAt_ = now_ + kColorRefresh;
    shown_.selectColor = {};
  }
  for (std::size_t i = 0; i < 8 && now_ >= colorNextAt_; ++i) {
    const auto idx = static_cast<std::size_t>(bankStart()) + i;
    const SurfaceStrip* st = idx < last_.strips.size() ? &last_.strips[idx] : nullptr;
    // Pure colours: the KeyLab mixes red, green and blue coarsely (orange or a pale blue
    // come out near white). Tracks: blue selected, else red armed to record, else yellow
    // muted, else green; no track there: off. Slots: blue in use, yellow holding a sound,
    // empty off.
    std::uint32_t c = 0;
    if (selectsAreSlots()) c = last_.slotCurrent[i] ? kSelectedColor : last_.slotLit[i] ? kSlotColor : 0u;
    else if (st) c = st->selected ? kSelectedColor : st->record ? kRecordColor : st->mute ? kMutedColor : kTrackColor;
    if (shown_.selectColor[i] == c) continue;
    shown_.selectColor[i] = c;
    out.push_back(arturiaColor(0x22 + static_cast<int>(i), c));
    colorNextAt_ = now_ + 0.03;
  }
}

// Arturia's display, one for the whole unit: what a hand just moved; the performance browsed to;
// otherwise the performance loaded and the selected track (or the page).
std::pair<std::string, std::string> XTouch::lcdLines() const {
  const auto& s = last_;
  auto perfText = [&](int i, bool mark) {
    if (i < 0 || i >= static_cast<int>(s.performances.size())) return std::string("Tormix");
    return std::format("{:02} {}{}", (i + 1) % 100, s.performances[static_cast<std::size_t>(i)], mark ? "*" : "");
  };
  const auto idx = static_cast<std::size_t>(bankStart() + focus_);
  const SurfaceStrip* st = focus_ >= 0 && now_ < focusUntil_ && idx < last_.strips.size() ? &last_.strips[idx] : nullptr;
  if (now_ < greetUntil_) return {"Tormix", greeting_};
  if (now_ < storeUntil_) return {"Store in which", "slot? Press 1-8"};
  if (now_ < slotsUntil_) return {"Select buttons:", selectsAreSlots() ? "sound slots" : "tracks"};
  if (now_ < auxUntil_) return {s.auxName.empty() ? std::string("No aux mix") : s.auxName, s.auxValue};
  if (now_ < jogUntil_ && s.transport.jogMovesTape)
    return {"Jog wheel", jog_ == Jog::Zoom ? "Zoom" : jog_ == Jog::Sound ? "Track sound" : "Playhead"};
  if (now_ < modeUntil_) return {"Encoders", std::string(modeName(mode_))};
  if (now_ < soundUntil_) return {s.soundTrack.empty() ? std::string("No track") : s.soundTrack, s.soundText.empty() ? std::string("no sounds") : s.soundText};
  if (browse_) return {perfText(*browse_, false), "Push to load"};
  if (st && !focusFader_ && st->knob) return {st->name, std::format("{} {}", modeName(mode_), st->knobText)};
  if (st) return {st->name, focusFader_ || !st->knob ? (st->fader ? "Level " + st->value : std::string("no level")) : st->knobText};
  if (s.transport.jogMovesTape) {
    std::pair<std::string, std::string> lines;
    // The recorder: the selected MIDI track and its sound (what the jog's sound mode and the
    // knobs change; an audio track has none); the jog wheel's mode at the right when it isn't
    // on the playhead.
    if (s.soundTrack.empty()) lines = {"Recorder", "No MIDI track"};
    else lines = {s.soundTrack, s.soundText.empty() ? std::string("no sounds") : s.soundText};
    if (jog_ != Jog::Playhead) {
      const std::string tag = jog_ == Jog::Zoom ? "Zoom" : "Snd";
      std::string top = lines.first.substr(0, std::min<std::size_t>(lines.first.size(), 16 - tag.size() - 1));
      top.resize(16 - tag.size(), ' ');
      lines.first = top + tag;
    }
    return lines;
  }
  const auto sel = std::ranges::find_if(last_.strips, &SurfaceStrip::selected);
  return {perfText(s.currentPerformance, s.performanceModified),
           sel != last_.strips.end() ? sel->name : std::string(page() == SurfacePage::Inputs ? "Mixer" : "MIDI tracks")};
}

void XTouch::showLcd(std::vector<midi::Message>& out) {
  const auto lines = lcdLines();
  const bool stale = shown_.lcd && now_ >= lcdSentAt_ + kLcdRefresh;  // the KeyLab may have written over it
  if ((shown_.lcd != lines || stale) && (now_ >= lcdNextAt_ || !shown_.lcd)) {
    shown_.lcd = lines;
    lcdNextAt_ = now_ + kLcdInterval;
    lcdSentAt_ = now_;
    out.push_back(arturiaLcd(lines.first, lines.second));
  }
}

// The 7-segment display: the performance number (dot while browsing) and its name, or the tape's
// position.
void XTouch::showSegments(std::vector<midi::Message>& out) {
  const auto& s = last_;
  const int shownPerf = browse_ ? *browse_ : s.currentPerformance;
  const bool valid = shownPerf >= 0 && shownPerf < static_cast<int>(s.performances.size());
  const std::string num = valid ? std::format("{:02}", (shownPerf + 1) % 100) : std::string("--");
  std::string name = valid ? s.performances[static_cast<std::size_t>(shownPerf)] : std::string{};
  if (!browse_ && s.performanceModified && valid) name = name.substr(0, 9) + "*";
  const bool greeting = now_ < greetUntil_;
  std::vector<midi::Message> seg = mackie::assignmentDisplay(greeting ? "" : num, !greeting && browse_.has_value());
  // The tape's position, like a tape machine's counter: minutes.seconds.tenths.
  const auto& tr = s.transport;
  if (!greeting && !browse_ && tr.preRoll > 0) {
    name = std::format("{:>10}", std::format("-{:.1f}", tr.preRoll));  // to the punch-in: -2.4, where the counter ends
  } else if (!greeting && !browse_ && tr.showTime && tr.bars) {  // bars 3, beats 2, 16ths 2, ticks 3, as Cubase
    name = std::format("{:>3}.{:02}.{:02}.{:03}", std::clamp(tr.bar, -99, 999), tr.beat, tr.sixteenth, tr.tick);
  } else if (!greeting && !browse_ && tr.showTime) {
    const auto tenths = static_cast<long long>(std::max(0.0, tr.position) * 10.0);
    name = std::format("{:>6}.{:02}.{}", tenths / 600, tenths / 10 % 60, tenths % 10);
  }
  auto tc = mackie::timecodeDisplay(greeting ? greeting_ : name);
  seg.insert(seg.end(), tc.begin(), tc.end());
  for (std::size_t k = 0; k < seg.size(); ++k) {
    auto& cur = shown_.segments[k];
    if (cur == seg[k].data2()) continue;
    cur = seg[k].data2();
    out.push_back(seg[k]);
  }
}

std::vector<midi::Message> XTouch::update(const SurfaceSnapshot& s) {
  std::vector<midi::Message> out = std::exchange(pending_, {});
  const bool samePage = s.page == page();
  last_ = s;
  if (!samePage) last_.strips.clear();  // the app hasn't switched yet: show nothing rather than the wrong page
  moveBank(0);                          // keep the bank inside the list (tracks may have been deleted)
  followSelection();
  if (model_.selectSlots) switchSlots();

  std::array<mackie::Color, mackie::kStrips> colors{};
  for (int i = 0; i < mackie::kStrips; ++i) {
    const auto idx = static_cast<std::size_t>(bankStart() + i);
    const SurfaceStrip* st = idx < last_.strips.size() ? &last_.strips[idx] : nullptr;
    showStrip(i, st, out);
    colors[static_cast<std::size_t>(i)] = st ? mackie::nearestColor(st->color) : mackie::Color::Off;
  }
  sendFader(mackie::kMaster, s.master, out);
  if (model_.colors && shown_.colors != colors) {
    shown_.colors = colors;
    out.push_back(mackie::scribbleColors(colors));
  }
  // Which page is on the faders.
  using V = SurfaceSnapshot::View;
  sendLed(note::Inputs, s.view == V::Mixer, out);
  sendLed(note::Aux, s.view == V::Aux, out);
  sendLed(note::MidiTracks, s.view == V::Midi, out);
  sendLed(note::AudioTracks, s.view == V::Recorder, out);
  sendLed(note::GlobalView, true, out);
  // The master section: performances on F1-F8, SAVE lit with unsaved changes, NAME/VALUE.
  if (browse_ && now_ >= browseUntil_) browse_.reset();
  // The F keys: the current performance in the MIDI view; else what's there.
  for (std::size_t i = 0; i < 8; ++i)
    sendLed(note::F1 + static_cast<int>(i), s.view == SurfaceSnapshot::View::Midi ? s.fCurrent[i] : s.fLit[i], out);
  if (model_.arturiaColors) showSelectColors(out);
  sendLed(note::Save, s.saveLit, out);
  sendLed(note::NameValue, names_, out);
  if (std::exchange(greet_, false)) greetUntil_ = now_ + kGreetingSeconds;
  if (model_.arturiaLcd) showLcd(out);
  if (model_.sevenSegment) showSegments(out);
  // The transport: PLAY while playing, REC while recording, REC blinking while ARMED.
  sendLed(note::Play, s.transport.playing, out);
  sendLed(note::Record, s.transport.recording || (s.transport.armed && std::fmod(now_, 1.0) < 0.5), out);
  sendLed(note::Zoom, s.transport.jogMovesTape && jog_ == Jog::Zoom, out);
  sendLed(note::Cycle, s.transport.loop, out);
  sendLed(note::Click, s.transport.click, out);
  sendLed(note::LedSmpte, s.transport.showTime && !s.transport.bars, out);
  sendLed(note::LedBeats, s.transport.showTime && s.transport.bars, out);
  // Which encoder mode.
  sendLed(note::AssignPan, mode_ == EncoderMode::Pan, out);
  sendLed(note::AssignTrack, mode_ == EncoderMode::Track, out);
  sendLed(note::AssignSend, mode_ == EncoderMode::Send, out);
  sendLed(note::AssignInst, mode_ == EncoderMode::Inst, out);
  sendLed(note::AssignPlugin, mode_ == EncoderMode::Plugin, out);
  sendLed(note::AssignEq, mode_ == EncoderMode::Eq, out);
  return out;
}

}  // namespace tormix::surface
