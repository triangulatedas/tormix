// App: what the control surfaces show (the mixer's strips, the MIDI tracks, the tape) and what their
// actions do; the MPC's screen in the mixer view.

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cfloat>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "tormix/audio/devices.hpp"
#include "tormix/backends/registry.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/surface/help.hpp"
#include "tormix/surface/mackie.hpp"
#include "tormix/surface/stereo.hpp"
#include "app.hpp"
#include "app_parts.hpp"
#include "midi_view.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

NowPlaying App::mixerScreen() {
  // The MPC's screen in the mixer view: the mix the faders control; the selected channel
  // and its level there (else the mix's own level).
  NowPlaying n;
  n.none = "No channel";
  const auto& model = session().model();
  if (!model || model->mixes.empty()) {
    n.performance = "Mixer";
    n.none = "No mixer";
    return n;
  }
  const auto& m = *model;
  auto& layout = layouts_.forDevice(m.info.id);
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string mixName = mix != m.mixes.end() ? layout.mixLabelFor(*mix) : layout.mix;
  auto level = [&](const std::string& id) {
    const auto* p = session().param(id);
    return p ? formatValue(*p) : std::string("-");
  };
  const int sel = selectedStrip(m, layout);
  const auto* ch = sel ? m.input(sel) : nullptr;
  if (!ch) {
    n.performance = "Mixer";
    n.track = mixName;
    n.sound = level(std::format("mix.{}.level", layout.mix));
    return n;
  }
  n.performance = mixName;
  n.track = stripName(layout, *ch, stripPartner(m, layout, *ch));
  n.sound = level(std::format("mix.{}.input.{}.level", layout.mix, sel));
  if (on(session(), std::format("mix.main.input.{}.mute", sel))) n.sound += "  Mute";
  if (on(session(), std::format("mix.main.input.{}.solo", sel))) n.sound += "  Solo";
  return n;
}

std::string App::auxMix(const DeviceModel& m, const surface::DeviceLayout& layout) {
  // The aux mix on the faders; else the last one shown; else the first ticked one.
  if (layout.mix != "main") return layout.mix;
  if (!layout.lastAux.empty()) return layout.lastAux;
  for (const auto& mix : m.mixes)
    if (layout.activeRoutes.contains(mix.id)) return mix.id;
  return {};
}

namespace {

// The channel whose pan the encoder turns together with `ch`'s, as the pair's width: a pair linked
// on the device. Linked only in Tormix, each channel keeps a pan of its own (as on screen).
const Channel* devicePair(const DeviceModel& m, const surface::DeviceLayout& layout, const Channel& ch) {
  if (!layout.mergeStereo || !ch.stereoPartner || !layout.isVisible(*ch.stereoPartner)) return nullptr;
  return m.input(*ch.stereoPartner);
}

}  // namespace

