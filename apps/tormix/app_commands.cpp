// App: the commands (keys, learned MIDI triggers, surface buttons) and the mixer's selected channel.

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

int App::selectedStrip(const DeviceModel& m, const surface::DeviceLayout& layout) {
  // Only a channel that is shown as a strip (the first of a pair) counts.
  for (const auto* ch : shownStrips(m, layout))
    if (ch->number == selectedInput_) return selectedInput_;
  return selectedInput_ = 0;
}

void App::stepInput(const DeviceModel& m, const surface::DeviceLayout& layout, int by) {
  const auto strips = shownStrips(m, layout);
  if (strips.empty()) return;
  const auto it = std::ranges::find(strips, selectedStrip(m, layout), &Channel::number);
  const int n = static_cast<int>(strips.size());
  const int i = it == strips.end() ? (by > 0 ? 0 : n - 1) : std::clamp(static_cast<int>(it - strips.begin()) + by, 0, n - 1);
  selectedInput_ = strips[static_cast<std::size_t>(i)]->number;
}

void App::toggleSelectedInput(const DeviceModel& m, const surface::DeviceLayout& layout, const char* what) {
  const int n = selectedStrip(m, layout);
  if (!n) {
    status_ = "Select a channel first: click its strip";
    return;
  }
  const auto id = std::format("mix.main.input.{}.{}", n, what);
  if (!session().param(id)) return;
  const float v = on(session(), id) ? 0.0f : 1.0f;
  for (const auto& i : surface::linkedTargets(layout, m, id)) setParam(i, v);
}

void App::recorderTrack(surface::SurfaceAction::Kind kind) {
  const auto tracks = recorder_.surfaceTracks();
  const auto it = std::ranges::find_if(tracks, &RecorderView::SurfaceTrack::selected);
  if (it == tracks.end()) status_ = "Select a track first: click its name";
  else applySurface({kind, surface::SurfacePage::MidiTracks, it->id});
}

void App::handleShortcuts(const DeviceModel* m, surface::DeviceLayout* layout) {
  if (!capturingCommand_.empty() || clash_ || ImGui::GetIO().WantTextInput) return;
  for (const auto command : keys_.pressed(layouts_.shortcuts)) {
    commandFrom_ = CommandFrom::Keys;
    run(command, m, layout);
    commandFrom_ = CommandFrom::Other;
  }
}

void App::showMix(surface::DeviceLayout& layout, const std::string& mixId) {
  layout.mix = mixId;
  if (mixId != "main") layout.lastAux = mixId;
  markLayoutDirty();
}

