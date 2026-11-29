#include "app.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cfloat>
#include <cmath>
#include <format>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include <imgui.h>

#include "tormix/mixer/taper.hpp"
#include "midi_view.hpp"
#include "xtouch_link.hpp"
#include "scarlett_link.hpp"
#include "tormix/scarlett2/protocol.hpp"
#include "tormix/surface/stereo.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

namespace {

using namespace std::chrono_literals;

constexpr float kStripWidth = theme::kSizeStripInput;
constexpr float kMixStripWidth = theme::kSizeStripMix;
constexpr float kMonitorStripWidth = theme::kSizeStripMonitor;
constexpr float kReturnStripWidth = theme::kSizeStripReturn;
constexpr ImU32 kDimColor = theme::kStateDim;
constexpr ImU32 kSpeakerColor = theme::kStateOn;
constexpr auto kAutosaveDelay = 1s;

constexpr ImU32 kPhantomColor = theme::kStatePhantom;
constexpr ImU32 kPadColor = theme::kStatePad;
constexpr ImU32 kLinkColor = theme::kStateLink;
constexpr ImU32 kSoftLinkColor = theme::kStateSoftlink;

ImU32 kindColor(ChannelKind kind) {
  switch (kind) {
    case ChannelKind::Analog: return theme::kKindAnalog;
    case ChannelKind::Digital: return theme::kKindDigital;
    case ChannelKind::Playback: return theme::kKindPlayback;
    case ChannelKind::Other: break;
  }
  return theme::kKindOther;
}

// "Guitar L" + "Guitar R" -> "Guitar"; otherwise "A / B".
std::string pairLabel(const std::string& a, const std::string& b) {
  if (a.size() == b.size() && a.size() > 2 && a.ends_with(" L") && b.ends_with(" R") &&
      a.substr(0, a.size() - 2) == b.substr(0, b.size() - 2))
    return a.substr(0, a.size() - 2);
  return a == b ? a : std::format("{} / {}", a, b);
}

// "ADAT 3" + "ADAT 4" -> "ADAT 3/4"; "In 1" + "In 2" -> "In 1/2".
std::string pairHardwareLabel(const std::string& a, const std::string& b) {
  const auto space = b.find_last_of(' ');
  const auto prefixLen = a.find_last_of(' ');
  if (space != std::string::npos && prefixLen != std::string::npos && a.compare(0, prefixLen, b, 0, space) == 0)
    return a + "/" + b.substr(space + 1);
  return a + " + " + b;
}

// Fader position of 0 dB, for the detent on fader-curve params; -1 (none) for other params.
float unityDetent(const Param* p) {
  return p && p->info.curve == Curve::Fader ? static_cast<float>(dbToFader(0.0)) : -1.0f;
}

bool on(const MixerSession& s, const std::string& id) { return s.getFloat(id).value_or(0.0f) >= 0.5f; }

ImGuiKey keyFromName(std::string_view name) {
  if (name.empty()) return ImGuiKey_None;
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
    if (name == ImGui::GetKeyName(static_cast<ImGuiKey>(k))) return static_cast<ImGuiKey>(k);
  return ImGuiKey_None;
}

// Keys that can be bound: keyboard keys only (no mouse buttons, gamepad or bare modifiers).
bool bindable(ImGuiKey k) {
  if (k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY) return false;
  if (k >= ImGuiKey_GamepadStart && k <= ImGuiKey_GamepadRStickDown) return false;
  if (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper) return false;
  if (k >= ImGuiKey_ReservedForModCtrl && k <= ImGuiKey_ReservedForModSuper) return false;
  return k != ImGuiKey_Escape;
}

}  // namespace

App::App(std::unique_ptr<IMixerBackend> backend, std::filesystem::path layoutFile, std::filesystem::path rigFile, bool midi)
    : session_(std::move(backend)),
      midi_(std::make_unique<MidiView>(std::move(rigFile), midi)), layoutFile_(std::move(layoutFile)) {
  xtouchLink_ = std::make_unique<XTouchLink>(midi);
  scarlett_ = std::make_unique<ScarlettLink>();
  if (auto loaded = surface::LayoutStore::load(layoutFile_)) layouts_ = std::move(*loaded);
  else status_ = "layout ignored: " + loaded.error().message;
  if (auto r = session_.start(); !r) status_ = "backend failed to start: " + r.error().message;
}

App::~App() { saveLayout(); }  // midi_ saves its rig in its destructor

std::string App::windowTitle() const {
  if (const auto& m = session_.model()) return std::format("Tormix - {}", m->info.name);
  return "Tormix";
}

void App::update() {
  session_.update();
  midi_->update();
  // Who has the devices: a running DAW takes the controller and the MIDI routing (unless
  // the user switched that off, or took over).
  dawWatch_.poll();
  if (dawWatch_.running().empty()) dawOverride_.clear();
  const auto& cs = layouts_.controller;
  const bool useController = cs.enabled && cs.unit == "xtouch" && !(cs.releaseForDaw && dawHolds());
  if (xtouchLink_->inUse() && !useController && xtouchLink_->connected()) xtouchLink_->send(xtouch_.blank());
  xtouchLink_->configure(useController, cs.port);
  if (const bool pause = cs.pauseMidiForDaw && dawHolds(); pause != midiPaused_) {
    midiPaused_ = pause;
    midi_->setPaused(pause);
    status_ = pause ? std::format("{} is running: MIDI routing paused", dawWatch_.running()) : "MIDI routing resumed";
  }
  scarlett_->setEnabled(layouts_.expander.enabled);
  scarlettStatus_ = scarlett_->status();
  updateSurface();
  if (const auto& m = session_.model(); m && preparedDevice_ != m->info.id) {
    layouts_.forDevice(m->info.id).ensureDefaults(*m);
    preparedDevice_ = m->info.id;
  } else if (!m) {
    preparedDevice_.clear();
  }
  if (layoutDirty_ && std::chrono::steady_clock::now() - layoutChanged_ > kAutosaveDelay) saveLayout();
}

void App::saveLayout() {
  if (layoutFile_.empty()) return;
  if (auto r = layouts_.save(layoutFile_); !r) status_ = r.error().message;
  layoutDirty_ = false;
}

void App::markLayoutDirty() {
  layoutDirty_ = true;
  layoutChanged_ = std::chrono::steady_clock::now();
}

void App::floatControl(const std::string& id, bool changed, float value) {
  if (ImGui::IsItemActivated()) session_.beginEdit(id);
  if (changed) (void)session_.set(id, value);
  if (ImGui::IsItemDeactivated()) session_.endEdit(id);
}

void App::toggleControl(const std::string& id, const char* label, float width, unsigned int color,
                        std::optional<ui::Icon> icon) {
  if (!session_.param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const bool isOn = on(session_, id);
  ImGui::PushID(id.c_str());
  const ImVec2 size(width, ImGui::GetFrameHeight());
  if (icon ? ui::iconToggle("##t", *icon, isOn, size, color) : ui::toggle(label, isOn, size, color))
    (void)session_.set(id, isOn ? 0.0f : 1.0f);
  if (icon && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label);
  ImGui::PopID();
}

void App::draw() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus;
  ImGui::Begin("##main", nullptr, flags);

  const auto& model = session_.model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  const float statusH = ImGui::GetFrameHeightWithSpacing();
  {
    Toolbar tb(false);  // an icon toolbar: no caption row; icons and hover texts say what each group is
    drawViewSwitch(tb);
    if (midiView()) {
      midi_->drawToolbar(tb);
      tb.beginRightGroup(controllerButtonsWidth() + ImGui::GetStyle().ItemSpacing.x + ui::iconSegmentWidth());
      drawControllerButtons();
      ImGui::SameLine();
      if (ui::iconSegment("##help", ui::Icon::Help, showShortcuts_, kNeutralOn, ui::Seg::Only)) showShortcuts_ = !showShortcuts_;
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keyboard shortcuts");
      tb.endGroup();
    } else if (model) {
      drawToolbar(tb, *model, *layout);
    }
    tb.finish();
  }
  if (midiView()) {
    midi_->drawBody(ImGui::GetContentRegionAvail().y - statusH);
  } else if (model) {
    drawStrips(*model, *layout, ImGui::GetContentRegionAvail().y - statusH);
  } else {
    ImGui::TextUnformatted(std::format("Connecting to the {} backend...", session_.backendName()).c_str());
    if (!session_.log().empty()) ImGui::TextDisabled("%s", session_.log().back().text.c_str());
    ImGui::TextDisabled("The MIDI view works without the mixer: switch to MIDI above.");
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - statusH - ImGui::GetStyle().WindowPadding.y);
  }
  drawStatusBar();
  ImGui::End();

  handleShortcuts(model ? &*model : nullptr, layout);
  if (showShortcuts_) drawShortcutsWindow();
  if (showController_) drawControllerWindow();
  if (showScarlett_) drawScarlettWindow();
  if (!model) return;
  if (showChannels_) drawChannelWindow(*model, *layout);
  if (showSettings_) drawSettingsWindow();
  if (showScenes_) drawScenesWindow();
}

// ---- X-Touch -----------------------------------------------------------------------

std::vector<const Channel*> App::shownStrips(const DeviceModel& m, const surface::DeviceLayout& layout) const {
  std::vector<const Channel*> out;
  for (const auto& ch : m.inputs) {
    if (!layout.isVisible(ch.number)) continue;
    // A pair shown as one strip is drawn by its first visible channel.
    if (auto soft = layout.softPartner(m, ch.number); soft && *soft < ch.number && layout.isVisible(*soft)) continue;
    if (layout.mergeStereo && ch.stereoPartner && *ch.stereoPartner < ch.number && layout.isVisible(*ch.stereoPartner))
      continue;
    out.push_back(&ch);
  }
  return out;
}

void App::markOnSurface() {
  if (!markStrip_) return;
  const ImVec2 wp = ImGui::GetWindowPos();
  const float w = ImGui::GetWindowWidth();
  auto* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(wp, ImVec2(wp.x + w, wp.y + 4), false);
  dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + theme::kSizeMark), theme::kSurfaceMark);
  dl->PopClipRect();
  if (ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + w, wp.y + 6))) ImGui::SetTooltip("On the X-Touch");
}