surface::SurfaceSnapshot App::surfaceSnapshot(const surface::XTouch& unit) {
  surface::SurfaceSnapshot snap;
  snap.page = unit.page();
  using V = surface::SurfaceSnapshot::View;
  snap.view = midiView() ? V::Midi : recorderView() ? V::Recorder : V::Mixer;
  snap.performances = midi_->performanceNames();
  snap.currentPerformance = midi_->currentPerformance();
  for (std::size_t i = 0; i < snap.fLit.size(); ++i) {
    const int n = static_cast<int>(i);
    snap.fLit[i] = snap.view == V::Midi       ? n < static_cast<int>(snap.performances.size())
                   : snap.view == V::Recorder ? false
                                              : n < static_cast<int>(session().scenes().size());
    snap.fCurrent[i] = snap.view == V::Midi && snap.currentPerformance == n;
    snap.slotLit[i] = midi_->soundSlotStored(n);
    snap.slotCurrent[i] = midi_->soundSlotPlaying(n);
  }
  snap.performanceModified = midi_->performanceModified();
  snap.saveLit = snap.view == V::Midi && snap.performanceModified;
  std::tie(snap.soundTrack, snap.soundText) = midi_->selectedSound();
  const auto& model = session().model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  if (model) {
    snap.master = session().getFloat(std::format("mix.{}.level", layout->mix));
    if (snap.view == V::Mixer && layout->mix != "main") snap.view = V::Aux;
    if (snap.view == V::Mixer || snap.view == V::Aux) snap.saveLit = layout->sceneModified && !layout->activeScene.empty();
    if (const auto aux = auxMix(*model, *layout); !aux.empty())
      for (const auto& mix : model->mixes)
        if (mix.id == aux) {
          snap.auxName = layout->mixLabelFor(mix);
          if (const auto* p = session().param(std::format("mix.{}.level", aux))) snap.auxValue = formatValue(*p);
        }
  }
  // By name: positional, a new field slips everything after it (the jog wheel stopped once).
  snap.transport = {.playing = recorder_.playing(),
                    .recording = recorder_.recording(),
                    .armed = recorder_.armed(),
                    .showTime = recorderView() || recorder_.playing(),
                    .position = recorder_.position(),
                    .preRoll = recorder_.preRollLeft(),
                    .loop = recorder_.looping(),
                    .click = recorder_.tempo().click,
                    .jogMovesTape = recorderView()};
  if (recorder_.tempo().bars) {  // the counter in bars: bar, beat, 16th, tick (120 a 16th)
    const auto& tempo = recorder_.tempo();
    const double pos = recorder_.position();
    const auto [bar, beat] = tempo.barBeat(pos);
    const auto mark = tempo.at(pos);
    const int subs = std::max(1, 16 / mark.unit);  // 16ths a beat
    const double inBeat = tempo.beatAt(pos) - std::floor(tempo.beatAt(pos) + 1e-9);
    const double sub = std::max(0.0, inBeat) * subs;
    snap.transport.bars = true;
    snap.transport.bar = bar;
    snap.transport.beat = beat;
    snap.transport.sixteenth = static_cast<int>(sub) + 1;
    snap.transport.tick = static_cast<int>((sub - std::floor(sub)) * 120.0);
  }
  if (snap.page == surface::SurfacePage::MidiTracks && recorderView()) {
    // The master fader: the tape's master.
    const double mdb = recorder_.masterDb();
    snap.master = static_cast<float>(mdb <= -60.0 ? 0.0 : dbToFader(mdb));
    // The recorder's tracks, as its lanes show them: MIDI tracks keep their MIDI strip (volume,
    // encoder); audio tracks get their playback volume and pan. Mute and REC are the tape's.
    const auto midiStrips = midi_->surfaceStrips(unit.encoderMode());
    for (const auto& t : recorder_.surfaceTracks()) {
      surface::SurfaceStrip st;
      if (!t.audio)
        if (auto it = std::ranges::find(midiStrips, t.id, &surface::SurfaceStrip::id); it != midiStrips.end()) st = *it;
      st.id = t.id;
      st.name = t.name;
      st.color = t.color;
      st.mute = t.mute;
      st.solo = false;
      st.record = t.record;
      st.selected = t.selected;
      st.audio = t.audio;
      st.level = t.audio ? std::max(midi_->recorderAudio().level(t.id), midi_->recorderAudio().playLevel(t.id)) : meters_.midiBlink(t.id, midi_->trackActivity(t.id));
      if (t.audio) {
        st.fader = static_cast<float>(t.volumeDb <= -60.0 ? 0.0 : dbToFader(t.volumeDb));
        st.value = t.volumeDb <= -60.0 ? std::string("off") : std::format("{:+.1f}dB", t.volumeDb);
        st.detail = t.source;
        if (unit.encoderMode() == surface::EncoderMode::Pan) {
          const int pct = static_cast<int>(std::lround(t.pan * 100.0));
          st.knob = static_cast<float>((t.pan + 1.0) * 0.5);
          st.knobCentred = true;
          st.knobText = panText(pct);
        }
      }
      snap.strips.push_back(std::move(st));
    }
    return snap;
  }
  if (snap.page == surface::SurfacePage::MidiTracks) {
    snap.strips = midi_->surfaceStrips(unit.encoderMode());
    for (auto& st : snap.strips) {
      st.record = recorder_.recordMarked(st.id);
      st.level = meters_.midiBlink(st.id, midi_->trackActivity(st.id));
    }
    return snap;
  }
  if (!model) return snap;
  const auto& m = *model;
  for (const auto* ch : shownStrips(m, *layout)) {
    const int n = ch->number;
    surface::SurfaceStrip s;
    s.id = std::to_string(n);
    s.selected = n == selectedInput_;
    s.record = recorder_.recordMarked(recordId(m, n));
    const Channel* partner = stripPartner(m, *layout, *ch);
    s.name = stripName(*layout, *ch, partner);
    if (const auto c = channelColor(n)) {
      s.color = *c;
    } else {
      const ImU32 k = kindColor(ch->kind);  // ImGui colours are ABGR
      s.color = ((k & 0xFF) << 16) | (k & 0xFF00) | ((k >> 16) & 0xFF);
    }
    const std::string levelId = std::format("mix.{}.input.{}.level", layout->mix, n);
    if (const auto* p = session().param(levelId)) {
      s.fader = session().getFloat(levelId);
      s.value = formatValue(*p);
    }
    s.mute = on(session(), std::format("mix.main.input.{}.mute", n));
    s.solo = on(session(), std::format("mix.main.input.{}.solo", n));
    s.level = std::max(session().meter(ch->id).value_or(0.0f), partner ? session().meter(partner->id).value_or(0.0f) : 0.0f);
    s.detail = partner ? pairHardwareLabel(ch->hardwareLabel, partner->hardwareLabel) : ch->hardwareLabel;  // "In 5/6"
    // The encoder, in the current mode.
    switch (unit.encoderMode()) {
      case surface::EncoderMode::Pan: {
        const std::string panA = std::format("mix.main.input.{}.pan", n);
        if (const Channel* pair = devicePair(m, *layout, *ch)) {
          if (const auto w = stereoWidth(std::min(n, pair->number), std::max(n, pair->number))) {
            s.knob = *w;
            s.knobText = std::format("W{:.0f}%", static_cast<double>(*w * 100.0f));
          }
        } else if (session().param(panA)) {
          const float p = session().getFloat(panA).value_or(0.5f);
          const int pct = static_cast<int>(std::lround((p - 0.5f) * 200.0f));
          s.knob = p;
          s.knobCentred = true;
          s.knobText = panText(pct);
        }
        break;
      }
      case surface::EncoderMode::Track: {
        const std::string in = std::format("input.{}", n);
        if (const auto* gp = session().param(in + ".gain"); gp && hasPreamp(n, ch->kind)) {
          s.knob = session().getFloat(in + ".gain");
          s.knobText = formatValue(*gp);
        } else if (const auto* tp = session().param(in + ".trim"); tp && hasTrim(n, ch->kind)) {
          s.knob = session().getFloat(in + ".trim");
          s.knobCentred = true;
          s.knobText = formatValue(*tp);
        }
        break;
      }
      case surface::EncoderMode::Send:
        if (const auto* aux = sendAux(m, *layout)) {
          const std::string id = std::format("mix.{}.input.{}.level", aux->id, n);
          if (const auto* p = session().param(id)) {
            s.knob = session().getFloat(id);
            s.knobText = formatValue(*p);
          }
        }
        break;
      default: break;  // INST, PLUG-IN, EQ: nothing on a mixer channel
    }
    snap.strips.push_back(std::move(s));
  }
  return snap;
}

