#include "tormix/midi/router.hpp"

#include <algorithm>
#include <cmath>

namespace tormix::midi {

namespace {

bool passes(const PassFilter& p, Type t) {
  switch (t) {
    case Type::NoteOn:
    case Type::NoteOff: return p.notes;
    case Type::PolyAftertouch:
    case Type::ChannelAftertouch: return p.aftertouch;
    case Type::ControlChange: return p.cc;
    case Type::ProgramChange: return p.program;
    case Type::PitchBend: return p.pitchBend;
    case Type::SysEx: return p.sysex;
    case Type::Invalid: return false;
    default: return p.realtime;  // clock, transport, song position, time code ...
  }
}

int outChannel(const Track& t, int inChannel) { return t.outChannel > 0 ? t.outChannel : inChannel; }

// Appends unless the same message to the same sink was already produced by this call
// (two layered tracks on one module and channel must not double clock or CCs).
void emit(std::vector<Routed>& out, std::size_t from, Sink sink, Message m, const std::string& track = {}) {
  for (auto i = from; i < out.size(); ++i)
    if (out[i].sink == sink && out[i].msg.bytes == m.bytes) return;
  out.push_back({std::move(sink), std::move(m), track});
}

}  // namespace

int Router::sounding(const Sink& sink, int ch, int note) const {
  return static_cast<int>(std::ranges::count_if(held_, [&](const Held& h) {
    return h.sink == sink && h.outChannel == ch && h.outNote == note;
  }));
}

Router::Controls& Router::controls(const std::string& track, const Sink& sink, int ch) {
  auto it = std::ranges::find_if(controls_, [&](const Controls& c) {
    return c.track == track && c.sink == sink && c.channel == ch;
  });
  if (it != controls_.end()) return *it;
  return controls_.emplace_back(Controls{.track = track, .sink = sink, .channel = ch});
}

void Router::route(const Rig& rig, const PortRef& from, const Message& m, std::vector<Routed>& out) {
  const auto type = m.type();
  if (type == Type::Invalid) return;
  if (rig.isPerformanceSwitch(from, m)) return;  // for switching performances, not for the modules
  if (type == Type::NoteOff) {
    noteOff(from, m.channel(), m.note(), m.velocity(), out);
    return;
  }
  const std::size_t start = out.size();
  // Pedal up also reaches tracks that held the pedal down but no longer play (another
  // track was selected meanwhile), or their notes would sustain for ever.
  if (type == Type::ControlChange && m.controller() == 64 && m.value() < 64) {
    for (auto& c : controls_) {
      const auto* t = rig.track(c.track);
      if (!c.sustain || (t && rig.plays(*t))) continue;
      c.sustain = false;
      emit(out, start, c.sink, Message::cc(c.channel, 64, 0), c.track);
    }
  }
  // So does the wheel, for a track it bent: it would stay out of tune.
  if (type == Type::PitchBend) {
    for (auto& c : controls_) {
      const auto* t = rig.track(c.track);
      if (!c.bent || c.from != from || (t && rig.plays(*t))) continue;
      c.bent = m.pitchBend() != 0;
      emit(out, start, c.sink, Message::pitchBend(c.channel, m.pitchBend()), c.track);
    }
  }
  for (const auto& t : rig.tracks) {
    if (!rig.plays(t) || t.out.none() || !rig.sourceContains(t.in, from) || !passes(t.pass, type)) continue;
    // Never back into the device it came from: a module with MIDI Thru on would loop.
    if (t.out.isPort() && from == t.out.port) continue;
    if (m.isChannel() && t.inChannel > 0 && t.inChannel != m.channel()) continue;

    if (!m.isChannel()) {  // sysex, clock, transport: no channel to change
      emit(out, start, t.out, m, t.id);
      continue;
    }
    const int ch = outChannel(t, m.channel());
    Message o = m;
    o.setChannel(ch);
    switch (type) {
      case Type::NoteOn: {
        if (m.note() < t.lowNote || m.note() > t.highNote) continue;
        const int note = m.note() + t.transpose;
        if (note < 0 || note > 127) continue;
        // Already sounding on this module and channel (two layered tracks on one part, or
        // another key transposed onto it): don't start it twice. The module would get two
        // Note Ons and, as noteOff sends one Note Off for the last key up, keep one ringing.
        // The same key again with no release between (drum pads, some sequencers): played
        // again (off, then on), still held once.
        const bool again = std::ranges::any_of(held_, [&](const Held& h) {
          return h.from == from && h.inChannel == m.channel() && h.inNote == m.note() && h.track == t.id;
        });
        if (again) {
          // Another layer on this module and channel restarted it already for this press:
          // once is enough (else each layer's own Note On would stack a voice).
          const bool restarted = std::ranges::any_of(out.begin() + static_cast<std::ptrdiff_t>(start), out.end(),
                                                     [&](const Routed& r) {
                                                       return r.sink == t.out && r.msg.isNoteOn() && r.msg.channel() == ch &&
                                                              r.msg.note() == note;
                                                     });
          if (restarted) continue;
          emit(out, start, t.out, Message::noteOff(ch, note), t.id);
        } else {
          const bool sounding = this->sounding(t.out, ch, note) > 0;
          held_.push_back({from, m.channel(), m.note(), t.id, t.out, ch, note});
          if (sounding) continue;
        }
        o = Message::noteOn(ch, note, velocityOut(t, m.velocity()));
        break;
      }
      case Type::PolyAftertouch: {
        if (m.note() < t.lowNote || m.note() > t.highNote) continue;
        const int note = m.note() + t.transpose;
        if (note < 0 || note > 127) continue;
        o.bytes[1] = static_cast<std::uint8_t>(note);
        break;
      }
      case Type::ControlChange:
        if (m.controller() == 64) {
          auto& c = controls(t.id, t.out, ch);
          c.sustain = m.value() >= 64;
          c.from = from;
        }
        break;
      case Type::PitchBend: {
        auto& c = controls(t.id, t.out, ch);
        c.bent = m.pitchBend() != 0;
        c.from = from;
        break;
      }
      default: break;
    }
    o.time = m.time;
    emit(out, start, t.out, std::move(o), t.id);
  }
}

void Router::noteOff(const PortRef& from, int ch, int note, int velocity, std::vector<Routed>& out) {
  // Goes to what the Note On produced, whatever the rig says now. An output note held
  // by another key or layer keeps sounding until the last one lets go.
  for (std::size_t i = held_.size(); i-- > 0;) {
    if (held_[i].from != from || held_[i].inChannel != ch || held_[i].inNote != note) continue;
    const Held h = held_[i];
    held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(i));
    if (sounding(h.sink, h.outChannel, h.outNote) == 0)
      out.push_back({h.sink, Message::noteOff(h.outChannel, h.outNote, velocity), h.track});
  }
}