void App::run(surface::Command command, const DeviceModel* mp, surface::DeviceLayout* lp) {
  switch (command) {
    case surface::Command::ToggleView:
      layouts_.view = midiView() ? surface::AppView::Mixer : surface::AppView::Midi;
      markLayoutDirty();
      break;
    case surface::Command::ControllerHelp: help_.open(); break;
    case surface::Command::ShowMidi:
    case surface::Command::ShowRecorder:
      layouts_.view = command == surface::Command::ShowMidi ? surface::AppView::Midi : surface::AppView::Recorder;
      markLayoutDirty();
      break;
    case surface::Command::ShowMixer:
    case surface::Command::ShowAux: {
      layouts_.view = surface::AppView::Mixer;
      markLayoutDirty();
      if (!mp || !lp) break;
      if (command == surface::Command::ShowMixer) {
        if (lp->mix != "main") showMix(*lp, "main");
      } else if (const auto target = auxMix(*mp, *lp); !target.empty() && target != lp->mix) {
        showMix(*lp, target);
      }
      break;
    }
    case surface::Command::MidiPanic: midi_->panic(); break;
    case surface::Command::TransportPlay: recorder_.playStop(); break;
    case surface::Command::TransportRecord: recorder_.record(); break;
    case surface::Command::TransportArmed: recorder_.toggleArmed(); break;
    case surface::Command::TransportStop: recorder_.stop(); break;
    case surface::Command::TransportHome: recorder_.home(); break;
    case surface::Command::TransportRewind:
    case surface::Command::TransportForward:
    case surface::Command::TransportToStart:
    case surface::Command::TransportToEnd:
    case surface::Command::TransportPrevMarker:
    case surface::Command::TransportNextMarker: {
      // A held key or surface button repeats (let go: the key up, the surface's release);
      // a footswitch or another controller's message moves once.
      using W = RecorderView::WindTo;
      const bool back = command == surface::Command::TransportRewind || command == surface::Command::TransportToStart ||
                        command == surface::Command::TransportPrevMarker;
      const W how = command == surface::Command::TransportToStart || command == surface::Command::TransportToEnd ? W::End
                    : command == surface::Command::TransportPrevMarker || command == surface::Command::TransportNextMarker
                        ? W::Marker
                        : W::Step;
      if (commandFrom_ == CommandFrom::Other) recorder_.windTo(back ? -1 : 1, how);
      else recorder_.windPress(back ? -1 : 1, how, commandFrom_ == CommandFrom::Keys);
      break;
    }
    case surface::Command::TransportPunch: recorder_.punch(); break;
    case surface::Command::TransportPunchIn: recorder_.punchIn(); break;
    case surface::Command::TransportPunchOut: recorder_.punchOut(); break;
    case surface::Command::TransportMarkerLeft: recorder_.setLeft(); break;
    case surface::Command::TransportMarkerRight: recorder_.setRight(); break;
    case surface::Command::TransportLoop: recorder_.toggleLoop(); break;
    case surface::Command::TransportGotoLeft: recorder_.gotoLeft(); break;
    case surface::Command::TransportGotoRight: recorder_.gotoRight(); break;
    case surface::Command::TransportClick: recorder_.toggleClick(); break;
    case surface::Command::TransportTapTempo: recorder_.tapTempo(); break;
    case surface::Command::TransportUndo: recorder_.undo(); break;
    case surface::Command::TransportTimeBase: recorder_.toggleBars(); break;
    case surface::Command::PerformancePrev: midi_->stepPerformance(-1); break;
    case surface::Command::PerformanceNext: midi_->stepPerformance(1); break;
    case surface::Command::PerformanceSave: midi_->savePerformance(); break;
    case surface::Command::Save:
      if (midiView()) {
        midi_->savePerformance();  // says why when there is nothing to save
      } else if (recorderView()) {
        recorder_.saveByHand();
      } else if (mp && lp) {
        if (lp->activeScene.empty() || !std::ranges::contains(session().scenes(), lp->activeScene))
          status_ = "No scene loaded to save into: use \"Store as a new scene...\" in the scene menu";
        else storeScene(*mp, *lp, lp->activeScene);
      }
      break;
    // In the mixer view, the track commands work on the selected channel.
    case surface::Command::TrackPrev:
    case surface::Command::TrackNext: {
      const int by = command == surface::Command::TrackNext ? 1 : -1;
      if (recorderView()) {
        // The recorder's tracks as its lanes show them; a MIDI track is selected in the MIDI
        // view too (as a strip's SELECT does).
        const auto tracks = recorder_.surfaceTracks();
        if (tracks.empty()) break;
        const auto sel = std::ranges::find_if(tracks, &RecorderView::SurfaceTrack::selected);
        const auto n = static_cast<std::ptrdiff_t>(tracks.size());
        const auto at = sel == tracks.end() ? (by > 0 ? 0 : n - 1) : std::clamp(sel - tracks.begin() + by, std::ptrdiff_t{0}, n - 1);
        surface::SurfaceAction a{surface::SurfaceAction::Kind::Select, surface::SurfacePage::MidiTracks,
                                 tracks[static_cast<std::size_t>(at)].id};
        applySurface(a);
      } else if (midiView()) midi_->stepTrack(by);
      else if (mp && lp) stepInput(*mp, *lp, by);
      break;
    }
    case surface::Command::PlayModeToggle: midi_->togglePlayMode(); break;
    case surface::Command::TrackMute:
      if (recorderView()) recorderTrack(surface::SurfaceAction::Kind::Mute);
      else if (midiView()) midi_->toggleMuteSelected();
      else if (mp && lp) toggleSelectedInput(*mp, *lp, "mute");
      break;
    case surface::Command::TrackSolo:
      if (recorderView()) recorderTrack(surface::SurfaceAction::Kind::Solo);
      else if (midiView()) midi_->toggleSoloSelected();
      else if (mp && lp) toggleSelectedInput(*mp, *lp, "solo");
      break;
    case surface::Command::TrackOctaveDown: midi_->transposeSelected(-12); break;
    case surface::Command::TrackOctaveUp: midi_->transposeSelected(12); break;
    case surface::Command::OpenInstrument: midi_->openSelectedInstrument(); break;
    case surface::Command::MixNext:
    case surface::Command::MixPrev: {
      // Main L/R, then the aux mixes in use, round.
      if (!mp || !lp) break;
      std::vector<std::string> order{"main"};
      for (const auto& mix : mp->mixes)
        if (mix.id != "main" && lp->activeRoutes.contains(mix.id)) order.push_back(mix.id);
      const auto it = std::ranges::find(order, lp->mix);
      const auto i = it == order.end() ? 0 : static_cast<int>(it - order.begin());
      const int n = static_cast<int>(order.size());
      showMix(*lp, order[static_cast<std::size_t>((i + (command == surface::Command::MixNext ? 1 : n - 1)) % n)]);
      break;
    }
    case surface::Command::MainMute:
    case surface::Command::Dim: {
      const char* id = command == surface::Command::MainMute ? "device.mute" : "device.dim";
      if (session().param(id)) setParam(id, session().getFloat(id).value_or(0.0f) >= 0.5f ? 0.0f : 1.0f);
      break;
    }
    case surface::Command::ClearSolos:
      if (midiView()) midi_->clearSolos();
      else if (mp)
        for (const auto& [id, p] : mp->params)
          if (id.ends_with(".solo") && session().getFloat(id).value_or(0.0f) >= 0.5f) setParam(id, 0.0f);
      break;
    case surface::Command::ViewNext:
    case surface::Command::ViewPrev: {
      const auto& names = session().scenes();
      if (!lp || !mp || !mp->caps.scenes || names.empty()) break;
      const auto it = std::ranges::find(names, lp->activeScene);
      const int n = static_cast<int>(names.size());
      const int i = it == names.end() ? (command == surface::Command::ViewNext ? n - 1 : 0) : static_cast<int>(it - names.begin());
      recallScene(*mp, *lp, names[static_cast<std::size_t>((i + (command == surface::Command::ViewNext ? 1 : n - 1)) % n)]);
      break;
    }
    case surface::Command::DeviceNext:
      devices_.requestFocus(DeviceSet::kNextDevice);  // after the screen's focus is back (the focus is the controller's device here)
      break;
    case surface::Command::ToggleTrackPanel: midi_->toggleTrackPanel(); break;
    case surface::Command::ToggleRack: midi_->toggleRack(); break;
    case surface::Command::ToggleKeyboard: midi_->toggleKeyboard(); break;
    case surface::Command::FullScreen: windowRequest_ = WindowRequest::FullScreen; break;
    case surface::Command::CloseWindow: windowRequest_ = WindowRequest::Close; break;
    case surface::Command::ToggleMainAux: {
      if (!mp || !lp || midiView()) break;
      const auto& m = *mp;
      auto& layout = *lp;
      if (layout.mix != "main") {
        showMix(layout, "main");
        break;
      }
      if (const auto target = auxMix(m, layout); !target.empty()) showMix(layout, target);
      break;
    }
  }
}

}  // namespace tormix::desktop