bool App::applyRecorderSurface(const surface::SurfaceAction& a) {
  // A strip in the recorder: true when handled here; false sends it on to the MIDI track (its
  // MIDI volume and encoder). The master fader is the tape's master.
  using K = surface::SurfaceAction::Kind;
  if (a.kind == K::Master) {
    recorder_.setMasterDb(a.value <= 0.0f ? -60.0 : std::clamp(faderToDb(a.value), -60.0, 6.0));
    return true;
  }
  if (a.kind == K::MasterTouch || a.kind == K::MasterRelease) return true;
  const auto tracks = recorder_.surfaceTracks();
  const auto it = std::ranges::find(tracks, a.strip, &RecorderView::SurfaceTrack::id);
  if (it == tracks.end()) return false;
  switch (a.kind) {
    case K::Mute: recorder_.toggleMute(a.strip); return true;
    case K::Solo: recorder_.note("The recorder has no solo: mute the others"); return true;
    case K::Select:
      recorder_.select(a.strip);
      return it->audio;  // a MIDI track is selected in the MIDI view too
    default: break;
  }
  if (!it->audio) return false;
  switch (a.kind) {
    case K::Fader: recorder_.setVolume(a.strip, a.value <= 0.0f ? -60.0 : std::max(-60.0, faderToDb(a.value))); break;
    case K::Encoder:
      if (a.mode == surface::EncoderMode::Pan) recorder_.setPan(a.strip, it->pan + 0.02 * a.delta);
      break;
    case K::EncoderPush:
      if (a.mode == surface::EncoderMode::Pan) recorder_.setPan(a.strip, 0.0);
      break;
    default: break;
  }
  return true;
}