void Router::release(const std::vector<std::size_t>& heldIdx, std::vector<std::size_t> ctlIdx, std::vector<Routed>& out) {
  // Notes first (highest index first so the others stay valid), then pedal and bend.
  for (auto it = heldIdx.rbegin(); it != heldIdx.rend(); ++it) {
    const Held h = held_[*it];
    held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(*it));
    if (sounding(h.sink, h.outChannel, h.outNote) == 0)
      out.push_back({h.sink, Message::noteOff(h.outChannel, h.outNote), h.track});
  }
  std::ranges::sort(ctlIdx);
  std::vector<Controls> released;
  for (auto it = ctlIdx.rbegin(); it != ctlIdx.rend(); ++it) {
    released.push_back(controls_[*it]);
    controls_.erase(controls_.begin() + static_cast<std::ptrdiff_t>(*it));
  }
  for (const auto& c : released) {
    auto others = [&](bool Controls::*flag) {
      return std::ranges::any_of(controls_, [&](const Controls& x) {
        return x.sink == c.sink && x.channel == c.channel && x.*flag;
      });
    };
    if (c.sustain && !others(&Controls::sustain)) emit(out, 0, c.sink, Message::cc(c.channel, 64, 0), c.track);
    if (c.bent && !others(&Controls::bent)) emit(out, 0, c.sink, Message::pitchBend(c.channel, 0), c.track);
  }
}

void Router::rigChanged(const Rig& before, const Rig& after, std::vector<Routed>& out) {
  // Does a track, as it is now, still produce output on this sink and channel?
  auto stillRoutes = [&](const std::string& id, const Sink& sink, int channel) -> const Track* {
    const auto* t = after.track(id);
    if (!t || !after.playsIgnoringSelection(*t) || t->out != sink) return nullptr;
    if (t->outChannel > 0 ? t->outChannel != channel : (t->inChannel > 0 && t->inChannel != channel)) return nullptr;
    return t;
  };
  std::vector<std::size_t> heldIdx, ctlIdx;
  for (std::size_t i = 0; i < held_.size(); ++i) {
    const auto& h = held_[i];
    const auto* t = stillRoutes(h.track, h.sink, h.outChannel);
    if (!t || !after.sourceContains(t->in, h.from) || (t->inChannel > 0 && t->inChannel != h.inChannel))
      heldIdx.push_back(i);
  }
  for (std::size_t i = 0; i < controls_.size(); ++i)
    if (!stillRoutes(controls_[i].track, controls_[i].sink, controls_[i].channel)) ctlIdx.push_back(i);
  release(heldIdx, std::move(ctlIdx), out);

  for (const auto& t : after.tracks) {
    if (!t.enabled) continue;
    const auto* old = before.track(t.id);
    const auto* profile = after.profile(t.profile);
    if (!old || !old->enabled || old->out != t.out || setupChannel(*old) != setupChannel(t) ||
        old->profile != t.profile) {
      setup(t, profile, out);
      continue;
    }
    Track changed = t;  // only what differs from before; -1 = don't send
    if (old->bankMsb == t.bankMsb && old->bankLsb == t.bankLsb && old->program == t.program && old->scene == t.scene) {
      changed.bankMsb = changed.bankLsb = changed.program = -1;
      changed.scene = -1;
    }
    if (old->volume == t.volume) changed.volume = -1;
    if (old->pan == t.pan) changed.pan = -1;
    setup(changed, profile, out);
  }
}