surface::SurfaceSnapshot App::surfaceSnapshot() {
  surface::SurfaceSnapshot snap;
  snap.page = xtouch_.page();
  snap.performances = midi_->performanceNames();
  snap.currentPerformance = midi_->currentPerformance();
  snap.performanceModified = midi_->performanceModified();
  const auto& model = session_.model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  if (model) snap.master = session_.getFloat(std::format("mix.{}.level", layout->mix));
  if (snap.page == surface::SurfacePage::MidiTracks) {
    snap.strips = midi_->surfaceStrips(xtouch_.encoderMode());
    return snap;
  }
  if (!model) return snap;
  const auto& m = *model;
  for (const auto* ch : shownStrips(m, *layout)) {
    const int n = ch->number;
    surface::SurfaceStrip s;
    s.id = std::to_string(n);
    const Channel* partner = nullptr;
    if (auto soft = layout->softPartner(m, n)) partner = m.input(*soft);
    else if (layout->mergeStereo && ch->stereoPartner && layout->isVisible(*ch->stereoPartner)) partner = m.input(*ch->stereoPartner);
    s.name = partner ? pairLabel(layout->labelFor(*ch), layout->labelFor(*partner)) : layout->labelFor(*ch);
    if (const auto c = channelColor(n)) {
      s.color = *c;
    } else {
      const ImU32 k = kindColor(ch->kind);  // ImGui colours are ABGR
      s.color = ((k & 0xFF) << 16) | (k & 0xFF00) | ((k >> 16) & 0xFF);
    }
    const std::string levelId = std::format("mix.{}.input.{}.level", layout->mix, n);
    if (const auto* p = session_.param(levelId)) {
      s.fader = session_.getFloat(levelId);
      s.value = formatValue(*p);
    }
    s.mute = on(session_, std::format("mix.main.input.{}.mute", n));
    s.solo = on(session_, std::format("mix.main.input.{}.solo", n));
    s.detail = partner ? pairHardwareLabel(ch->hardwareLabel, partner->hardwareLabel) : ch->hardwareLabel;  // "In 5/6"
    // The encoder, in the current mode.
    switch (xtouch_.encoderMode()) {
      case surface::EncoderMode::Pan: {
        const std::string panA = std::format("mix.main.input.{}.pan", n);
        if (partner) {
          const std::string panB = std::format("mix.main.input.{}.pan", partner->number);
          if (session_.param(panA) && session_.param(panB)) {
            const bool aFirst = n < partner->number;
            const float l = session_.getFloat(aFirst ? panA : panB).value_or(0.0f);
            const float r = session_.getFloat(aFirst ? panB : panA).value_or(1.0f);
            const float w = surface::widthFromPans(l, r);
            s.knob = w;
            s.knobText = std::format("W{:.0f}%", static_cast<double>(w * 100.0f));
          }
        } else if (session_.param(panA)) {
          const float p = session_.getFloat(panA).value_or(0.5f);
          const int pct = static_cast<int>(std::lround((p - 0.5f) * 200.0f));
          s.knob = p;
          s.knobCentred = true;
          s.knobText = pct == 0 ? "C" : pct < 0 ? std::format("L{}", -pct) : std::format("R{}", pct);
        }
        break;
      }
      case surface::EncoderMode::Track: {
        const std::string in = std::format("input.{}", n);
        if (const auto* gp = session_.param(in + ".gain"); gp && ch->kind == ChannelKind::Analog) {
          s.knob = session_.getFloat(in + ".gain");
          s.knobText = formatValue(*gp);
        } else if (const auto* tp = session_.param(in + ".trim")) {
          s.knob = session_.getFloat(in + ".trim");
          s.knobCentred = true;
          s.knobText = formatValue(*tp);
        }
        break;
      }
      case surface::EncoderMode::Send:
        if (const auto* aux = sendAux(m, *layout)) {
          const std::string id = std::format("mix.{}.input.{}.level", aux->id, n);
          if (const auto* p = session_.param(id)) {
            s.knob = session_.getFloat(id);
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

void App::applySurface(const surface::SurfaceAction& a) {
  using K = surface::SurfaceAction::Kind;
  const auto& model = session_.model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  if (a.kind == K::Command) {
    run(a.command, model ? &*model : nullptr, layout);
    return;
  }
  if (a.kind == K::RecallPerformance) {
    midi_->recallFromSurface(a.delta);
    return;
  }
  if (a.kind == K::RecallScene) {
    const auto& scenes = session_.scenes();
    if (!model || !model->caps.scenes) {
      status_ = std::format("Shift+F{}: {} has no scenes", a.delta + 1, model ? model->info.name : std::string("no mixer connected"));
    } else if (scenes.empty()) {
      (void)session_.requestScenes();
      status_ = "Reading the mixer's scenes ... press again";
    } else if (a.delta < static_cast<int>(scenes.size())) {
      const auto& name = scenes[static_cast<std::size_t>(a.delta)];
      if (auto r = session_.recallScene(name); r) status_ = std::format("Scene {}: {}", a.delta + 1, name);
      else status_ = "Scene recall failed: " + r.error().message;
    }
    return;
  }
  if (!model) {
    if (a.page == surface::SurfacePage::MidiTracks) midi_->applySurface(a);
    return;
  }
  const auto& m = *model;
  // Begin/set/end an edit on these ids (with the software-linked partner).
  auto edit = [&](const std::string& id, K k, float v) {
    const auto ids = surface::linkedTargets(*layout, m, id);
    for (const auto& i : ids) {
      if (k == K::FaderTouch || k == K::MasterTouch) session_.beginEdit(i);
      else if (k == K::FaderRelease || k == K::MasterRelease) session_.endEdit(i);
      else (void)session_.set(i, v);
    }
  };
  switch (a.kind) {
    case K::Master:
    case K::MasterTouch:
    case K::MasterRelease: edit(std::format("mix.{}.level", layout->mix), a.kind, a.value); return;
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
    case K::FaderRelease: edit(std::format("mix.{}.input.{}.level", layout->mix, n), a.kind, a.value); break;
    case K::Mute:
    case K::Solo: {
      const std::string id = std::format("mix.main.input.{}.{}", n, a.kind == K::Mute ? "mute" : "solo");
      edit(id, K::Fader, on(session_, id) ? 0.0f : 1.0f);
      break;
    }
    case K::Encoder:
    case K::EncoderPush: {
      const int ch = std::stoi(n);
      const auto* channel = m.input(ch);
      if (!channel) break;
      const bool push = a.kind == K::EncoderPush;
      auto nudge = [&](const std::string& id, float step, float pushTo) {
        if (!session_.param(id)) return;
        const float v = push ? pushTo : std::clamp(session_.getFloat(id).value_or(0.0f) + step * static_cast<float>(a.delta), 0.0f, 1.0f);
        for (const auto& i : surface::linkedTargets(*layout, m, id)) (void)session_.set(i, v);
      };
      switch (a.mode) {
        case surface::EncoderMode::Pan: {
          const Channel* partner = nullptr;
          if (auto soft = layout->softPartner(m, ch)) partner = m.input(*soft);
          else if (layout->mergeStereo && channel->stereoPartner && layout->isVisible(*channel->stereoPartner))
            partner = m.input(*channel->stereoPartner);
          const std::string panA = std::format("mix.main.input.{}.pan", ch);
          if (!partner) {
            if (session_.param(panA)) {
              const float v = push ? 0.5f : std::clamp(session_.getFloat(panA).value_or(0.5f) + 0.01f * static_cast<float>(a.delta), 0.0f, 1.0f);
              (void)session_.set(panA, v);
            }
            break;
          }
          const int first = std::min(ch, partner->number), second = std::max(ch, partner->number);
          const auto panL = std::format("mix.main.input.{}.pan", first), panR = std::format("mix.main.input.{}.pan", second);
          if (!session_.param(panL) || !session_.param(panR)) break;
          const float w0 = surface::widthFromPans(session_.getFloat(panL).value_or(0.0f), session_.getFloat(panR).value_or(1.0f));
          const float w = push ? 1.0f : std::clamp(w0 + 0.02f * static_cast<float>(a.delta), 0.0f, 1.0f);
          const auto [l, r] = surface::pansForWidth(w);
          (void)session_.set(panL, l);
          (void)session_.set(panR, r);
          for (const int c : {first, second})
            if (const auto id = std::format("input.{}.x.stereopan", c); session_.param(id)) (void)session_.set(id, w);
          break;
        }
        case surface::EncoderMode::Track: {
          const std::string in = std::format("input.{}", ch);
          if (channel->kind == ChannelKind::Analog && session_.param(in + ".gain")) {
            if (!push) (void)session_.set(in + ".gain", std::clamp(session_.getFloat(in + ".gain").value_or(0.0f) +
                                                                       static_cast<float>(a.delta) / 150.0f, 0.0f, 1.0f));
          } else {
            nudge(in + ".trim", 1.0f / 96.0f, 0.5f);  // trim: push = 0 dB
          }
          break;
        }
        case surface::EncoderMode::Send: {
          const auto routes = activeRoutes(m, *layout);
          if (push) {  // next aux
            if (routes.empty()) break;
            auto it = std::ranges::find_if(routes, [&](const Mix* x) { return x->id == sendAux_; });
            sendAux_ = (it == routes.end() || it + 1 == routes.end()) ? routes.front()->id : (*(it + 1))->id;
            status_ = std::format("X-Touch sends to {}", sendAux(m, *layout)->label);
            break;
          }
          if (const auto* aux = sendAux(m, *layout)) nudge(std::format("mix.{}.input.{}.level", aux->id, ch), 0.01f, 0.0f);
          break;
        }
        default: break;
      }
      break;
    }
    default: break;  // Select: nothing on the mixer yet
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
  if (xtouchLink_->poll()) {
    xtouch_.reset();
    status_ = "X-Touch connected";
  }
  xtouch_.setTime(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
  xtouch_.setAppPage(midiView() ? surface::SurfacePage::MidiTracks : surface::SurfacePage::Inputs);
  for (const auto& msg : xtouchLink_->take())
    for (const auto& act : xtouch_.handle(msg)) applySurface(act);
  if (!xtouchLink_->connected()) {
    surfaceFirst_ = surfaceCount_ = 0;
    midi_->setSurfaceRange(0, 0);
    return;
  }
  xtouchLink_->send(xtouch_.update(surfaceSnapshot()));
  const bool inputs = xtouch_.page() == surface::SurfacePage::Inputs;
  surfaceFirst_ = inputs ? xtouch_.bankStart() : 0;
  surfaceCount_ = inputs ? xtouch_.shownCount() : 0;
  midi_->setSurfaceRange(inputs ? 0 : xtouch_.bankStart(), inputs ? 0 : xtouch_.shownCount());
}

// ---- Controller and DAW --------------------------------------------------------------

constexpr ImU32 kControllerOn = theme::kStateOn;  // controller connected / switched on

bool App::dawHolds() const { return !dawWatch_.running().empty() && dawOverride_ != dawWatch_.running(); }

float App::controllerButtonsWidth() const {
  float w = ui::iconSegmentWidth() * 2 + ImGui::GetStyle().ItemSpacing.x;  // Scarlett, controller
  if (const auto p = scarlettProblem(); !p.empty())
    w += ImGui::CalcTextSize(p.c_str()).x + ImGui::GetStyle().ItemSpacing.x;
  const auto& cs = layouts_.controller;
  if (dawHolds() && ((cs.enabled && cs.releaseForDaw) || cs.pauseMidiForDaw))
    w += ImGui::CalcTextSize(std::format("Paused for {}", dawWatch_.running()).c_str()).x +
         ImGui::CalcTextSize("Take over").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x * 2;
  return w;
}

void App::drawControllerButtons() {
  const auto& cs = layouts_.controller;
  if (dawHolds() && ((cs.enabled && cs.releaseForDaw) || cs.pauseMidiForDaw)) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Paused for %s", dawWatch_.running().c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s is running and uses the same devices, so this app has let go of%s%s.\nIt takes over again when %s quits.",
                        dawWatch_.running().c_str(), cs.enabled && cs.releaseForDaw ? " the controller" : "",
                        cs.pauseMidiForDaw ? (cs.enabled && cs.releaseForDaw ? " and paused its MIDI routing" : " (paused its MIDI routing)") : "",
                        dawWatch_.running().c_str());
    ImGui::SameLine();
    if (ImGui::Button("Take over")) dawOverride_ = dawWatch_.running();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Use the controller and MIDI routing anyway, while %s runs.\nNotes may then sound twice (from both programs).",
                        dawWatch_.running().c_str());
    ImGui::SameLine();
  }
  {
    using enum ScarlettStatus::State;
    const auto& st = scarlettStatus_;
    if (const auto p = scarlettProblem(); !p.empty()) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", p.c_str());
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", st.message.empty() ? "Click the interface icon for details." : st.message.c_str());
      ImGui::SameLine();
    }
    if (ui::iconSegment("##scarlett", ui::Icon::Interface, showScarlett_, st.state == Connected ? kControllerOn : kNeutralOn,
                        ui::Seg::Only))
      showScarlett_ = !showScarlett_;
    if (ImGui::IsItemHovered()) {
      const std::string state = st.state == Off        ? "off"
                                : st.state == Connected ? std::format("connected, clock {}", st.locked ? "locked" : "NOT locked")
                                : st.state == Paused    ? std::format("let go while {} runs", st.message)
                                : st.state == NotFound  ? "not connected"
                                                        : "lost: " + st.message;
      ImGui::SetTooltip("ADAT expander (Focusrite Scarlett): %s", state.c_str());
    }
    ImGui::SameLine();
  }
  const bool active = xtouchLink_->connected();
  if (ui::iconSegment("##controller", ui::Icon::Controller, showController_, active ? kControllerOn : kNeutralOn, ui::Seg::Only))
    showController_ = !showController_;
  if (ImGui::IsItemHovered()) {
    const char* state = !cs.enabled || cs.unit.empty() ? "off"
                        : active                        ? "connected"
                        : dawHolds() && cs.releaseForDaw ? "paused while a DAW runs"
                                                         : "not found";
    ImGui::SetTooltip("Controller: %s", state);
  }
}

void App::drawControllerWindow() {
  ImGui::SetNextWindowSize(ImVec2(400, 0), ImGuiCond_Appearing);
  if (!ImGui::Begin("Controller", &showController_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::End();
    return;
  }
  auto& cs = layouts_.controller;
  const auto before = cs;
  const float lw = 90.0f, w = 280.0f;
  auto row = [&](const char* label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(lw);
    ImGui::SetNextItemWidth(w);
  };
  caption("CONTROLLER");
  row("Unit");
  if (ImGui::BeginCombo("##unit", cs.unit == "xtouch" ? "Behringer X-Touch (Mackie Control)" : "None")) {
    if (ImGui::Selectable("None", cs.unit.empty())) cs.unit.clear();
    if (ImGui::Selectable("Behringer X-Touch (Mackie Control)", cs.unit == "xtouch")) cs.unit = "xtouch";
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The X-Touch must be in MC mode over USB\n(hold SELECT 1 while switching it on to choose)");
  ImGui::BeginDisabled(cs.unit.empty());
  row("Port");
  if (ImGui::BeginCombo("##port", cs.port.c_str())) {
    for (const auto& name : xtouchLink_->portChoices())
      if (ImGui::Selectable(name.c_str(), name == cs.port)) cs.port = name;
    ImGui::EndCombo();
  }
  row("Use it");
  if (ui::segment("On##ctl", cs.enabled, kControllerOn, ui::Seg::First)) cs.enabled = true;
  ImGui::SameLine(0, 1);
  if (ui::segment("Off##ctl", !cs.enabled, kNeutralOn, ui::Seg::Last)) cs.enabled = false;
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("Status");
  ImGui::SameLine(lw);
  const bool connected = xtouchLink_->connected();
  if (cs.unit.empty() || !cs.enabled) ImGui::TextDisabled("off");
  else if (connected) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "connected");
  else if (dawHolds() && cs.releaseForDaw) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "paused: %s is running", dawWatch_.running().c_str());
  else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "not found (switched on, in MC mode, USB?)");
  ImGui::EndDisabled();

  ImGui::Dummy(ImVec2(0, 6));
  caption("WHEN A DAW IS RUNNING");
  ImGui::TextDisabled("Cubase, Nuendo, Logic, Live, Bitwig, Studio One, Reaper, Pro Tools ...");
  ImGui::Checkbox("Let go of the controller", &cs.releaseForDaw);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The DAW drives the X-Touch while it runs; this app takes it back when the DAW quits");
  ImGui::Checkbox("Pause MIDI routing", &cs.pauseMidiForDaw);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("So notes don't sound twice (from this app and the DAW).\nWhen it resumes, every track's sound is sent again.");
  if (!dawWatch_.running().empty())
    ImGui::TextDisabled("Running now: %s%s", dawWatch_.running().c_str(), dawHolds() ? "" : " (you took over)");
  if (cs != before) markLayoutDirty();
  ImGui::End();
}

void App::drawViewSwitch(Toolbar& tb) {
  tb.beginGroup("PAGE", ui::iconSegmentWidth() * 2 + 1);
  const std::array items{std::tuple{"##mixer", "mixer", ui::Icon::Mixer}, std::tuple{"##midi", "midi", ui::Icon::Midi}};
  for (std::size_t i = 0; i < items.size(); ++i) {
    auto [label, id, icon] = items[i];
    if (i) ImGui::SameLine(0, 1);
    if (ui::iconSegment(label, icon, layouts_.view == id, kNeutralOn, segPos(i, items.size())) && layouts_.view != id) {
      layouts_.view = id;
      markLayoutDirty();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(i == 0 ? "Mixer\nThe Quantum's mixer (V switches)" : "MIDI\nMIDI tracks: keyboards to sound modules (V switches)");
  }
  tb.endGroup();
}

void App::drawToolbar(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout) {
  const auto& style = ImGui::GetStyle();
  auto beginGroup = [&](const char* title, float width) { tb.beginGroup(title, width); };
  auto popupBelowItem = [] { Toolbar::popupBelowItem(); };

  // Device
  {
    beginGroup("", 0);
    const float h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(h * 0.5f, h));
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + h * 0.22f, p.y + h * 0.5f), h * 0.16f, theme::kStateOn);
    ImGui::SameLine(0, 2);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(m.info.name.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Connected: %s (%s)", m.info.name.c_str(), m.info.backend.c_str());
    ImGui::EndGroup();
  }

  // FADERS: what the faders control, Main L/R or one of the chosen aux mixes.
  auto mixTitle = [](const Mix& mix) {
    return mix.label == mix.hardwareLabel || mix.hardwareLabel.empty() ? mix.label
                                                                       : std::format("{} ({})", mix.label, mix.hardwareLabel);
  };
  std::vector<const Mix*> faderMixes;
  for (const auto& mix : m.mixes)  // main, the chosen aux mixes, and whatever is shown right now
    if (mix.id == "main" || layout.activeRoutes.contains(mix.id) || mix.id == layout.mix) faderMixes.push_back(&mix);
  {
    std::vector<std::string> labels;
    for (const auto* mix : faderMixes) labels.push_back(mix->label);
    const float lead = ImGui::GetFrameHeight() * 0.9f + style.ItemSpacing.x;
    beginGroup("", lead + segmentsWidth(labels) + 1 + ui::iconSegmentWidth());
    ui::iconLabel(ui::Icon::Fader);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("What the faders control: the main mix or an aux mix");
    ImGui::SameLine();
    for (std::size_t i = 0; i < faderMixes.size(); ++i) {
      const Mix& mix = *faderMixes[i];
      if (i) ImGui::SameLine(0, 1);
      const ImU32 col = mix.id == "main" ? kNeutralOn : mixColor(mix.id);
      if (ui::segment(std::format("{}##fm{}", mix.label, mix.id).c_str(), layout.mix == mix.id, col,
                      i == 0 ? ui::Seg::First : ui::Seg::Middle))
        showMix(layout, mix.id);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(mix.id == "main" ? "Faders control the main mix" : "Faders control the sends to %s  (G toggles)",
                          mixTitle(mix).c_str());
    }
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##pickaux", ui::Icon::More, false, kNeutralOn, ui::Seg::Last) || std::exchange(openRoutes_, false))
      ImGui::OpenPopup("##auxmixes");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Aux mixes: choose which ones you use");
    popupBelowItem();
    if (ImGui::BeginPopup("##auxmixes")) {
      ImGui::TextDisabled("Aux mixes you use (fader button, send knob, return strip):");
      ImGui::Separator();
      for (const auto& mix : m.mixes) {
        if (mix.id == "main") continue;
        bool use = layout.activeRoutes.contains(mix.id);
        if (ImGui::Checkbox(std::format("{}##{}", mixTitle(mix), mix.id).c_str(), &use)) {
          if (use) layout.activeRoutes.insert(mix.id);
          else layout.activeRoutes.erase(mix.id);
          markLayoutDirty();
        }
      }
      ImGui::EndPopup();
    }
    ImGui::EndGroup();
  }

  // VIEW: channel presets + a menu for the rest of the view options.
  {
    std::vector<std::string> labels;
    for (const auto& [name, set] : layout.presets)
      labels.push_back(name == layout.activePreset && layout.presetModified ? name + "*" : name);
    const float lead = ImGui::GetFrameHeight() * 0.9f + style.ItemSpacing.x;
    beginGroup("", lead + segmentsWidth(labels) + 1 + ui::iconSegmentWidth());
    ui::iconLabel(ui::Icon::Eye);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Views: which channels are shown");
    ImGui::SameLine();
    std::size_t i = 0;
    for (const auto& [name, set] : layout.presets) {
      if (i) ImGui::SameLine(0, 1);
      if (ui::segment(std::format("{}##preset", labels[i]).c_str(), name == layout.activePreset, kNeutralOn,
                      i == 0 ? ui::Seg::First : ui::Seg::Middle)) {
        layout.applyPreset(name);
        markLayoutDirty();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(name == layout.activePreset && layout.presetModified
                              ? "Shown channels changed (* ). Save it with Options > Update view"
                              : "Show the channels of this view");
      ++i;
    }
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##viewmenu", ui::Icon::More, false, kNeutralOn, ui::Seg::Last)) ImGui::OpenPopup("##viewopts");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("View options: channels, save the view, stereo pairs, colours");
    popupBelowItem();
    if (ImGui::BeginPopup("##viewopts")) {
      if (ImGui::MenuItem("Channels...", nullptr, showChannels_)) showChannels_ = !showChannels_;
      if (ImGui::MenuItem(std::format("Update view \"{}\"", layout.activePreset).c_str(), nullptr, false,
                          layout.presetModified && !layout.activePreset.empty())) {
        layout.saveActivePreset();
        markLayoutDirty();
      }
      if (ImGui::MenuItem("Save as new view...")) showSavePreset_ = true;
      ImGui::Separator();
      if (ImGui::MenuItem("Stereo pairs as one strip", nullptr, layout.mergeStereo)) {
        layout.mergeStereo = !layout.mergeStereo;
        markLayoutDirty();
      }
      if (ImGui::MenuItem("Color whole strips", nullptr, layout.colorStrips)) {
        layout.colorStrips = !layout.colorStrips;
        markLayoutDirty();
      }
      ImGui::EndPopup();
    }
    ImGui::EndGroup();
  }

  // SHOW: optional strip sections.
  beginGroup("", segmentsWidth({"Sends", "Returns"}));
  {
    const std::array items{std::tuple{"Sends##show", &layout.showSends, "Send knobs on every channel strip"},
                           std::tuple{"Returns##show", &layout.showReturns, "A master strip per aux mix, beside Main"}};
    for (std::size_t i = 0; i < items.size(); ++i) {
      auto [label, flag, tip] = items[i];
      if (i) ImGui::SameLine(0, 1);
      if (ui::segment(label, *flag, kNeutralOn, segPos(i, items.size()))) {
        *flag = !*flag;
        markLayoutDirty();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    }
  }
  ImGui::EndGroup();

  // Windows, right-aligned.
  {
    tb.beginRightGroup(controllerButtonsWidth() + ImGui::GetStyle().ItemSpacing.x + ui::iconSegmentWidth() * 3 + 2);
    drawControllerButtons();
    ImGui::SameLine();
    const std::array items{std::tuple{"##scenes", ui::Icon::Scenes, &showScenes_, "Scenes: store and recall the Quantum's mixes"},
                           std::tuple{"##settings", ui::Icon::Gear, &showSettings_, "Settings: the interface's own settings"},
                           std::tuple{"##shortcuts", ui::Icon::Help, &showShortcuts_, "Keyboard shortcuts"}};
    for (std::size_t i = 0; i < items.size(); ++i) {
      auto [id, icon, flag, tip] = items[i];
      if (i) ImGui::SameLine(0, 1);
      if (ui::iconSegment(id, icon, *flag, kNeutralOn, segPos(i, items.size()))) {
        *flag = !*flag;
        if (flag == &showScenes_ && showScenes_) (void)session_.requestScenes();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    }
    ImGui::EndGroup();
  }

  if (showSavePreset_) {
    ImGui::OpenPopup("Save view");
    showSavePreset_ = false;
  }
  if (ImGui::BeginPopupModal("Save view", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    static std::array<char, 64> name{};
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("Name", name.data(), name.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string n = name.data();
    ImGui::BeginDisabled(n.empty());
    if (ImGui::Button("Save") || (enter && !n.empty())) {
      layout.activePreset = n;
      layout.saveActivePreset();
      markLayoutDirty();
      name.fill('\0');
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

void App::drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto returns = layout.showReturns ? activeRoutes(m, layout) : std::vector<const Mix*>{};
  const float mixW = kMixStripWidth + kMonitorStripWidth + ImGui::GetStyle().ItemSpacing.x * 3 +
                     static_cast<float>(returns.size()) * (kReturnStripWidth + ImGui::GetStyle().ItemSpacing.x);
  ImGui::BeginChild("##strips", ImVec2(ImGui::GetContentRegionAvail().x - mixW, height), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  int shown = 0;
  for (const auto* ch : shownStrips(m, layout)) {
    if (shown > 0) ImGui::SameLine();
    markStrip_ = shown >= surfaceFirst_ && shown < surfaceFirst_ + surfaceCount_;
    drawInputStrip(m, layout, *ch, stripH);
    markStrip_ = false;
    ++shown;
  }
  if (shown == 0) ImGui::TextDisabled("No channels visible. Pick a view or open Channels.");
  ImGui::EndChild();

  for (const auto* mix : returns) {
    ImGui::SameLine();
    drawReturnStrip(layout, *mix, height);
  }
  ImGui::SameLine();
  drawMixStrip(m, layout, height);
  ImGui::SameLine();
  drawMonitorStrip(height);
}

void App::linkedFloat(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, bool changed,
                      float value) {
  const auto ids = surface::linkedTargets(layout, m, id);
  if (ImGui::IsItemActivated())
    for (const auto& i : ids) session_.beginEdit(i);
  if (changed)
    for (const auto& i : ids) (void)session_.set(i, value);
  if (ImGui::IsItemDeactivated())
    for (const auto& i : ids) session_.endEdit(i);
}

void App::linkedToggle(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id,
                       const char* label, float width, unsigned int color, std::optional<ui::Icon> icon) {
  if (!session_.param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const bool isOn = on(session_, id);
  ImGui::PushID(id.c_str());
  const ImVec2 size(width, ImGui::GetFrameHeight());
  if (icon ? ui::iconToggle("##t", *icon, isOn, size, color) : ui::toggle(label, isOn, size, color))
    for (const auto& i : surface::linkedTargets(layout, m, id)) (void)session_.set(i, isOn ? 0.0f : 1.0f);
  if (icon && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label);
  ImGui::PopID();
}

std::optional<std::uint32_t> App::channelColor(int channel) const {
  return colorOf(session_.param(std::format("input.{}.color", channel)));
}

ImU32 App::mixColor(const std::string& mixId) const {
  if (auto c = colorOf(session_.param(std::format("mix.{}.color", mixId)))) return fromRgb(*c);
  return theme::kMixDefault;  // green, like Universal Control's flipped faders
}

std::vector<const Mix*> App::activeRoutes(const DeviceModel& m, const surface::DeviceLayout& layout) const {
  std::vector<const Mix*> out;
  for (const auto& mix : m.mixes)  // device order
    if (layout.activeRoutes.contains(mix.id)) out.push_back(&mix);
  return out;
}

void App::drawSends(const DeviceModel& m, const surface::DeviceLayout& layout, int firstChannel, float w) {
  const auto routes = activeRoutes(m, layout);
  ImGui::Dummy(ImVec2(0, 4));
  Inset panel(w);
  caption("SENDS", w);
  if (routes.empty()) {
    ImGui::PushID("pickroutes");
    if (ImGui::Button("Choose...", ImVec2(w, 0))) openRoutes_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose the aux mixes you use; they get a send knob here");
    ImGui::PopID();
    panel.end();
    return;
  }
  const auto& style = ImGui::GetStyle();
  const float col = (w - style.ItemSpacing.x) * 0.5f;
  const float d = std::min(col - 4.0f, 30.0f);
  ImGui::PushID("sends");
  for (std::size_t i = 0; i < routes.size(); ++i) {
    const Mix& mix = *routes[i];
    const std::string id = std::format("mix.{}.input.{}.level", mix.id, firstChannel);
    if (i % 2) ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushID(mix.id.c_str());
    if (const auto* p = session_.param(id)) {
      float v = session_.getFloat(id).value_or(0.0f);
      const float x0 = ImGui::GetCursorPosX();
      ImGui::SetCursorPosX(x0 + (col - d) * 0.5f);
      const ImVec2 kp = ImGui::GetCursorScreenPos();
      bool changed = ui::knob("send", &v, d, "", mixColor(mix.id), false, unityDetent(p));
      {  // aux name under the knob, small so most names fit
        std::string name = mix.label;
        auto width = [&](const std::string& t) { return captionWidth(t.c_str()); };
        if (width(name) > col) {
          while (!name.empty() && width(name + "..") > col) name.pop_back();
          name += "..";
        }
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), captionSize(),
                                            ImVec2(kp.x + (d - width(name)) * 0.5f, kp.y + d + 1.0f),
                                            theme::kSendLabel, name.c_str());
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        v = 0.0f;  // double-click: send off (-inf)
        changed = true;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s send: %s  (double-click = off)", mix.label.c_str(), formatValue(*p).c_str());
      linkedFloat(m, layout, id, changed, v);
    } else {
      ImGui::Dummy(ImVec2(col, d + ImGui::GetTextLineHeight()));
    }
    ImGui::PopID();
    ImGui::EndGroup();
  }
  ImGui::PopID();
  panel.end();
}

void App::drawReturnStrip(surface::DeviceLayout& layout, const Mix& mix, float height) {
  const auto colors = stripColors(colorOf(session_.param(std::format("mix.{}.color", mix.id))), theme::kHeaderMix,
                                  layout.colorStrips);
  ImGui::PushID(mix.id.c_str());
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##return", ImVec2(kReturnStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  if (layout.mix == mix.id) ImGui::GetWindowDrawList()->AddRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()), theme::kSelectPrimary, theme::kRadiusFrame, 0, 2.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(mix.label, w, colors.text);
  centeredText(mix.hardwareLabel != mix.label ? mix.hardwareLabel : "return", w, colors.subText);
  // Left-click the header: show this mix on all faders (like the Mix menu). Right-click: rename/color.
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()))) {
    ImGui::SetTooltip("Click: show %s on all faders  |  right-click: name and color", mix.label.c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) showMix(layout, layout.mix == mix.id ? std::string("main") : mix.id);
  }
  headerMenu("##retmenu", hp, w, mix.hardwareLabel, {"mix." + mix.id + ".name"}, {"mix." + mix.id + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + mix.id;
  toggleControl(base + ".mute", "Mute this mix", w, kMuteColor, ui::Icon::Mute);
  toggleControl(base + ".mono", "MONO", w, kLinkColor);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(base + ".level")) {
    float v = session_.getFloat(base + ".level").value_or(0.0f);
    const auto meters = meterViews({base + ".l", base + ".r"});
    const bool changed = ui::fader("retlevel", &v, ImVec2(w, faderH), colors.header, meters, unityDetent(lp));
    floatControl(base + ".level", changed, v);
    centeredText(formatValue(*lp), w);
  }
  ImGui::EndChild();
  ImGui::PopID();
}

std::string App::keyFor(const surface::CommandInfo& info) const {
  if (auto it = layouts_.shortcuts.find(std::string(info.id)); it != layouts_.shortcuts.end()) return it->second;
  return std::string(info.defaultKey);
}

void App::handleShortcuts(const DeviceModel* m, surface::DeviceLayout* layout) {
  const auto& io = ImGui::GetIO();
  if (!capturingCommand_.empty() || io.WantTextInput || io.KeyCtrl || io.KeySuper || io.KeyAlt) return;
  for (const auto& info : surface::kCommands) {
    const ImGuiKey key = keyFromName(keyFor(info));
    if (key != ImGuiKey_None && ImGui::IsKeyPressed(key, false)) run(info.command, m, layout);
  }
}

void App::drawShortcutsWindow() {
  ImGui::SetNextWindowSize(ImVec2(560, 220), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Shortcuts", &showShortcuts_)) {
    ImGui::End();
    return;
  }
  ImGui::TextDisabled("Click a key to change it: press the new key, Backspace to clear, Esc to cancel.");
  if (ImGui::BeginTable("##shortcuts", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
    ImGui::TableSetupColumn("Command");
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthFixed, 100);
    ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, 60);
    ImGui::TableHeadersRow();
    for (const auto& info : surface::kCommands) {
      const std::string id(info.id);
      ImGui::PushID(id.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(std::string(info.label).c_str());
      ImGui::TableNextColumn();
      const bool capturing = capturingCommand_ == id;
      const std::string key = keyFor(info);
      if (ui::toggle(capturing ? "press a key..." : key.empty() ? "(none)" : key.c_str(), capturing, ImVec2(-1, 0),
                     theme::kStateDim))
        capturingCommand_ = capturing ? std::string{} : id;
      if (capturing) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
          capturingCommand_.clear();
        } else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
          layouts_.shortcuts[id] = "";
          capturingCommand_.clear();
          markLayoutDirty();
        } else {
          for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
            const auto ik = static_cast<ImGuiKey>(k);
            if (!bindable(ik) || !ImGui::IsKeyPressed(ik, false)) continue;
            const std::string name = ImGui::GetKeyName(ik);
            for (const auto& other : surface::kCommands)  // one key, one command
              if (other.id != info.id && keyFor(other) == name) layouts_.shortcuts[std::string(other.id)] = "";
            layouts_.shortcuts[id] = name;
            capturingCommand_.clear();
            markLayoutDirty();
            break;
          }
        }
      }
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("X-Touch: later");
      ImGui::TableNextColumn();
      if (ImGui::SmallButton("Reset")) {
        layouts_.shortcuts.erase(id);
        markLayoutDirty();
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void App::showMix(surface::DeviceLayout& layout, const std::string& mixId) {
  layout.mix = mixId;
  if (mixId != "main") layout.lastAux = mixId;
  markLayoutDirty();
}

void App::run(surface::Command command, const DeviceModel* mp, surface::DeviceLayout* lp) {
  switch (command) {
    case surface::Command::ToggleView:
      layouts_.view = midiView() ? "mixer" : "midi";
      markLayoutDirty();
      break;
    case surface::Command::MidiPanic: midi_->panic(); break;
    case surface::Command::PerformancePrev: midi_->stepPerformance(-1); break;
    case surface::Command::PerformanceNext: midi_->stepPerformance(1); break;
    case surface::Command::PerformanceSave: midi_->savePerformance(); break;
    case surface::Command::ToggleMainAux: {
      if (!mp || !lp || midiView()) break;
      const auto& m = *mp;
      auto& layout = *lp;
      if (layout.mix != "main") {
        showMix(layout, "main");
        break;
      }
      // Back to the last aux shown, else the first ticked one.
      std::string target = layout.lastAux;
      if (target.empty())
        for (const auto& mix : m.mixes)
          if (layout.activeRoutes.contains(mix.id)) {
            target = mix.id;
            break;
          }
      if (!target.empty()) showMix(layout, target);
      break;
    }
  }
}

std::optional<ui::MeterView> App::meterView(const std::string& id) {
  const auto level = session_.meter(id);
  if (!level) return std::nullopt;
  return smoothMeter(id, *level);
}

ui::MeterView App::smoothMeter(const std::string& id, float level) {
  constexpr float kFallDbPerSec = 26.0f;
  constexpr float kPeakFallDbPerSec = 15.0f;
  constexpr double kPeakHoldSec = 1.5;
  const float db = level > 0.0f ? 20.0f * std::log10(level) : -120.0f;
  const float dt = ImGui::GetIO().DeltaTime;
  const double now = ImGui::GetTime();
  auto& st = meters_[id];
  st.db = std::max(db, st.db - kFallDbPerSec * dt);
  if (db >= st.peakDb) {
    st.peakDb = db;
    st.peakAt = now;
  } else if (now - st.peakAt > kPeakHoldSec) {
    st.peakDb = std::max(st.db, st.peakDb - kPeakFallDbPerSec * dt);
  }
  return ui::MeterView{st.db, st.peakDb};
}

std::vector<ui::MeterView> App::meterViews(std::initializer_list<std::string> ids) {
  std::vector<ui::MeterView> out;
  for (const auto& id : ids)
    if (auto m = meterView(id)) out.push_back(*m);
  return out;
}

void App::drawPreamp(const Channel& ch, float w, const Channel* partner) {
  const std::string in = std::format("input.{}", ch.number);
  const float d = std::min(w, 46.0f);
  ImGui::BeginGroup();
  ImGui::PushID(ch.number);
  if (ch.kind == ChannelKind::Analog && session_.param(in + ".gain")) {
    float g = session_.getFloat(in + ".gain").value_or(0.0f);
    const auto text = formatValue(*session_.param(in + ".gain"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    const bool changed = ui::knob("gain", &g, d, text.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preamp gain, 0 to +75 dB");
    floatControl(in + ".gain", changed, g);
    const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    toggleControl(in + ".phantom", "48V", half, kPhantomColor);
    ImGui::SameLine();
    toggleControl(in + ".pad", "PAD", half, kPadColor);
  } else if (const auto* tp = session_.param(in + ".trim")) {
    // Digital/playback channels: trim, -12..+12 dB around 0 dB.
    float t = session_.getFloat(in + ".trim").value_or(0.5f);
    const auto text = formatValue(*tp);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    bool changed = ui::knob("trim", &t, d, text.c_str(), 0, true, 0.5f);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      t = 0.5f;
      changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Trim, -12 to +12 dB  (double-click = 0 dB)");
    floatControl(in + ".trim", changed, t);
    drawSourceMeters(ch, partner, w);
  } else {
    ImGui::Dummy(ImVec2(w, d + ImGui::GetTextLineHeight() + ImGui::GetFrameHeightWithSpacing()));
  }
  ImGui::PopID();
  ImGui::EndGroup();
}

void App::drawPan(const Channel& ch, float w, bool enabled) {
  // One pan per channel on the Quantum; it applies to every mix (PROTOCOL.md "Aux mixes").
  const std::string id = std::format("mix.main.input.{}.pan", ch.number);
  ImGui::PushID(ch.number);
  if (enabled && session_.param(id)) {
    float p = session_.getFloat(id).value_or(0.5f);
    const bool changed = ui::pan("pan", &p, w);
    floatControl(id, changed, p);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pan %s: %.0f%%  (double-click = centre)", ch.hardwareLabel.c_str(),
                                                  static_cast<double>((p - 0.5f) * 200.0f));
  } else {
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight() * 0.6f));
  }
  ImGui::PopID();
}

void App::drawWidth(const Channel& ch, float w, bool enabled) {
  const int first = std::min(ch.number, *ch.stereoPartner);
  const int second = std::max(ch.number, *ch.stereoPartner);
  const auto panL = std::format("mix.main.input.{}.pan", first);
  const auto panR = std::format("mix.main.input.{}.pan", second);
  ImGui::PushID("width");
  if (enabled && session_.param(panL) && session_.param(panR)) {
    float width = surface::widthFromPans(session_.getFloat(panL).value_or(0.0f), session_.getFloat(panR).value_or(1.0f));
    const bool changed = ui::stereoWidth("w", &width, w);
    if (ImGui::IsItemActivated()) {
      session_.beginEdit(panL);
      session_.beginEdit(panR);
    }
    if (changed) {
      const auto [l, r] = surface::pansForWidth(width);
      (void)session_.set(panL, l);
      (void)session_.set(panR, r);
      // Universal Control also sends the width itself, as stereopan on both channels.
      for (const int n : {first, second})
        if (const auto id = std::format("input.{}.x.stereopan", n); session_.param(id)) (void)session_.set(id, width);
    }
    if (ImGui::IsItemDeactivated()) {
      session_.endEdit(panL);
      session_.endEdit(panR);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Stereo width %.0f%%  (0 = mono, double-click = full)", static_cast<double>(width * 100.0f));
  } else {
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight() * 0.6f));
  }
  ImGui::PopID();
}

void App::drawLinkButton(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float size) {
  const int first = ch.number % 2 == 1 ? ch.number : ch.number - 1;
  const int second = first + 1;
  const bool pairExists = m.input(first) && m.input(second);
  const std::string linkId = std::format("input.{}.link", first);
  const bool canHardware = pairExists && session_.param(linkId);
  const bool hw = ch.stereoPartner.has_value();
  const bool sw = layout.softPartner(m, ch.number).has_value();

  if (ui::linkIcon("##link", hw || sw, size, sw ? kSoftLinkColor : kLinkColor) && pairExists)
    ImGui::OpenPopup("##linkmenu");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(hw ? "Stereo pair, linked on the device: everything follows, the knob sets stereo width"
                    : sw ? "Stereo pair, linked in this app: levels, sends, mute and solo follow;\npan and preamp stay per channel"
                         : "Not linked. Click to link with the neighbouring channel");

  if (ImGui::BeginPopup("##linkmenu")) {
    const auto* a = m.input(first);
    const auto* b = m.input(second);
    ImGui::TextDisabled("%s", pairHardwareLabel(a->hardwareLabel, b->hardwareLabel).c_str());
    ImGui::Separator();
    if (ImGui::MenuItem("Hardware link", "device", hw, canHardware && !hw)) {
      layout.setSoftLink(first, false);
      (void)session_.set(linkId, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Software link", "this app", sw, !sw)) {
      if (hw) (void)session_.set(linkId, 0.0f);  // device unlinks; pans become free
      layout.setSoftLink(first, true);
      // Start from a normal stereo image; each pan can then be moved freely.
      const auto panA = std::format("mix.main.input.{}.pan", first);
      const auto panB = std::format("mix.main.input.{}.pan", second);
      if (session_.param(panA)) (void)session_.set(panA, 0.0f);
      if (session_.param(panB)) (void)session_.set(panB, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Unlink", nullptr, false, hw || sw)) {
      layout.setSoftLink(first, false);
      if (hw) (void)session_.set(linkId, 0.0f);
      markLayoutDirty();
    }
    ImGui::EndPopup();
  }
}

void App::drawInputStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float height) {
  const int n = ch.number;
  if (auto soft = layout.softPartner(m, n)) {
    const auto* a = m.input(std::min(n, *soft));
    const auto* b = m.input(std::max(n, *soft));
    if (a && b) {
      drawSoftLinkedStrip(m, layout, *a, *b, height);
      return;
    }
  }
  const bool merged = layout.mergeStereo && ch.stereoPartner && *ch.stereoPartner > n && layout.isVisible(*ch.stereoPartner);
  const Channel* partner = merged ? m.input(*ch.stereoPartner) : nullptr;

  const auto colors = stripColors(channelColor(n), kindColor(ch.kind), layout.colorStrips);
  ImGui::PushID(n);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##strip", ImVec2(kStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;

  // Header: label, in the channel color (or by channel kind when none is set)
  const std::string label = partner ? pairLabel(layout.labelFor(ch), layout.labelFor(*partner)) : layout.labelFor(ch);
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, colors.text);
  const auto hw = partner ? pairHardwareLabel(ch.hardwareLabel, partner->hardwareLabel) : ch.hardwareLabel;
  centeredText(hw, w, colors.subText);
  {
    std::vector<std::string> ids{ch.id};
    if (const int pn = partner ? partner->number : ch.stereoPartner.value_or(0); pn > 0) ids.push_back(std::format("input.{}", pn));
    std::vector<std::string> names, cols;
    for (const auto& i : ids) {
      names.push_back(i + ".name");
      cols.push_back(i + ".color");
    }
    headerMenu("##hdrmenu", hp, w, hw, names, cols);
  }
  ImGui::Dummy(ImVec2(0, 4));

  drawPreamp(ch, w, partner);
  // Link icon + pan; a hardware-linked pair has a stereo width instead (its two pans move symmetrically).
  const float icon = ImGui::GetFrameHeight();
  const float panW = w - icon - ImGui::GetStyle().ItemSpacing.x;
  drawLinkButton(m, layout, ch, icon);
  ImGui::SameLine();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + icon * 0.2f);
  if (ch.stereoPartner) drawWidth(ch, panW, true);
  else drawPan(ch, panW, true);

  if (layout.showSends) drawSends(m, layout, n, w);

  // Fader section: mute / solo (channel-wide on the Quantum, stored under the main mix), fader, value
  ImGui::Dummy(ImVec2(0, 4));
  Inset faderPanel(w);
  const std::string mainSend = std::format("mix.main.input.{}", n);
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  linkedToggle(m, layout, mainSend + ".mute", "Mute", half, kMuteColor, ui::Icon::Mute);
  ImGui::SameLine();
  linkedToggle(m, layout, mainSend + ".solo", "Solo", half, kSoloColor, ui::Icon::Solo);

  const std::string levelId = std::format("mix.{}.input.{}.level", layout.mix, n);
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const auto meters = partner ? meterViews({std::format("input.{}", n), std::format("input.{}", partner->number)})
                                : meterViews({std::format("input.{}", n)});
    const bool changed =
        ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters, unityDetent(lp));
    linkedFloat(m, layout, levelId, changed, v);
    centeredText(formatValue(*lp), w);
  } else {
    ImGui::Dummy(ImVec2(w, faderH));
    centeredText("-", w);
  }
  faderPanel.end();
  markOnSurface();

  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                              float height) {
  const auto& style = ImGui::GetStyle();
  const auto colors = stripColors(channelColor(a.number), kindColor(a.kind), layout.colorStrips);
  ImGui::PushID(a.number);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##softstrip", ImVec2(kStripWidth * 2 + style.ItemSpacing.x, height), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const float col = (w - style.ItemSpacing.x) * 0.5f;

  // Header spans both channels; a dashed outline marks "linked in software".
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  dl->AddRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()), kSoftLinkColor, 3.0f, 0, 2.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(pairLabel(layout.labelFor(a), layout.labelFor(b)), w, colors.text);
  centeredText(pairHardwareLabel(a.hardwareLabel, b.hardwareLabel), w, colors.subText);
  headerMenu("##hdrmenu", hp, w, pairHardwareLabel(a.hardwareLabel, b.hardwareLabel), {a.id + ".name", b.id + ".name"},
             {a.id + ".color", b.id + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  // Per channel: preamps
  drawPreamp(a, col);
  ImGui::SameLine();
  drawPreamp(b, col);

  // Link icon + per-channel pans (main mix), so L/R can be placed or swapped freely
  const float icon = ImGui::GetFrameHeight();
  const float panW = (w - icon - style.ItemSpacing.x * 2) * 0.5f;
  drawLinkButton(m, layout, a, icon);
  ImGui::SameLine();
  const float panY = ImGui::GetCursorPosY() + icon * 0.2f;
  ImGui::SetCursorPosY(panY);
  drawPan(a, panW, true);
  ImGui::SameLine();
  ImGui::SetCursorPosY(panY);
  drawPan(b, panW, true);

  if (layout.showSends) drawSends(m, layout, a.number, w);

  // Fader section: shared mute / solo, shared fader for the selected mix (sets both channels)
  ImGui::Dummy(ImVec2(0, 4));
  Inset faderPanel(w);
  const std::string mainSend = std::format("mix.main.input.{}", a.number);
  const float half = (w - style.ItemSpacing.x) * 0.5f;
  linkedToggle(m, layout, mainSend + ".mute", "Mute", half, kMuteColor, ui::Icon::Mute);
  ImGui::SameLine();
  linkedToggle(m, layout, mainSend + ".solo", "Solo", half, kSoloColor, ui::Icon::Solo);

  const std::string levelA = std::format("mix.{}.input.{}.level", layout.mix, a.number);
  const std::string levelB = std::format("mix.{}.input.{}.level", layout.mix, b.number);
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelA)) {
    float v = session_.getFloat(levelA).value_or(0.0f);
    const auto meters = meterViews({std::format("input.{}", a.number), std::format("input.{}", b.number)});
    const bool changed =
        ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters, unityDetent(lp));
    linkedFloat(m, layout, levelA, changed, v);
    const float vb = session_.getFloat(levelB).value_or(v);
    if (std::abs(vb - v) > 0.002f) {
      centeredText(std::format("{} | {:.3f}", formatValue(*lp), vb), w, theme::kValueMismatch);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("L and R levels differ; moving the fader sets both");
    } else {
      centeredText(formatValue(*lp), w);
    }
  }
  faderPanel.end();
  markOnSurface();
  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto colors = stripColors(colorOf(session_.param(std::format("mix.{}.color", layout.mix))),
                                  theme::kHeaderMix, layout.colorStrips);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##mixstrip", ImVec2(kMixStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string label = mix == m.mixes.end() ? layout.mix : mix->label;
  // Second line: the physical outputs when the mix has its own name, else "mix out".
  const std::string sub =
      mix != m.mixes.end() && !mix->hardwareLabel.empty() && mix->hardwareLabel != mix->label ? mix->hardwareLabel : "mix out";
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, colors.text);
  centeredText(sub, w, colors.subText);
  headerMenu("##mixmenu", hp, w, mix != m.mixes.end() ? mix->hardwareLabel : layout.mix, {"mix." + layout.mix + ".name"},
             {"mix." + layout.mix + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + layout.mix;
  toggleControl(base + ".mute", "Mute this mix", w, kMuteColor, ui::Icon::Mute);
  if (layout.mix != "main") {  // aux mixes only
    toggleControl(base + ".mono", "MONO", w, kLinkColor);
  }
  const std::string levelId = base + ".level";
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const auto meters = meterViews({base + ".l", base + ".r"});
    const bool changed = ui::fader("mixlevel", &v, ImVec2(w, faderH), theme::kMasterText, meters, unityDetent(lp));
    floatControl(levelId, changed, v);
    centeredText(formatValue(*lp), w);
  }
  ImGui::EndChild();
}

void App::enumCombo(const std::string& id, float width) {
  const auto* p = session_.param(id);
  if (!p || p->info.enumLabels.empty()) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const auto& labels = p->info.enumLabels;
  const auto n = labels.size();
  const float v = session_.getFloat(id).value_or(0.0f);
  const auto current = std::min(n - 1, static_cast<std::size_t>(v * static_cast<float>(n - 1) + 0.5f));
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(std::format("##{}", id).c_str(), labels[current].c_str())) {
    for (std::size_t i = 0; i < n; ++i)
      if (ImGui::Selectable(labels[i].c_str(), i == current) && n > 1)
        (void)session_.set(id, static_cast<float>(i) / static_cast<float>(n - 1));
    ImGui::EndCombo();
  }
}