void App::letGo(const std::string& strip) {
  const auto it = held_.find(strip);
  if (it == held_.end()) return;
  if (auto* s = devices_.sessionFor(it->second.backend))
    for (const auto& id : it->second.ids) s->endEdit(id);
  held_.erase(it);
}

// The aux mix's level, by steps.
void App::nudgeAuxLevel(int steps, const DeviceModel& m, const surface::DeviceLayout& layout) {
  const auto aux = auxMix(m, layout);
  if (aux.empty()) return;
  const auto id = std::format("mix.{}.level", aux);
  if (!session().param(id)) return;
  const float v = std::clamp(session().getFloat(id).value_or(0.0f) + 0.01f * static_cast<float>(steps), 0.0f, 1.0f);
  setParam(id, v);
}

void App::recallSceneNumber(int n, const DeviceModel* model, surface::DeviceLayout* layout) {
  const auto& scenes = session().scenes();
  if (!model || !model->caps.scenes) {
    status_ = std::format("F{}: {} has no scenes", n + 1, model ? model->info.name : std::string("no mixer connected"));
  } else if (scenes.empty()) {
    (void)session().requestScenes();  // the list comes as an event
    status_ = "Reading the mixer's scenes ... press again";
  } else if (n < static_cast<int>(scenes.size())) {
    recallScene(*model, *layout, scenes[static_cast<std::size_t>(n)]);
  }
}

// The actions that aren't a channel strip's. False: another.
bool App::applySurfaceGlobal(const surface::SurfaceAction& a, const DeviceModel* model, surface::DeviceLayout* layout) {
  using K = surface::SurfaceAction::Kind;
  switch (a.kind) {
    case K::Command:
      commandFrom_ = CommandFrom::Surface;
      run(a.command, model, layout);
      commandFrom_ = CommandFrom::Other;
      return true;
    case K::WindRelease: recorder_.windRelease(); return true;
    case K::Record:  // a strip's REC: mark its track to record
      if (a.page == surface::SurfacePage::MidiTracks) recorder_.toggleRecordMark(a.strip);
      else if (model && layout) toggleChannelRecord(*model, *layout, std::stoi(a.strip));
      return true;
    // The jog wheel in the recorder: free, half a second a click; in bars, a beat (Shift: finer).
    case K::Scrub: recorder_.jog(a.delta, a.value > 0.5f); return true;
    // ... in zoom mode: around the playhead.
    case K::Zoom: recorder_.zoomBy(std::pow(a.value > 0.5f ? 1.03 : 1.15, a.delta)); return true;
    case K::JogMode:
      recorder_.note(a.value > 1.5f   ? "Jog wheel: the selected track's sound, as you turn (push: the playhead)"
                     : a.value > 0.5f ? "Jog wheel: zoom (ZOOM: the playhead; a keyboard's jog push: sounds)"
                                      : "Jog wheel: the playhead");
      return true;
    case K::SoundBrowse: midi_->browseSelectedSound(a.delta, a.value > 0.5f); return true;
    case K::SoundLoad: midi_->loadSelectedSound(); return true;
    case K::AuxLevel:
      if (model && layout) nudgeAuxLevel(a.delta, *model, *layout);
      return true;
    case K::RecallPerformance: midi_->recallFromSurface(a.delta); return true;
    case K::RecallSlot: status_ = midi_->recallSoundSlot(a.delta); return true;
    case K::StoreSlot: status_ = midi_->storeSoundSlot(a.delta); return true;
    case K::RecallScene: recallSceneNumber(a.delta, model, layout); return true;
    default: return false;
  }
}