void Router::setup(const Track& t, const InstrumentProfile* profile, std::vector<Routed>& out) {
  if (!t.enabled || t.out.none()) return;  // no output: nothing to set up
  const int ch = setupChannel(t);
  // A scene (Studio Set) is loaded on the module's control channel and replaces the
  // track's own program: its parts already have their sounds.
  const bool scene = profile && t.scene >= 0 && t.scene < profile->scenes.count;
  if (scene) {
    const auto& s = profile->scenes;
    if (s.bankMsb >= 0) out.push_back({t.out, Message::cc(s.channel, 0, s.bankMsb)});
    if (s.bankLsb >= 0) out.push_back({t.out, Message::cc(s.channel, 32, s.bankLsb)});
    out.push_back({t.out, Message::programChange(s.channel, t.scene)});
  }
  const bool program = !scene && t.program >= 0 && (!profile || profile->programChange);
  // Bank select only together with a program change: on its own it does nothing.
  // The track's own sound carries its id: the recorder records a sound chosen while recording.
  if (program && t.bankMsb >= 0 && (!profile || profile->sendsBankMsb()))
    out.push_back({t.out, Message::cc(ch, 0, t.bankMsb), t.id});
  if (program && t.bankLsb >= 0 && (!profile || profile->sendsBankLsb()))
    out.push_back({t.out, Message::cc(ch, 32, t.bankLsb), t.id});
  if (program) out.push_back({t.out, Message::programChange(ch, t.program), t.id});
  if (t.volume >= 0 && (!profile || profile->volumeCc)) out.push_back({t.out, Message::cc(ch, 7, t.volume)});
  if (t.pan >= 0 && (!profile || profile->panCc)) out.push_back({t.out, Message::cc(ch, 10, t.pan)});
}

std::vector<Routed> Router::released(const std::vector<Routed>& sent) {
  auto out = sent;
  std::erase_if(out, [](const Routed& r) {
    return r.msg.type() == Type::ProgramChange ||
           (r.msg.type() == Type::ControlChange && (r.msg.controller() == 0 || r.msg.controller() == 32));
  });
  return out;
}

void Router::releaseAll(std::vector<Routed>& out) {
  std::vector<std::size_t> heldIdx(held_.size()), ctlIdx(controls_.size());
  for (std::size_t i = 0; i < heldIdx.size(); ++i) heldIdx[i] = i;
  for (std::size_t i = 0; i < ctlIdx.size(); ++i) ctlIdx[i] = i;
  release(heldIdx, std::move(ctlIdx), out);
}

void Router::panic(const std::vector<Sink>& sinks, std::vector<Routed>& out) {
  for (const auto& s : sinks) {
    for (int ch = 1; ch <= 16; ++ch) {
      out.push_back({s, Message::cc(ch, 64, 0)});
      out.push_back({s, Message::cc(ch, 123, 0)});  // All Notes Off
      out.push_back({s, Message::cc(ch, 120, 0)});  // All Sound Off
      out.push_back({s, Message::pitchBend(ch, 0)});
    }
  }
  held_.clear();
  controls_.clear();
}

void Router::releaseFrom(const PortRef& from, std::vector<Routed>& out) {
  std::vector<std::size_t> heldIdx, ctlIdx;
  for (std::size_t i = 0; i < held_.size(); ++i)
    if (held_[i].from == from) heldIdx.push_back(i);
  for (std::size_t i = 0; i < controls_.size(); ++i)
    if (controls_[i].from == from && (controls_[i].sustain || controls_[i].bent)) ctlIdx.push_back(i);
  release(heldIdx, std::move(ctlIdx), out);
}

void Router::forgetSink(const Sink& sink) {
  std::erase_if(held_, [&](const Held& h) { return h.sink == sink; });
  std::erase_if(controls_, [&](const Controls& c) { return c.sink == sink; });
}

}  // namespace tormix::midi