void App::volumeKnob(const std::string& id, const char* label, float w) {
  const auto* p = session_.param(id);
  if (!p) return;
  centeredText(label, w, theme::kMasterText);
  float v = session_.getFloat(id).value_or(0.0f);
  const float d = std::min(w, 44.0f);
  const auto text = formatValue(*p);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
  const bool changed = ui::knob(id.c_str(), &v, d, text.c_str());
  floatControl(id, changed, v);
}

void App::drawMonitorStrip(float height) {
  ImGui::BeginChild("##monitor", ImVec2(kMonitorStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), theme::kHeaderMonitor, theme::kRadiusFrame);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText("Monitor", w, theme::kText);
  centeredText("interface", w, theme::kHeaderSubtext);
  ImGui::Dummy(ImVec2(0, 4));

  volumeKnob("device.mainOutVolume", "Main Out", w);
  toggleControl("device.mute", "Mute the monitor outputs", half, kMuteColor, ui::Icon::Mute);
  ImGui::SameLine();
  toggleControl("device.dim", "DIM", half, kDimColor);
  ImGui::PushID("spk");
  toggleControl("device.speakerA", "SPK A", half, kSpeakerColor);
  ImGui::SameLine();
  toggleControl("device.speakerB", "SPK B", half, kSpeakerColor);
  ImGui::PopID();

  for (int ph : {1, 2}) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const auto base = std::format("device.phones{}", ph);
    volumeKnob(base + "_volume", ph == 1 ? "Phones 1" : "Phones 2", w);
    enumCombo(base + "_src", w);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("What Phones %d plays", ph);
  }

  ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ImGui::GetWindowHeight() - ImGui::GetFrameHeightWithSpacing() -
                                                          ImGui::GetStyle().WindowPadding.y));
  if (ImGui::Button("Settings", ImVec2(w, 0))) showSettings_ = !showSettings_;
  ImGui::EndChild();
}