// Begins or sets an edit on this value (with its software-linked partner); letGo ends it.
void App::surfaceEdit(const surface::SurfaceAction& a, surface::SurfaceAction::Kind k, float v, const std::string& id,
                      const DeviceModel& m, const surface::DeviceLayout& layout) {
  using K = surface::SurfaceAction::Kind;
  auto ids = surface::linkedTargets(layout, m, id);
  if (k == K::FaderRelease || k == K::MasterRelease) return;
  if (k == K::FaderTouch || k == K::MasterTouch) {
    const std::string strip = k == K::MasterTouch ? std::string{} : a.strip;
    letGo(strip);
    for (const auto& i : ids) session().beginEdit(i);
    held_[strip] = {devices_.focused().backend, std::move(ids)};
    return;
  }
  for (const auto& i : ids) setParam(i, v);
}

// An encoder turned by its steps, or pushed: to `pushTo`.
void App::nudge(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                const std::string& id, float step, float pushTo) {
  using K = surface::SurfaceAction::Kind;
  if (!session().param(id)) return;
  const float v = a.kind == K::EncoderPush
                      ? pushTo
                      : std::clamp(session().getFloat(id).value_or(0.0f) + step * static_cast<float>(a.delta), 0.0f, 1.0f);
  for (const auto& i : surface::linkedTargets(layout, m, id)) setParam(i, v);
}

void App::encoderPan(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                     const Channel& channel) {
  const bool push = a.kind == surface::SurfaceAction::Kind::EncoderPush;
  const int ch = channel.number;
  const Channel* partner = devicePair(m, layout, channel);
  const std::string panA = std::format("mix.main.input.{}.pan", ch);
  if (!partner) {
    if (session().param(panA)) {
      const float v = push ? 0.5f : std::clamp(session().getFloat(panA).value_or(0.5f) + 0.01f * static_cast<float>(a.delta), 0.0f, 1.0f);
      setParam(panA, v);
    }
    return;
  }
  const int first = std::min(ch, partner->number), second = std::max(ch, partner->number);
  if (const auto now = stereoWidth(first, second))
    setStereoWidth(first, second, push ? 1.0f : std::clamp(*now + 0.02f * static_cast<float>(a.delta), 0.0f, 1.0f));
}

void App::encoderTrack(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                       const Channel& channel) {
  const bool push = a.kind == surface::SurfaceAction::Kind::EncoderPush;
  const int ch = channel.number;
  const std::string in = std::format("input.{}", ch);
  if (hasPreamp(ch, channel.kind)) {
    if (!push) setParam(in + ".gain", std::clamp(session().getFloat(in + ".gain").value_or(0.0f) +
                                                               static_cast<float>(a.delta) / 150.0f, 0.0f, 1.0f));
  } else if (hasTrim(ch, channel.kind)) {
    nudge(a, m, layout, in + ".trim", 1.0f / 96.0f, 0.5f);  // trim: push = 0 dB
  }
}

void App::encoderSend(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                      const Channel& channel) {
  const bool push = a.kind == surface::SurfaceAction::Kind::EncoderPush;
  const auto routes = activeRoutes(m, layout);
  if (push) {  // next aux
    if (routes.empty()) return;
    auto it = std::ranges::find_if(routes, [&](const Mix* x) { return x->id == sendAux_; });
    sendAux_ = (it == routes.end() || it + 1 == routes.end()) ? routes.front()->id : (*(it + 1))->id;
    status_ = std::format("X-Touch sends to {}", sendAux(m, layout)->label);
    return;
  }
  if (const auto* aux = sendAux(m, layout)) nudge(a, m, layout, std::format("mix.{}.input.{}.level", aux->id, channel.number), 0.01f, 0.0f);
}

void App::applyEncoder(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout) {
  const auto* channel = m.input(std::stoi(a.strip));
  if (!channel) return;
  switch (a.mode) {
    case surface::EncoderMode::Pan: encoderPan(a, m, layout, *channel); break;
    case surface::EncoderMode::Track: encoderTrack(a, m, layout, *channel); break;
    case surface::EncoderMode::Send: encoderSend(a, m, layout, *channel); break;
    default: break;
  }
}

void App::applySurface(const surface::SurfaceAction& a) {
  using K = surface::SurfaceAction::Kind;
  if (a.kind == K::MasterRelease) letGo({});
  if (a.kind == K::FaderRelease && a.page == surface::SurfacePage::Inputs) letGo(a.strip);
  const auto& model = session().model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  if (applySurfaceGlobal(a, model ? &*model : nullptr, layout)) return;
  if (a.page == surface::SurfacePage::MidiTracks && recorderView() && applyRecorderSurface(a)) return;
  if (!model) {
    if (a.page == surface::SurfacePage::MidiTracks) midi_->applySurface(a);
    return;
  }
  const auto& m = *model;
  switch (a.kind) {
    case K::Master:
    case K::MasterTouch:
    case K::MasterRelease: surfaceEdit(a, a.kind, a.value, std::format("mix.{}.level", layout->mix), m, *layout); return;
    default: break;
  }
  if (a.page == surface::SurfacePage::MidiTracks) {
    midi_->applySurface(a);
    return;
  }
  const std::string n = a.strip;
  switch (a.kind) {
    case K::Fader:
    case K::FaderTouch:
    case K::FaderRelease: surfaceEdit(a, a.kind, a.value, std::format("mix.{}.input.{}.level", layout->mix, n), m, *layout); break;
    case K::Mute:
    case K::Solo: {
      const std::string id = std::format("mix.main.input.{}.{}", n, a.kind == K::Mute ? "mute" : "solo");
      surfaceEdit(a, K::Fader, on(session(), id) ? 0.0f : 1.0f, id, m, *layout);
      break;
    }
    case K::Encoder:
    case K::EncoderPush: applyEncoder(a, m, *layout); break;
    case K::Select: selectedInput_ = std::stoi(n); break;
    default: break;
  }
}

const Mix* App::sendAux(const DeviceModel& m, const surface::DeviceLayout& layout) {
  const auto routes = activeRoutes(m, layout);
  if (routes.empty()) return nullptr;
  for (const auto* r : routes)
    if (r->id == sendAux_) return r;
  // Not chosen yet (or no longer used): the aux last shown on the faders, else the first.
  for (const auto* r : routes)
    if (r->id == layout.lastAux) {
      sendAux_ = r->id;
      return r;
    }
  sendAux_ = routes.front()->id;
  return routes.front();
}

void App::updateSurface() {
  // Everything below works on session(): point it at the controller's device meanwhile.
  const DeviceSet::FocusOn focusOn(devices_, devices_.controllerDevice());
  // While a firmware update is sent (it may be the X-Touch's own), send it nothing.
  if (midi_ && midi_->updatingFirmware()) return;
  surfaces_.update({
      .now = platform::steadySeconds(),
      .appPage = midiView() || recorderView() ? surface::SurfacePage::MidiTracks : surface::SurfacePage::Inputs,
      .status = [this](std::string text) { status_ = std::move(text); },
      .explaining = [this] { return help_.isOpen(); },
      .explain = [this](const std::string& port, const surface::XTouch& unit, const midi::Message& msg) { explainSurface(port, unit, msg); },
      .apply = [this](const surface::SurfaceAction& a) { applySurface(a); },
      .snapshot = [this](const surface::XTouch& unit) { return surfaceSnapshot(unit); },
  });
  while (!held_.empty() && !surfaces_.anyConnected()) letGo(std::string(held_.begin()->first));  // unplugged with a hand on it
  midi_->setSurfaceRanges(surfaces_.trackRanges());
}

void App::explainSurface(const std::string& port, const surface::XTouch& unit, const midi::Message& msg) {
  auto h = surface::explainSurface(unit, msg);
  if (!h) return;
  bool learned = false;
  if (h->free)  // a free button may have a command learned onto it
    if (const auto* t = midi_->triggerOn(port, msg))
      if (const auto* info = surface::commandInfo(t->command)) {
        h->title = std::string(info->label);
        h->text = std::string(info->description);
        h->command = info->command;
        h->free = false;
        learned = true;
      }
  std::string device(unit.model().name);
  if (const auto cut = device.find(" ("); cut != std::string::npos) device.resize(cut);
  help_.add({ui::Icon::Controller, device, h->control, h->title, h->text, h->other, h->views,
             keyTextFor(layouts_.shortcuts, h->command), h->free ? "free" : learned ? "learned" : "built-in"});
}

}  // namespace tormix::desktop