void App::drawSettingsWindow() {
  ImGui::SetNextWindowSize(ImVec2(440, 360), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Device settings", &showSettings_)) {
    ImGui::End();
    return;
  }
  // device.* params that are not on the monitor strip
  struct Row {
    const char* id;
    const char* label;
  };
  constexpr Row rows[] = {
      {"device.mixerMode", "Mixer mode"},
      {"device.spdifSource", "S/PDIF output plays"},
      {"device.mainOutVolumeLink", "Main Out knob controls"},
      {"device.adatEnable", "ADAT"},
      {"device.dimLevel", "Dim level"},
      {"device.muteButtonMode", "Mute button mode"},
      {"device.speakerSelectMode", "Speaker select mode"},
      {"device.ledBrightness", "LED brightness"},
  };
  if (ImGui::BeginTable("##settings", 2, ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthFixed, 170);
    ImGui::TableSetupColumn("Value");
    for (const auto& r : rows) {
      const auto* p = session_.param(r.id);
      if (!p) continue;
      ImGui::PushID(r.id);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(r.label);
      ImGui::TableNextColumn();
      if (p->info.kind == ParamKind::Enum) {
        enumCombo(r.id, -1);
      } else if (p->info.kind == ParamKind::Toggle) {
        bool b = session_.getFloat(r.id).value_or(0.0f) >= 0.5f;
        if (ImGui::Checkbox("##v", &b)) (void)session_.set(r.id, b ? 1.0f : 0.0f);
      } else {
        float v = session_.getFloat(r.id).value_or(0.0f);
        std::string text = formatValue(*p);  // shown on the slider; '%' must be doubled for ImGui
        for (std::size_t i = text.find('%'); i != std::string::npos; i = text.find('%', i + 2)) text.insert(i, "%");
        ImGui::SetNextItemWidth(-1);
        const bool changed = ImGui::SliderFloat("##v", &v, 0.0f, 1.0f, text.c_str());
        floatControl(r.id, changed, v);
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void App::headerMenu(const char* popupId, ImVec2 hp, float w, const std::string& title,
                     const std::vector<std::string>& nameIds, const std::vector<std::string>& colorIds) {
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
      ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight())) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    for (std::size_t i = 0; i < nameEdit_.size(); ++i) {
      nameEdit_[i].fill('\0');
      const auto* p = i < nameIds.size() ? session_.param(nameIds[i]) : nullptr;
      if (const auto* s = p ? std::get_if<std::string>(&p->value) : nullptr) {
        std::string clean;
        for (char c : *s)
          if (!(c == ' ' && (clean.empty() || clean.back() == ' '))) clean.push_back(c);
        std::copy_n(clean.begin(), std::min(clean.size(), nameEdit_[i].size() - 1), nameEdit_[i].begin());
      }
    }
    ImGui::OpenPopup(popupId);
  }
  if (!ImGui::BeginPopup(popupId)) return;
  ImGui::TextDisabled("%s  (stored on the device)", title.c_str());
  for (std::size_t i = 0; i < nameIds.size() && i < nameEdit_.size(); ++i) {
    if (!session_.param(nameIds[i])) continue;
    ImGui::PushID(static_cast<int>(i));
    ImGui::SetNextItemWidth(200);
    const bool enter = ImGui::InputText(nameIds.size() > 1 ? (i == 0 ? "L name" : "R name") : "Name", nameEdit_[i].data(),
                                        nameEdit_[i].size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter || ImGui::IsItemDeactivatedAfterEdit()) (void)session_.set(nameIds[i], std::string(nameEdit_[i].data()));
    ImGui::PopID();
  }
  if (!colorIds.empty() && session_.param(colorIds.front())) {
    ImGui::Separator();
    ImGui::TextUnformatted("Color");
    std::uint32_t rgb = 0;
    if (colorPalette(colorOf(session_.param(colorIds.front())), &rgb))
      for (const auto& id : colorIds) (void)session_.set(id, std::format("#{:06X}", rgb));
    if (ImGui::Button("No color"))
      for (const auto& id : colorIds) (void)session_.set(id, std::string{});
  }
  ImGui::EndPopup();
}

void App::drawScenesWindow() {
  ImGui::SetNextWindowSize(ImVec2(380, 400), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Scenes", &showScenes_)) {
    ImGui::End();
    return;
  }
  const auto& scenes = session_.scenes();
  if (std::ranges::find(scenes, selectedScene_) == scenes.end()) selectedScene_.clear();
  ImGui::TextDisabled("Stored on the device. Recall changes the whole mixer.");
  if (!session_.lastScene().empty()) ImGui::Text("Last: %s", session_.lastScene().c_str());

  const float buttonsH = ImGui::GetFrameHeightWithSpacing() * 3 + ImGui::GetStyle().ItemSpacing.y * 2;
  if (ImGui::BeginListBox("##scenes", ImVec2(-1, ImGui::GetContentRegionAvail().y - buttonsH))) {
    for (const auto& s : scenes) {
      if (ImGui::Selectable(s.c_str(), s == selectedScene_, ImGuiSelectableFlags_AllowDoubleClick)) {
        selectedScene_ = s;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) ImGui::OpenPopup("Recall scene?");
      }
    }
    if (scenes.empty()) ImGui::TextDisabled("No scenes (or the device has not answered yet).");
    ImGui::EndListBox();
  }

  const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  ImGui::BeginDisabled(selectedScene_.empty());
  if (ImGui::Button("Recall", ImVec2(half, 0))) ImGui::OpenPopup("Recall scene?");
  ImGui::SameLine();
  if (ImGui::Button("Delete", ImVec2(half, 0))) ImGui::OpenPopup("Delete scene?");
  ImGui::EndDisabled();

  ImGui::SetNextItemWidth(-buttonWidth("Save current") - ImGui::GetStyle().ItemSpacing.x);
  const bool enter = ImGui::InputTextWithHint("##name", "new scene name", sceneName_.data(), sceneName_.size(),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  const std::string newName = sceneName_.data();
  const bool validName = !newName.empty() && newName.find('/') == std::string::npos;
  ImGui::BeginDisabled(!validName);
  if ((ImGui::Button("Save current") || enter) && validName) {
    if (std::ranges::find(scenes, newName) != scenes.end()) {
      ImGui::OpenPopup("Overwrite scene?");
    } else {
      (void)session_.storeScene(newName);
      sceneName_.fill('\0');
    }
  }
  ImGui::EndDisabled();
  if (ImGui::Button("Refresh", ImVec2(-1, 0))) (void)session_.requestScenes();

  auto confirm = [&](const char* title, const std::string& text, const char* ok, auto&& action) {
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(text.c_str());
    if (ImGui::Button(ok, ImVec2(120, 0))) {
      action();
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  };
  confirm("Recall scene?", std::format("Recall \"{}\"?\nThis changes every setting on the device.", selectedScene_), "Recall",
          [&] { (void)session_.recallScene(selectedScene_); });
  confirm("Delete scene?", std::format("Delete \"{}\" from the device?", selectedScene_), "Delete",
          [&] { (void)session_.deleteScene(selectedScene_); });
  confirm("Overwrite scene?", std::format("\"{}\" exists. Replace it with the current mix?", newName), "Overwrite", [&] {
    (void)session_.storeScene(newName);
    sceneName_.fill('\0');
  });
  ImGui::End();
}

void App::drawChannelWindow(const DeviceModel& m, surface::DeviceLayout& layout) {
  ImGui::SetNextWindowSize(ImVec2(420, 520), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Channels", &showChannels_)) {
    ImGui::End();
    return;
  }
  if (ImGui::Button("Show all")) {
    for (const auto& ch : m.inputs) layout.setVisible(ch.number, true);
    markLayoutDirty();
  }
  ImGui::SameLine();
  if (ImGui::Button("Hide all")) {
    for (const auto& ch : m.inputs) layout.setVisible(ch.number, false);
    markLayoutDirty();
  }
  ImGui::SameLine();
  ImGui::TextDisabled("Labels here only change this app.");

  constexpr auto tableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH;
  if (ImGui::BeginTable("##channels", 4, tableFlags)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Show", ImGuiTableColumnFlags_WidthFixed, 40);
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 26);
    ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn("Label");
    ImGui::TableHeadersRow();
    for (const auto& ch : m.inputs) {
      ImGui::PushID(ch.number);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      bool visible = layout.isVisible(ch.number);
      if (ImGui::Checkbox("##vis", &visible)) {
        layout.setVisible(ch.number, visible);
        markLayoutDirty();
      }
      ImGui::TableNextColumn();
      ImGui::Text("%d", ch.number);
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(ch.hardwareLabel.c_str());
      ImGui::TableNextColumn();
      std::array<char, 64> buf{};
      const auto& custom = layout.channels[ch.number].label;
      std::copy_n(custom.begin(), std::min(custom.size(), buf.size() - 1), buf.begin());
      ImGui::SetNextItemWidth(-1);
      const std::string hint = ch.userLabel.empty() ? ch.hardwareLabel : ch.userLabel;
      if (ImGui::InputTextWithHint("##label", hint.c_str(), buf.data(), buf.size())) {
        layout.channels[ch.number].label = buf.data();
        markLayoutDirty();
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void App::drawStatusBar() {
  const auto& log = session_.log();
  std::string text = status_;
  if (midiView()) text = midi_->status();
  else if (text.empty() && !log.empty()) text = log.back().text;
  ImGui::TextDisabled("%s", text.c_str());
  const auto hint = std::format("Shift = fine  |  wheel adjusts  |  {:.0f} fps", ImGui::GetIO().Framerate);
  ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(hint.c_str()).x);
  ImGui::TextDisabled("%s", hint.c_str());
}

// ---- The Scarlett as ADAT expander -----------------------------------------------------

namespace {

// "ADAT 3" -> 3
std::optional<int> adatNumber(const Channel& ch) {
  constexpr std::string_view prefix = "ADAT ";
  if (!ch.hardwareLabel.starts_with(prefix)) return std::nullopt;
  int n = 0;
  const auto* first = ch.hardwareLabel.data() + prefix.size();
  const auto* last = ch.hardwareLabel.data() + ch.hardwareLabel.size();
  if (std::from_chars(first, last, n).ec != std::errc{}) return std::nullopt;
  return n;
}

// Horizontal level bar on the -60..0 dBFS scale, in the meter zone colours.
void hMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const ui::MeterView& v) {
  dl->AddRectFilled(a, b, theme::kSurfaceWell, 1.5f);
  const float w = b.x - a.x;
  auto x = [&](float db) {
    return a.x + w * std::clamp((db - ui::kMeterFloorDb) / -ui::kMeterFloorDb, 0.0f, 1.0f);
  };
  const float level = x(v.db);
  struct Zone {
    float from, to;
    ImU32 color;
  };
  for (const Zone z : {Zone{ui::kMeterFloorDb, -18.0f, theme::kMeterGreen}, Zone{-18.0f, -6.0f, theme::kMeterYellow},
                       Zone{-6.0f, 0.0f, theme::kMeterRed}}) {
    const float x0 = x(z.from), x1 = std::min(level, x(z.to));
    if (x1 > x0) dl->AddRectFilled(ImVec2(x0, a.y), ImVec2(x1, b.y), z.color);
  }
  if (v.peakDb > ui::kMeterFloorDb) {
    const float px = x(v.peakDb);
    dl->AddLine(ImVec2(px, a.y), ImVec2(px, b.y), theme::kMeterPeak, 1.5f);
  }
}

}  // namespace

void App::drawSourceMeters(const Channel& ch, const Channel* partner, float w) {
  const float h = ImGui::GetFrameHeight();
  const auto& st = scarlettStatus_;
  const auto adat = adatNumber(ch);
  const auto out = adat ? scarlettAdatOut(*adat, layouts_.expander.mixerAdatFirst) : std::nullopt;
  if (!out || st.state != ScarlettStatus::State::Connected || !st.model || st.routing.empty()) {
    ImGui::Dummy(ImVec2(w, h));
    return;
  }
  const auto& model = *st.model;
  std::vector<const Channel*> chans{&ch};
  if (partner) chans.push_back(partner);

  const ImVec2 p = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  const float barH = 5.0f, gap = 2.0f;
  const float total = static_cast<float>(chans.size()) * barH + static_cast<float>(chans.size() - 1) * gap;
  float y = p.y + (h - total) * 0.5f;
  std::string tip = "Level at the Scarlett (the ADAT expander), before ADAT:";
  for (const Channel* c : chans) {
    const auto o = scarlettAdatOut(adatNumber(*c).value_or(0), layouts_.expander.mixerAdatFirst);
    if (!o) continue;
    const int dst = scarlett2::destinationIndex(model, {scarlett2::PortType::Adat, *o});
    const int src = dst >= 0 && static_cast<std::size_t>(dst) < st.routing.size() ? st.routing[static_cast<std::size_t>(dst)] : -1;
    const auto srcPort = scarlett2::sourceAt(model, src);
    const bool off = !srcPort || srcPort->type == scarlett2::PortType::None;
    const float lin = !off && static_cast<std::size_t>(src) < st.sourceLevel.size() ? st.sourceLevel[static_cast<std::size_t>(src)] : 0.0f;
    const auto v = smoothMeter(std::format("scarlett.{}", src), lin);
    hMeter(dl, ImVec2(p.x + 2, y), ImVec2(p.x + w - 2, y + barH), off ? ui::MeterView{} : v);
    y += barH + gap;
    tip += off ? std::format("\n  ADAT out {}: nothing routed to it", *o + 1)
               : std::format("\n  {} -> ADAT out {}: {}", scarlett2::sourceName(model, *srcPort), *o + 1,
                             v.db <= ui::kMeterFloorDb ? std::string("silent") : std::format("{:.0f} dBFS", v.db));
  }
  ImGui::InvisibleButton("##srcmeter", ImVec2(w, h));
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip.c_str());
}

std::string App::scarlettProblem() const {
  using enum ScarlettStatus::State;
  const auto& st = scarlettStatus_;
  if (st.state == Failed) return "Scarlett lost";
  if (st.state != Connected || !st.model) return {};
  if (!st.locked) return "Scarlett: clock not locked";
  // An ADAT output with nothing routed to it cuts a mixer channel off.
  for (int o = 0; o < 8 && !st.routing.empty(); ++o) {
    const int dst = scarlett2::destinationIndex(*st.model, {scarlett2::PortType::Adat, o});
    const int src = st.routing[static_cast<std::size_t>(dst)];
    if (src == 0) return std::format("Scarlett: ADAT out {} gets nothing", o + 1);
  }
  return {};
}

void App::drawScarlettWindow() {
  if (!ImGui::Begin("ADAT expander", &showScarlett_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::End();
    return;
  }
  using enum ScarlettStatus::State;
  auto& ex = layouts_.expander;
  const auto before = ex;
  const auto& st = scarlettStatus_;
  const float lw = 130.0f;
  auto row = [&](const char* label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(lw);
  };
  caption("FOCUSRITE SCARLETT");
  row("Use it");
  ImGui::Checkbox("##en", &ex.enabled);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Talk to the Scarlett over USB: its levels on the mixer's ADAT strips, and warnings.\n"
                      "Tormix changes it only when you do so here.");
  row("Feeds the mixer's");
  ImGui::SetNextItemWidth(160);
  if (ImGui::BeginCombo("##adat", ex.mixerAdatFirst == 9 ? "ADAT 9-16" : "ADAT 1-8")) {
    if (ImGui::Selectable("ADAT 1-8", ex.mixerAdatFirst == 1)) ex.mixerAdatFirst = 1;
    if (ImGui::Selectable("ADAT 9-16", ex.mixerAdatFirst == 9)) ex.mixerAdatFirst = 9;
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Which ADAT input of the mixer the Scarlett's ADAT output is plugged into");

  row("Status");
  switch (st.state) {
    case Off: ImGui::TextUnformatted("off"); break;
    case NotFound: ImGui::TextUnformatted("not connected"); break;
    case Paused: ImGui::TextUnformatted(std::format("let go while {} runs", st.message).c_str()); break;
    case Failed:
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "lost: %s", st.message.c_str());
      break;
    case Connected:
      ImGui::TextUnformatted(std::format("{}, firmware {}", st.model ? st.model->name : "?", st.firmware).c_str());
      break;
  }
  if (st.state == Connected && st.model) {
    const auto& model = *st.model;
    row("Clock");
    if (st.locked) ImGui::TextUnformatted("locked");
    else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "NOT locked");
    row("Standalone");
    bool standalone = st.standalone;
    if (ImGui::Checkbox("##standalone", &standalone)) scarlett_->setStandalone(standalone);
    bool hovered = ImGui::IsItemHovered();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", st.standalone ? "keeps its routing without a computer" : "needs a computer to route");
    hovered = hovered || ImGui::IsItemHovered();
    if (hovered)
      ImGui::SetTooltip("On: the Scarlett keeps feeding ADAT when the computer is off or asleep.\n"
                        "Saved in the Scarlett.");
    if (!st.routing.empty()) {
      ImGui::Spacing();
      caption("ADAT OUTPUTS");
      const auto adatSrc = [&](int o) {
        const int dst = scarlett2::destinationIndex(model, {scarlett2::PortType::Adat, o});
        return std::pair{dst, st.routing[static_cast<std::size_t>(dst)]};
      };
      const float comboW = 150.0f;
      for (int o = 0; o < 8; ++o) {
        const auto [dst, src] = adatSrc(o);
        const auto sp = scarlett2::sourceAt(model, src);
        row(std::format("ADAT out {}", o + 1).c_str());
        const std::string name = src == 0 ? "nothing" : sp ? scarlett2::sourceName(model, *sp) : "?";
        ImGui::SetNextItemWidth(comboW);
        if (src == 0) ImGui::PushStyleColor(ImGuiCol_Text, theme::kStateWarning);
        const bool open = ImGui::BeginCombo(std::format("##adatsrc{}", o).c_str(), name.c_str());
        if (src == 0) ImGui::PopStyleColor();
        if (open) {
          for (int i = 0; i < scarlett2::sourceCount(model); ++i) {
            const auto p = scarlett2::sourceAt(model, i);
            if (!p) continue;
            if (i > 0 && p->index == 0) ImGui::Separator();  // a new kind of source
            const std::string label = i == 0 ? "nothing" : scarlett2::sourceName(model, *p);
            if (ImGui::Selectable(label.c_str(), i == src) && i != src) scarlett_->route({{dst, i}});
          }
          ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("-> mixer ADAT %d", ex.mixerAdatFirst + o);
      }
      // The usual expander setup: each input to the ADAT output of the same number.
      std::vector<std::pair<int, int>> straight;
      for (int o = 0; o < 8; ++o) {
        const int in = scarlett2::sourceIndex(model, {scarlett2::PortType::Analogue, o});
        if (const auto [dst, src] = adatSrc(o); src != in) straight.emplace_back(dst, in);
      }
      if (!straight.empty()) {
        ImGui::Dummy(ImVec2(lw - ImGui::GetStyle().ItemSpacing.x, 0));
        ImGui::SameLine();
        if (ImGui::Button("Inputs 1-8 to ADAT 1-8")) scarlett_->route(straight);
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Route Analogue in 1 to ADAT out 1, in 2 to out 2, ... (%zu to change)", straight.size());
      }
    }
    if (st.writing) {
      ImGui::TextDisabled("sending to the Scarlett...");
    } else if (!st.writeError.empty()) {
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Change failed: %s",
                         st.writeError.c_str());
    }
  }
  if (st.state == Paused || st.state == NotFound || st.state == Connected) {
    ImGui::Spacing();
    ImGui::TextDisabled("Focusrite Control 2 and Tormix can't use the Scarlett at the same time;\n"
                        "Tormix lets go while it runs.");
  }
  if (!(ex == before)) markLayoutDirty();
  ImGui::End();
}

}  // namespace tormix::desktop
