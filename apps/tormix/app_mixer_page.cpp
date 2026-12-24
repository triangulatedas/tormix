// App: the mixer page: channel strips, mix and aux master strips, the monitor section, scenes and
// the channels shown.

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

namespace {

constexpr float kStripWidth = theme::kSizeStripInput;
constexpr float kMixStripWidth = theme::kSizeStripMix;
constexpr float kMonitorStripWidth = theme::kSizeStripMonitor;
constexpr float kReturnStripWidth = theme::kSizeStripReturn;
constexpr ImU32 kDimColor = theme::kStateDim;
constexpr ImU32 kSpeakerColor = theme::kStateOn;
constexpr ImU32 kPhantomColor = theme::kStatePhantom;
constexpr ImU32 kPadColor = theme::kStatePad;
constexpr ImU32 kLinkColor = theme::kStateLink;
constexpr ImU32 kSoftLinkColor = theme::kStateSoftlink;

// Whether a trim input (no preamp in the path) has 48V and PAD too, as the Quantum HD 8's do.
// Then each strip has a row for those and a row for the linked meters, so the rows line up.
bool trimHasPhantom(const MixerSession& s) {
  const auto& m = s.model();
  if (!m) return false;
  return std::ranges::any_of(m->inputs, [&](const Channel& ch) {
    const std::string in = std::format("input.{}", ch.number);
    return s.param(in + ".trim") && s.param(in + ".phantom") && s.param(in + ".pad");
  });
}

// A strip: a bordered child window, its body tinted when `body` is set.
void beginStrip(const char* id, ImVec2 size, std::optional<ImU32> body) {
  if (body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *body);
  ImGui::BeginChild(id, size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (body) ImGui::PopStyleColor();
}

// A strip's header across `w`: a box in `fill` (framed in `outline` when set) with the title and
// the line under it centred, then a gap. Returns the box's top-left (for its menu and marks).
ImVec2 stripHeader(float w, ImU32 fill, const std::string& title, ImU32 titleColor, const std::string& sub, ImU32 subColor,
                   ImU32 outline = 0) {
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  const ImVec2 end(hp.x + w, hp.y + headerHeight());
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(hp, end, fill, theme::kRadiusFrame);
  if (outline) dl->AddRect(hp, end, outline, theme::kRadiusFrame, 0, 2.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(title, w, titleColor);
  centeredText(sub, w, subColor);
  ImGui::Dummy(ImVec2(0, 4));
  return hp;
}

// The value line of a fader the device won't let be heard: "blocked", why on hover.
void blockedValue(const std::string& why, float w) {
  centeredText("blocked", w, theme::kStateWarning);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", why.c_str());
}

// Fader position of 0 dB, for the detent on fader-curve params; -1 (none) for other params.
float unityDetent(const Param* p) {
  return p && p->info.curve == Curve::Fader ? static_cast<float>(dbToFader(0.0)) : -1.0f;
}

// What the Quantum's solo does (measured on the unit, 2026-12-01).
constexpr const char* kSoloTip = "Solo: in the main mix only the soloed channels play.\nAux mixes are not affected.";

// Why the device won't let a channel be heard ("" = it will): its read-only input.N.blocked.
std::string blockedWhy(const MixerSession& ses, std::initializer_list<int> channels) {
  for (const int n : channels)
    if (const auto* p = n > 0 ? ses.param(std::format("input.{}.blocked", n)) : nullptr)
      if (const auto* s = std::get_if<std::string>(&p->value); s && !s->empty()) return *s;
  return {};
}
// Why the mixer doesn't feed a mix right now ("" = it does): its read-only mix.<id>.blocked.
std::string mixBlockedWhy(const MixerSession& ses, const std::string& mixId) {
  if (const auto* p = ses.param(std::format("mix.{}.blocked", mixId)))
    if (const auto* s = std::get_if<std::string>(&p->value)) return *s;
  return {};
}
// A warning triangle at the right of a strip's header, the reason on hover.
void blockedMark(ImVec2 headerPos, float width, const std::string& why) {
  auto* dl = ImGui::GetWindowDrawList();
  const float r = 6.0f;
  const ImVec2 c(headerPos.x + width - r - 4.0f, headerPos.y + r + 4.0f);
  dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x - r, c.y + r * 0.8f), ImVec2(c.x + r, c.y + r * 0.8f), theme::kStateWarning);
  dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.25f), theme::kSurfaceWell, 1.6f);
  dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.55f), 1.0f, theme::kSurfaceWell);
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(c.x - r - 2, c.y - r - 2), ImVec2(c.x + r + 2, c.y + r + 2))) ImGui::SetTooltip("%s", why.c_str());
}

}  // namespace

void App::floatControl(const std::string& id, bool changed, float value) { floatControl(std::span(&id, 1), changed, value); }

void App::floatControl(std::span<const std::string> ids, bool changed, float value) {
  if (ImGui::IsItemActivated())
    for (const auto& i : ids) session().beginEdit(i);
  if (changed)
    for (const auto& i : ids) setParam(i, value);
  if (ImGui::IsItemDeactivated())
    for (const auto& i : ids) session().endEdit(i);
}

bool App::toggleWidget(const std::string& id, const char* label, float width, unsigned int color,
                       std::optional<ui::Icon> icon, bool* wasOn) {
  if (!session().param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return false;
  }
  *wasOn = on(session(), id);
  ImGui::PushID(id.c_str());
  const ImVec2 size(width, ImGui::GetFrameHeight());
  const bool clicked = icon ? ui::iconToggle("##t", *icon, *wasOn, size, color) : ui::toggle(label, *wasOn, size, color);
  if (icon && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label);
  ImGui::PopID();
  return clicked;
}

void App::toggleControl(const std::string& id, const char* label, float width, unsigned int color,
                        std::optional<ui::Icon> icon) {
  if (bool wasOn = false; toggleWidget(id, label, width, color, icon, &wasOn)) setParam(id, wasOn ? 0.0f : 1.0f);
}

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

void App::stripSelection(int n) {
  // A click where there is no control selects the channel, as a MIDI track is selected.
  if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered())
    selectedInput_ = n;
  if (selectedInput_ != n) return;
  // The same outline as a selected MIDI track, just inside the strip's edge.
  const float th = 2.5f;
  const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
  auto* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), false);
  dl->AddRect(ImVec2(wp.x + th * 0.5f, wp.y + th * 0.5f), ImVec2(wp.x + ws.x - th * 0.5f, wp.y + ws.y - th * 0.5f),
              theme::kSelectPrimary, ImGui::GetStyle().ChildRounding, 0, th);
  dl->PopClipRect();
}

void App::markOnSurface() {
  if (!markStrip_) return;
  const ImVec2 wp = ImGui::GetWindowPos();
  const float w = ImGui::GetWindowWidth();
  auto* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(wp, ImVec2(wp.x + w, wp.y + 4), false);
  dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + theme::kSizeMark), theme::kSurfaceMark);
  dl->PopClipRect();
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + w, wp.y + 6))) ImGui::SetTooltip("On the controllers' faders");
}

void App::drawToolbar(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout) {
  auto popupBelowItem = [] { Toolbar::popupBelowItem(); };

  // FADERS: what the faders control, Main L/R or one of the chosen aux mixes.
  auto mixTitle = [&layout](const Mix& mix) {
    const auto name = layout.mixLabelFor(mix);
    return name == mix.hardwareLabel || mix.hardwareLabel.empty() ? name : std::format("{} ({})", name, mix.hardwareLabel);
  };
  std::vector<const Mix*> faderMixes;
  const bool hasMixes = !m.mixes.empty();  // a device without a mixer (an interface's routing only)
  for (const auto& mix : m.mixes)  // main, the chosen aux mixes, and whatever is shown right now
    if (mix.id == "main" || layout.activeRoutes.contains(mix.id) || mix.id == layout.mix) faderMixes.push_back(&mix);
  // The aux mixes to use: each gets a send knob on every channel and an aux master strip.
  auto auxChecklist = [&] {
    ImGui::TextDisabled("Each gets a place here, a send knob on every channel and an aux master strip");
    ImGui::Separator();
    for (const auto& mix : m.mixes) {
      if (mix.id == "main") continue;
      bool use = layout.activeRoutes.contains(mix.id);
      const auto why = mixBlockedWhy(session(), mix.id);
      if (!why.empty()) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
      if (ImGui::Checkbox(std::format("{}##{}", mixTitle(mix), mix.id).c_str(), &use)) {
        if (use) layout.activeRoutes.insert(mix.id);
        else layout.activeRoutes.erase(mix.id);
        markLayoutDirty();
      }
      if (!why.empty()) {
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", why.c_str());
      }
    }
  };
  if (hasMixes) {
    // One dropdown: the mix the faders control, then the aux mixes you use; the list of
    // aux mixes to use is in it too.
    const float w = std::round(ImGui::GetFrameHeight() * 7.0f);
    tb.beginGroup("", w);
    const auto curIt = std::ranges::find(m.mixes, layout.mix, &Mix::id);
    const Mix* cur = curIt != m.mixes.end() ? &*curIt : faderMixes.front();
    auto swatchOf = [&](const Mix& mix) { return mix.id == "main" ? theme::kControlOn : mixColor(mix.id); };
    if (ui::dropButton("##mixdrop", cur->label, w, {ui::Icon::Fader, 0, swatchOf(*cur), 0})) ImGui::OpenPopup("##mixlist");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(cur->id == "main" ? "Faders control the main mix" : "Faders control the sends to %s  (G toggles)",
                        mixTitle(*cur).c_str());
    popupBelowItem();
    if (ImGui::BeginPopup("##mixlist")) {
      caption("FADERS CONTROL");
      for (const auto* mix : faderMixes) {
        // A mix the mixer doesn't feed now (the Quantum's ADAT Out mixes in Analog Out): greyed,
        // still choosable, as its sends are kept.
        const auto why = mixBlockedWhy(session(), mix->id);
        if (!why.empty()) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        const bool picked = ui::dropItem(std::format("##fm{}", mix->id).c_str(), layout.mixLabelFor(*mix),
                                         !why.empty() ? std::string("not fed now")
                                         : mix->hardwareLabel == layout.mixLabelFor(*mix) ? std::string{}
                                                                                           : mix->hardwareLabel,
                                         mix->id == layout.mix, 0, swatchOf(*mix));
        if (!why.empty()) {
          ImGui::PopStyleColor();
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", why.c_str());
        }
        if (picked) {
          showMix(layout, mix->id);
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::Separator();
      if (ImGui::BeginMenu("Aux mixes you use")) {
        auxChecklist();
        ImGui::EndMenu();
      }
      ImGui::EndPopup();
    }
    // The same checklist on its own, where a strip's SENDS asked for it (at the mouse).
    if (std::exchange(openRoutes_, false)) ImGui::OpenPopup("##auxmixes");
    if (ImGui::BeginPopup("##auxmixes")) {
      caption("AUX MIXES YOU USE");
      auxChecklist();
      ImGui::EndPopup();
    }
    tb.endGroup();
  }

  // SCENE: the device's mix (stored on the device) and the channels shown with it, then the
  // channel options. Beside it "All channels": everything on screen for a moment, recalls nothing.
  {
    const bool hasScenes = m.caps.scenes;
    const float w = std::round(ImGui::GetFrameHeight() * 6.5f);
    tb.beginGroup("", w + 1.0f + ui::iconSegmentWidth());
    const std::string current = !hasScenes                ? std::string("Channels")
                                : layout.activeScene.empty() ? std::string("No scene")
                                                             : layout.activeScene + (layout.sceneModified ? " *" : "");
    if (ui::dropButton("##scenedrop", current, w, {ui::Icon::Scenes})) {
      ImGui::OpenPopup("##scenelist");
      if (hasScenes) (void)session().requestScenes();  // the list comes as an event; the popup shows it then
    }
    anchorWindow(&showChannels_);
    if (ImGui::IsItemHovered()) {
      if (!hasScenes) ImGui::SetTooltip("Which channels are shown (the %s has no scenes)", m.info.name.c_str());
      else if (layout.sceneModified)
        ImGui::SetTooltip("Scene: the %s's mix and the channels shown\n* channels shown or hidden since it was stored",
                          m.info.name.c_str());
      else ImGui::SetTooltip("Scene: the %s's mix and the channels shown", m.info.name.c_str());
    }
    popupBelowItem();
    if (ImGui::BeginPopup("##scenelist")) {
      if (hasScenes) {
        caption("SCENES");
        const auto& scenes = session().scenes();
        if (scenes.empty()) ImGui::TextDisabled("No scenes on the %s yet (or it has not answered)", m.info.name.c_str());
        for (std::size_t i = 0; i < scenes.size(); ++i) {
          const auto& name = scenes[i];
          const auto it = layout.sceneChannels.find(name);
          std::string shown = it == layout.sceneChannels.end()
                                  ? std::string("all channels")
                                  : std::format("{} channel{}", it->second.size(), it->second.size() == 1 ? "" : "s");
          if (i < 8) shown = std::format("F{}  {}", i + 1, shown);
          if (ui::dropItem(std::format("##scene{}", name).c_str(), name, shown, name == layout.activeScene)) {
            recallScene(m, layout, name);
            ImGui::CloseCurrentPopup();
          }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Recall: the mix on the %s and its channels", m.info.name.c_str());
        }
        ImGui::Separator();
        const bool onDevice = std::ranges::find(scenes, layout.activeScene) != scenes.end();
        if (ImGui::MenuItem(std::format("Store \"{}\"", layout.activeScene).c_str(), nullptr, false, onDevice))
          storeScene(m, layout, layout.activeScene);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
          ImGui::SetTooltip("Stores the mix as it is now and the channels shown");
        if (ImGui::MenuItem("Store as a new scene...")) showNewScene_ = true;
        if (ImGui::MenuItem(std::format("Delete \"{}\"...", layout.activeScene).c_str(), nullptr, false, onDevice))
          showDeleteScene_ = true;
        ImGui::Separator();
      }
      if (ImGui::MenuItem("Choose channels...", nullptr, showChannels_)) showChannels_ = !showChannels_;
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
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##allchannels", ui::Icon::Eye, layout.showAll, kNeutralOn, ui::Seg::Only))
      layout.showAll = !layout.showAll;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(layout.showAll ? "All channels: on. Click to show the scene's channels again"
                                       : "All channels: show every channel for a moment (changes and recalls nothing)");
    tb.endGroup();
  }

  if (showNewScene_) {
    ImGui::OpenPopup("New scene");
    showNewScene_ = false;
    sceneName_.fill('\0');
  }
  if (ImGui::BeginPopupModal("New scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextDisabled("Stores the %s's mix as it is now and the channels shown.", m.info.name.c_str());
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("Name", sceneName_.data(), sceneName_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string n = sceneName_.data();
    const bool valid = !n.empty() && n.find('/') == std::string::npos;
    const bool taken = std::ranges::find(session().scenes(), n) != session().scenes().end();
    if (taken) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Replaces the scene of that name");
    ImGui::BeginDisabled(!valid);
    if (ImGui::Button(taken ? "Replace" : "Store") || (enter && valid)) {
      storeScene(m, layout, n);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  if (showDeleteScene_) {
    ImGui::OpenPopup("Delete scene?");
    showDeleteScene_ = false;
  }
  if (ImGui::BeginPopupModal("Delete scene?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Delete \"%s\" from the %s?", layout.activeScene.c_str(), m.info.name.c_str());
    if (ImGui::Button("Delete", ImVec2(120, 0))) {
      if (busyWithScenes(session())) {
        // not now: the status says why
      } else if (auto r = session().deleteScene(layout.activeScene); r) {
        status_ = std::format("Scene deleted: {}", layout.activeScene);
        layout.sceneDeleted(layout.activeScene);
        markLayoutDirty();
      } else {
        status_ = "Deleting the scene failed: " + r.error().message;
      }
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  // SHOW: optional strip sections.
  if (hasMixes) {
    tb.beginGroup("", ui::jackSegmentWidth() * 2.0f + 1.0f);
    const std::array items{std::tuple{"Aux sends##show", &layout.showSends, "Aux sends: a knob per aux mix on every channel strip"},
                           std::tuple{"Aux masters##show", &layout.showReturns,
                                      "Aux masters: a strip per aux mix beside Main L/R, its output level"}};
    for (std::size_t i = 0; i < items.size(); ++i) {
      auto [label, flag, tip] = items[i];
      if (i) ImGui::SameLine(0, 1);
      if (ui::jackSegment(label, i == 0, *flag, segPos(i, items.size()))) {
        *flag = !*flag;
        markLayoutDirty();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    }
    tb.endGroup();
  }

}

void App::drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto returns = layout.showReturns ? activeRoutes(m, layout) : std::vector<const Mix*>{};
  // A device without a mixer (an interface's routing) has no mix strip; no monitor section, no monitor strip.
  const bool hasMix = m.find(std::format("mix.{}.level", layout.mix)) != nullptr;  // a master to show (the Scarlett's mixes have none)
  const bool hasMonitor = m.find("device.mainOutVolume") || m.find("device.phones1_volume") || m.find("output.1.volume") ||
                          m.info.backend == "system";
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float mixW = sp + (hasMix ? kMixStripWidth + sp : 0.0f) + (hasMonitor ? kMonitorStripWidth + sp : 0.0f) +
                     static_cast<float>(returns.size()) * (kReturnStripWidth + sp);
  ImGui::BeginChild("##strips", ImVec2(ImGui::GetContentRegionAvail().x - mixW, height), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  int shown = 0;
  for (const auto* ch : shownStrips(m, layout)) {
    if (shown > 0) ImGui::SameLine();
    markStrip_ = devices_.focused().backend == devices_.controllerBackend() && std::ranges::any_of(surfaces_.inputRanges(), [&](const auto& r) {
                   return shown >= r.first && shown < r.first + r.second;
                 });
    drawInputStrip(m, layout, *ch, stripH);
    markStrip_ = false;
    ++shown;
  }
  if (shown == 0) ImGui::TextDisabled("No channels visible. Recall a scene, show all channels (the eye), or choose channels.");
  ImGui::EndChild();

  for (const auto* mix : returns) {
    ImGui::SameLine();
    drawReturnStrip(layout, *mix, height);
  }
  if (hasMix) {
    ImGui::SameLine();
    drawMixStrip(m, layout, height);
  }
  if (hasMonitor) {
    ImGui::SameLine();
    drawMonitorStrip(height);
  }
}

void App::linkedFloat(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, bool changed,
                      float value) {
  floatControl(surface::linkedTargets(layout, m, id), changed, value);
}

void App::linkedToggle(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id,
                       const char* label, float width, unsigned int color, std::optional<ui::Icon> icon) {
  if (bool wasOn = false; toggleWidget(id, label, width, color, icon, &wasOn))
    for (const auto& i : surface::linkedTargets(layout, m, id)) setParam(i, wasOn ? 0.0f : 1.0f);
}

std::optional<std::uint32_t> App::channelColor(int channel) const {
  return colorOf(session().param(std::format("input.{}.color", channel)));
}

ImU32 App::mixColor(const std::string& mixId) const {
  if (auto c = colorOf(session().param(std::format("mix.{}.color", mixId)))) return fromRgb(*c);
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
  // The caption opens the list of aux mixes, so sends can be added and removed after the first.
  if (ImGui::IsItemHovered()) {
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::SetTooltip("Click: choose the aux mixes that get a send knob");
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) openRoutes_ = true;
  }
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
    if (const auto* p = session().param(id)) {
      float v = session().getFloat(id).value_or(0.0f);
      const float x0 = ImGui::GetCursorPosX();
      ImGui::SetCursorPosX(x0 + (col - d) * 0.5f);
      const ImVec2 kp = ImGui::GetCursorScreenPos();
      bool changed = ui::knob("send", &v, d, "", mixColor(mix.id), false, unityDetent(p));
      {  // aux name under the knob, small so most names fit
        const std::string name = fitText(layout.mixLabelFor(mix), col, captionSize());
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), captionSize(),
                                            ImVec2(kp.x + (d - captionWidth(name.c_str())) * 0.5f, kp.y + d + 1.0f),
                                            theme::kSendLabel, name.c_str());
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        v = 0.0f;  // double-click: send off (-inf)
        changed = true;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s send: %s  (double-click = off)", layout.mixLabelFor(mix).c_str(), shownValue(*p).c_str());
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

void App::drawStripSections(const DeviceModel& m, const surface::DeviceLayout* layout, const std::string& prefix, float w) {
  std::vector<std::pair<std::string, std::vector<const Param*>>> sections;
  for (auto it = m.params.lower_bound(prefix); it != m.params.end() && it->first.starts_with(prefix); ++it) {
    const auto& group = it->second.info.group;
    if (!group.starts_with(kStripGroup)) continue;
    const auto name = group.substr(kStripGroup.size());
    auto s = std::ranges::find(sections, name, &std::pair<std::string, std::vector<const Param*>>::first);
    if (s == sections.end()) s = sections.insert(sections.end(), {name, {}});
    s->second.push_back(&it->second);
  }
  // Inputs line up: every input strip has every input section, as empty room where it has none
  // of its own (USB/BT without a low cut), and each as tall as the tallest of its kind was last
  // frame.
  const bool input = prefix.starts_with("input.");
  std::vector<std::string> order;
  if (input) {
    for (auto it = m.params.lower_bound("input."); it != m.params.end() && it->first.starts_with("input."); ++it)
      if (const auto& g = it->second.info.group; g.starts_with(kStripGroup))
        if (auto name = g.substr(kStripGroup.size()); !std::ranges::contains(order, name)) order.push_back(std::move(name));
  } else {
    for (const auto& sec : sections) order.push_back(sec.first);
  }
  if (order.empty()) return;
  if (sectionHeights_.frame != ImGui::GetFrameCount()) {
    sectionHeights_.frame = ImGui::GetFrameCount();
    sectionHeights_.last = std::exchange(sectionHeights_.now, {});
  }
  const auto& style = ImGui::GetStyle();
  const int cols = w >= 90.0f ? 3 : 2;
  const float col = (w - style.ItemSpacing.x * static_cast<float>(cols - 1)) / static_cast<float>(cols);
  const float d = std::min(col - 4.0f, 30.0f);
  auto write = [&](const std::string& id, bool changed, float v) {
    if (layout) linkedFloat(m, *layout, id, changed, v);
    else floatControl(id, changed, v);
  };
  ImGui::PushID(prefix.c_str());
  for (const auto& name : order) {
    // Short sections start open, long ones (a 9-band EQ) folded; the choice holds for every strip.
    const auto key = std::format("{}:{}", input ? "input" : "mix", name);
    const auto heightKey = std::format("{}/{}", m.info.id, key);
    const float tallest = input ? sectionHeights_.last[heightKey] : 0.0f;
    const auto sec = std::ranges::find(sections, name, &std::pair<std::string, std::vector<const Param*>>::first);
    if (sec == sections.end()) {  // another input's section
      if (tallest > style.ItemSpacing.y) ImGui::Dummy(ImVec2(w, tallest - style.ItemSpacing.y));
      continue;
    }
    const auto& params = sec->second;
    bool& open = sectionOpen_.try_emplace(key, params.size() <= 4).first->second;
    const float y0 = ImGui::GetCursorPosY();
    ImGui::PushID(name.c_str());
    ImGui::Dummy(ImVec2(0, 4));
    Inset panel(w);
    std::string title = name;
    for (auto& c : title) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (!open) title += " +";
    caption(title.c_str(), w);
    if (ImGui::IsItemHovered()) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImGui::SetTooltip(open ? "Click: fold %s on every strip" : "Click: show %s on every strip", name.c_str());
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) open = !open;
    }
    if (open) {
      int k = 0;  // knobs in the current row
      for (const Param* p : params) {
        const auto& id = p->info.id;
        const std::string label = p->info.label.empty() ? id.substr(id.find_last_of('.') + 1) : p->info.label;
        if (p->info.kind == ParamKind::Enum || p->info.kind == ParamKind::Toggle) {  // a row of its own
          k = 0;
          if (p->info.kind == ParamKind::Enum) enumCombo(id, w);
          else toggleControl(id, label.c_str(), w, kNeutralOn);
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s: %s", label.c_str(), shownValue(*p).c_str());
          continue;
        }
        if (p->info.kind != ParamKind::Continuous) continue;
        if (k % cols) ImGui::SameLine();
        ++k;
        ImGui::BeginGroup();
        ImGui::PushID(id.c_str());
        // Around zero (EQ, balance): the arc from the centre, a detent there, double-click to it.
        const bool centred = p->info.min < 0.0 && p->info.max > 0.0 && std::abs(p->info.min + p->info.max) < 1e-9;
        float v = session().getFloat(id).value_or(0.0f);
        const float x0 = ImGui::GetCursorPosX();
        ImGui::SetCursorPosX(x0 + (col - d) * 0.5f);
        const ImVec2 kp = ImGui::GetCursorScreenPos();
        bool changed = ui::knob("k", &v, d, "", 0, centred, centred ? 0.5f : -1.0f);
        if (centred && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
          v = 0.5f;
          changed = true;
        }
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("%s %s: %s%s", name.c_str(), label.c_str(), shownValue(*p).c_str(),
                            centred ? "  (double-click = centre)" : "");
        const std::string shortLabel = fitText(label, col, captionSize());
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), captionSize(),
                                            ImVec2(kp.x + (d - captionWidth(shortLabel.c_str())) * 0.5f, kp.y + d + 1.0f),
                                            theme::kSendLabel, shortLabel.c_str());
        write(id, changed, v);
        ImGui::PopID();
        ImGui::EndGroup();
      }
    }
    panel.end();
    ImGui::PopID();
    if (input) {
      const float h = ImGui::GetCursorPosY() - y0;
      auto& now = sectionHeights_.now[heightKey];
      now = std::max(now, h);
      if (tallest - h > style.ItemSpacing.y) ImGui::Dummy(ImVec2(w, tallest - h - style.ItemSpacing.y));
    }
  }
  ImGui::PopID();
}

void App::drawReturnStrip(surface::DeviceLayout& layout, const Mix& mix, float height) {
  const auto colors = stripColors(colorOf(session().param(std::format("mix.{}.color", mix.id))), theme::kHeaderMix,
                                  layout.colorStrips);
  ImGui::PushID(mix.id.c_str());
  beginStrip("##return", ImVec2(kReturnStripWidth, height), colors.body);
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 hp = stripHeader(w, colors.header, layout.mixLabelFor(mix), colors.text,
                                mix.hardwareLabel != layout.mixLabelFor(mix) ? mix.hardwareLabel : "return", colors.subText,
                                layout.mix == mix.id ? theme::kSelectPrimary : 0u);
  // Left-click the header: show this mix on all faders (like the Mix menu). Right-click: rename/color.
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()))) {
    ImGui::SetTooltip("Click: show %s on all faders  |  right-click: name and color", layout.mixLabelFor(mix).c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) showMix(layout, layout.mix == mix.id ? std::string("main") : mix.id);
  }
  headerMenu("##retmenu", hp, w, mix.hardwareLabel, {"mix." + mix.id + ".name"}, {"mix." + mix.id + ".color"});

  const std::string base = "mix." + mix.id;
  ImGui::BeginDisabled(mixerBypassed(session()));
  toggleControl(base + ".mute", "Mute this mix", w, kMuteColor, ui::Icon::Mute);
  toggleControl(base + ".mono", "MONO", w, kLinkColor);
  drawStripSections(*session().model(), nullptr, base + ".", w);
  busFader("retlevel", base, w, colors.header);
  ImGui::EndDisabled();
  ImGui::EndChild();
  ImGui::PopID();
}

std::optional<ui::MeterView> App::meterView(const std::string& id) {
  auto level = session().meter(id);
  const auto& m = session().model();
  // A playback channel of the interface Tormix plays through: Tormix's own level there too,
  // which the device may not meter (a Scarlett's playback that no output takes).
  if (const auto own = ownPlaybackLevel(id)) level = std::max(level.value_or(0.0f), *own);
  if (!level) return std::nullopt;
  return meters_.smooth((m ? m->info.id : std::string{}) + "/" + id, *level);  // per device
}

std::optional<float> App::ownPlaybackLevel(const std::string& meterId) const {
  const auto& m = session().model();
  if (!m || outputPeaks_.empty() || m->info.id != midi_->streamMixer() || !meterId.starts_with("input.")) return std::nullopt;
  int number = 0;
  const auto digits = std::string_view(meterId).substr(6);
  if (std::from_chars(digits.data(), digits.data() + digits.size(), number).ec != std::errc{}) return std::nullopt;
  // The k-th playback channel is the stream's k-th output.
  std::size_t k = 0;
  for (const auto& ch : m->inputs) {
    if (ch.kind != ChannelKind::Playback) continue;
    if (ch.number == number) return k < outputPeaks_.size() ? std::optional<float>(outputPeaks_[k]) : std::nullopt;
    ++k;
  }
  return std::nullopt;
}

std::optional<App::StripFader> App::stripFader(const char* id, const std::string& levelId, float w, float valueH, ImU32 accent,
                                               std::span<const std::string> meterIds, bool disabled, bool record) {
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  const auto* lp = session().param(levelId);
  if (!lp) return std::nullopt;
  StripFader f{lp, session().getFloat(levelId).value_or(0.0f), false};
  const auto meters = meterViews(meterIds);
  ImGui::BeginDisabled(disabled);
  f.changed = ui::fader(id, &f.value, ImVec2(w, faderH), accent, meters, unityDetent(lp), record);
  ImGui::EndDisabled();
  return f;
}

void App::busFader(const char* id, const std::string& base, float w, ImU32 accent) {
  const std::string levelId = base + ".level";
  const std::array meterIds{base + ".l", base + ".r"};
  if (const auto f = stripFader(id, levelId, w, ImGui::GetTextLineHeightWithSpacing(), accent, meterIds)) {
    floatControl(levelId, f->changed, f->value);
    centeredText(shownValue(*f->param), w);
  }
}

std::vector<ui::MeterView> App::meterViews(std::span<const std::string> ids) {
  std::vector<ui::MeterView> out;
  for (const auto& id : ids)
    if (auto m = meterView(id)) out.push_back(*m);
  return out;
}

bool App::hasPreamp(int number, ChannelKind kind) {
  if (kind != ChannelKind::Analog || !session().param(std::format("input.{}.gain", number))) return false;
  const auto id = std::format("input.{}.x.preampactive", number);
  return !session().param(id) || session().getFloat(id).value_or(1.0f) > 0.5f;
}

bool App::hasTrim(int number, ChannelKind kind) {
  return kind == ChannelKind::Analog && session().param(std::format("input.{}.trim", number));
}

void App::drawPreamp(const Channel& ch, float w, const Channel* partner) {
  const std::string in = std::format("input.{}", ch.number);
  const float d = std::min(w, 46.0f);
  if (const auto& m = session().model(); m && !m->caps.preamps && !session().param(in + ".trim")) return;  // nothing to show
  const bool twoRows = trimHasPhantom(session());  // 48V/PAD and the linked meters, each in its own row
  auto blankRow = [&] { ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight())); };
  ImGui::BeginGroup();
  ImGui::PushID(ch.number);
  if (hasPreamp(ch.number, ch.kind)) {
    float g = session().getFloat(in + ".gain").value_or(0.0f);
    const auto text = shownValue(*session().param(in + ".gain"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    const bool changed = ui::knob("gain", &g, d, text.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preamp gain, 0 to +75 dB");
    floatControl(in + ".gain", changed, g);
    const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    toggleControl(in + ".phantom", "48V", half, kPhantomColor);
    ImGui::SameLine();
    toggleControl(in + ".pad", "PAD", half, kPadColor);
    if (twoRows) drawLinkMeters(ch, partner, w);
  } else if (const auto* tp = session().param(in + ".trim"); tp && hasTrim(ch.number, ch.kind)) {
    // Line inputs without a preamp: trim, -12..+12 dB around 0 dB.
    float t = session().getFloat(in + ".trim").value_or(0.5f);
    const auto text = shownValue(*tp);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    bool changed = ui::knob("trim", &t, d, text.c_str(), 0, true, 0.5f);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      t = 0.5f;
      changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Trim, -12 to +12 dB  (double-click = 0 dB)");
    floatControl(in + ".trim", changed, t);
    // 48V and PAD when the device has them here too (the Quantum HD 8's trim inputs, as in
    // Universal Control).
    if (session().param(in + ".phantom") && session().param(in + ".pad")) {
      const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
      toggleControl(in + ".phantom", "48V", half, kPhantomColor);
      ImGui::SameLine();
      toggleControl(in + ".pad", "PAD", half, kPadColor);
    } else if (twoRows) {
      blankRow();
    }
    drawLinkMeters(ch, partner, w);
  } else {
    // No working trim (digital inputs): the knob's room, then the meters of the device that
    // feeds it (the Scarlett behind ADAT), lined up with the preamps.
    ImGui::Dummy(ImVec2(w, d + ImGui::GetTextLineHeight()));
    if (twoRows) blankRow();
    drawLinkMeters(ch, partner, w);
  }
  ImGui::PopID();
  ImGui::EndGroup();
}

void App::drawPan(const Channel& ch, float w, bool enabled) {
  // One pan per channel on the Quantum; it applies to every mix (PROTOCOL.md "Aux mixes").
  const std::string id = std::format("mix.main.input.{}.pan", ch.number);
  ImGui::PushID(ch.number);
  if (enabled && session().param(id)) {
    float p = session().getFloat(id).value_or(0.5f);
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
  if (enabled && session().param(panL) && session().param(panR)) {
    float width = surface::widthFromPans(session().getFloat(panL).value_or(0.0f), session().getFloat(panR).value_or(1.0f));
    const bool changed = ui::stereoWidth("w", &width, w);
    if (ImGui::IsItemActivated()) {
      session().beginEdit(panL);
      session().beginEdit(panR);
    }
    if (changed) {
      const auto [l, r] = surface::pansForWidth(width);
      setParam(panL, l);
      setParam(panR, r);
      // Universal Control also sends the width itself, as stereopan on both channels.
      for (const int n : {first, second})
        if (const auto id = std::format("input.{}.x.stereopan", n); session().param(id)) setParam(id, width);
    }
    if (ImGui::IsItemDeactivated()) {
      session().endEdit(panL);
      session().endEdit(panR);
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
  const bool canHardware = pairExists && session().param(linkId);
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
      setParam(linkId, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Software link", "this app", sw, !sw)) {
      if (hw) setParam(linkId, 0.0f);  // device unlinks; pans become free
      layout.setSoftLink(first, true);
      // Start from a normal stereo image; each pan can then be moved freely.
      const auto panA = std::format("mix.main.input.{}.pan", first);
      const auto panB = std::format("mix.main.input.{}.pan", second);
      if (session().param(panA)) setParam(panA, 0.0f);
      if (session().param(panB)) setParam(panB, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Unlink", nullptr, false, hw || sw)) {
      layout.setSoftLink(first, false);
      if (hw) setParam(linkId, 0.0f);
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
  beginStrip("##strip", ImVec2(kStripWidth, height), colors.body);
  const float w = ImGui::GetContentRegionAvail().x;

  // Header: label, in the channel color (or by channel kind when none is set)
  const std::string label = stripName(layout, ch, partner);
  const auto hw = stripSource(ch, partner);
  const ImVec2 hp = stripHeader(w, colors.header, label, colors.text, hw == label ? std::string{} : hw,  // no name of its own: once is enough
                                colors.subText);
  {
    std::vector<std::string> ids{ch.id};
    if (const int pn = partner ? partner->number : ch.stereoPartner.value_or(0); pn > 0) ids.push_back(std::format("input.{}", pn));
    std::vector<std::string> names, cols;
    for (const auto& i : ids) {
      names.push_back(i + ".name");
      cols.push_back(i + ".color");
    }
    headerMenu("##hdrmenu", hp, w, hw, names, cols, [&] { recordMenuItem(m, layout, n); });
  }
  if (recorder_.onTape(recordId(m, n))) recorder_.renameAudio(recordId(m, n), label);
  // The mixer switched off: the preamp and the recorder still work, the mix controls don't.
  const bool mixerOff = mixerBypassed(session());
  auto blocked = blockedWhy(session(), {n, partner ? partner->number : 0});
  if (blocked.empty() && mixerOff) blocked = kMixerOffWhy;
  if (!blocked.empty()) blockedMark(hp, w, blocked);

  drawPreamp(ch, w, partner);
  drawStripSections(m, &layout, ch.id + ".", w);
  ImGui::BeginDisabled(mixerOff);
  // Link icon + pan; a hardware-linked pair has a stereo width instead (its two pans move symmetrically).
  const float icon = ImGui::GetFrameHeight();
  const float panW = w - icon - ImGui::GetStyle().ItemSpacing.x;
  drawLinkButton(m, layout, ch, icon);
  ImGui::SameLine();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + icon * 0.2f);
  if (ch.stereoPartner) drawWidth(ch, panW, true);
  else drawPan(ch, panW, true);

  if (layout.showSends) drawSends(m, layout, n, w);
  ImGui::EndDisabled();

  // Fader section: mute / solo (channel-wide on the Quantum, stored under the main mix), fader, value
  ImGui::Dummy(ImVec2(0, 4));
  Inset faderPanel(w);
  const std::string mainSend = std::format("mix.main.input.{}", n);
  // Mute, Solo and Record (the recorder), a third each, as M S R on a console.
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float third = (w - 2.0f * sp) / 3.0f;
  const std::string inMixer = std::format("input.{}.mixer", n);
  ImGui::BeginDisabled(mixerOff);
  if (!session().param(mainSend + ".mute") && session().param(inMixer)) {
    // A mixer without mute/solo whose inputs are routed into it (Scarlett): in it or not.
    linkedToggle(m, layout, inMixer, "In mix", w - third - sp, kNeutralOn);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(on(session(), inMixer) ? "In the mixer. Click to take it out (frees its mixer input)"
                                               : "Not in the mixer. Click (or move the fader) to add it");
  } else {
    linkedToggle(m, layout, mainSend + ".mute", "Mute", third, kMuteColor, ui::Icon::Mute);
    ImGui::SameLine();
    linkedToggle(m, layout, mainSend + ".solo", kSoloTip, third, kSoloColor, ui::Icon::Solo);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  recordButton(m, layout, n, third);

  const std::string levelId = std::format("mix.{}.input.{}.level", layout.mix, n);
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  std::vector<std::string> meterIds{std::format("input.{}", n)};
  if (partner) meterIds.push_back(std::format("input.{}", partner->number));
  if (const auto f = stripFader("level", levelId, w, valueH, colors.header, meterIds, !blocked.empty(),
                                recorder_.recordMarked(recordId(m, n)))) {
    linkedFloat(m, layout, levelId, f->changed && blocked.empty(), f->value);
    const bool outOfMixer = session().param(inMixer) && !on(session(), inMixer);
    if (!blocked.empty()) {
      blockedValue(blocked, w);
    } else {
      centeredText(outOfMixer ? std::string("not in mix") : shownValue(*f->param), w, outOfMixer ? theme::kTextMuted : 0u);
      if (outOfMixer && ImGui::IsItemHovered()) ImGui::SetTooltip("Not in the mixer: moving the fader adds it");
    }
  } else {
    ImGui::Dummy(ImVec2(w, std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH)));
    centeredText("-", w);
  }
  faderPanel.end();
  markOnSurface();
  stripSelection(n);

  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                              float height) {
  const auto& style = ImGui::GetStyle();
  const auto colors = stripColors(channelColor(a.number), kindColor(a.kind), layout.colorStrips);
  // Double width only when each side has controls of its own (preamp, trim, pan); otherwise
  // (a Scarlett) the pair is one ordinary strip.
  auto ownControls = [&](const Channel& c) {
    const auto in = std::format("input.{}", c.number);
    if (session().param(in + ".gain") || session().param(in + ".trim") ||
        session().param(std::format("mix.main.input.{}.pan", c.number)))
      return true;
    for (auto it = m.params.lower_bound(in + "."); it != m.params.end() && it->first.starts_with(in + "."); ++it)
      if (it->second.info.group.starts_with(kStripGroup)) return true;  // an EQ, a compressor
    return false;
  };
  const bool perChannel = ownControls(a) || ownControls(b);
  ImGui::PushID(a.number);
  beginStrip("##softstrip", ImVec2(perChannel ? kStripWidth * 2 + style.ItemSpacing.x : kStripWidth, height), colors.body);
  const float w = ImGui::GetContentRegionAvail().x;
  const float col = (w - style.ItemSpacing.x) * 0.5f;

  // Header spans both channels; an outline marks "linked in software".
  const ImVec2 hp = stripHeader(w, colors.header, stripName(layout, a, &b), colors.text, stripSource(a, &b), colors.subText,
                                kSoftLinkColor);
  headerMenu("##hdrmenu", hp, w, pairHardwareLabel(a.hardwareLabel, b.hardwareLabel), {a.id + ".name", b.id + ".name"},
             {a.id + ".color", b.id + ".color"}, [&] { recordMenuItem(m, layout, a.number); });
  const bool mixerOff = mixerBypassed(session());
  auto blocked = blockedWhy(session(), {a.number, b.number});
  if (blocked.empty() && mixerOff) blocked = kMixerOffWhy;
  if (!blocked.empty()) blockedMark(hp, w, blocked);

  const float icon = ImGui::GetFrameHeight();
  if (perChannel) {
    // Per channel: preamps
    drawPreamp(a, col);
    ImGui::SameLine();
    drawPreamp(b, col);
    // ... and their EQ, dynamics and the like.
    ImGui::BeginGroup();
    drawStripSections(m, &layout, a.id + ".", col);
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    drawStripSections(m, &layout, b.id + ".", col);
    ImGui::EndGroup();
    ImGui::BeginDisabled(mixerOff);

    // Link icon + per-channel pans (main mix), so L/R can be placed or swapped freely
    const float panW = (w - icon - style.ItemSpacing.x * 2) * 0.5f;
    drawLinkButton(m, layout, a, icon);
    ImGui::SameLine();
    const float panY = ImGui::GetCursorPosY() + icon * 0.2f;
    ImGui::SetCursorPosY(panY);
    drawPan(a, panW, true);
    ImGui::SameLine();
    ImGui::SetCursorPosY(panY);
    drawPan(b, panW, true);
  } else {
    // As a single strip lays out its link icon and pan line, so the rows line up.
    ImGui::BeginDisabled(mixerOff);
    drawLinkButton(m, layout, a, icon);
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + icon * 0.2f);
    drawPan(a, w - icon - style.ItemSpacing.x, true);
  }

  if (layout.showSends) drawSends(m, layout, a.number, w);
  ImGui::EndDisabled();

  // Fader section: shared mute / solo, shared fader for the selected mix (sets both channels)
  ImGui::Dummy(ImVec2(0, 4));
  Inset faderPanel(w);
  const std::string mainSend = std::format("mix.main.input.{}", a.number);
  const float sp = style.ItemSpacing.x, third = (w - 2.0f * sp) / 3.0f;  // Mute, Solo, Record
  const std::string inMixA = std::format("input.{}.mixer", a.number), inMixB = std::format("input.{}.mixer", b.number);
  ImGui::BeginDisabled(mixerOff);
  if (!session().param(mainSend + ".mute") && session().param(inMixA)) {
    // In the mixer or not, for both (Scarlett).
    const bool in = on(session(), inMixA) && on(session(), inMixB);
    if (ui::toggle("In mix", in, ImVec2(w - third - sp, ImGui::GetFrameHeight()), kNeutralOn)) {
      setParam(inMixA, in ? 0.0f : 1.0f);
      setParam(inMixB, in ? 0.0f : 1.0f);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(in ? "Both in the mixer. Click to take them out" : "Not both in the mixer. Click to add them");
  } else {
    linkedToggle(m, layout, mainSend + ".mute", "Mute", third, kMuteColor, ui::Icon::Mute);
    ImGui::SameLine();
    linkedToggle(m, layout, mainSend + ".solo", kSoloTip, third, kSoloColor, ui::Icon::Solo);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  recordButton(m, layout, a.number, third);

  const std::string levelA = std::format("mix.{}.input.{}.level", layout.mix, a.number);
  const std::string levelB = std::format("mix.{}.input.{}.level", layout.mix, b.number);
  const std::array meterIds{std::format("input.{}", a.number), std::format("input.{}", b.number)};
  if (const auto f = stripFader("level", levelA, w, ImGui::GetTextLineHeightWithSpacing() + 4.0f, colors.header, meterIds,
                                !blocked.empty(), recorder_.recordMarked(recordId(m, a.number)))) {
    const float v = f->value;
    linkedFloat(m, layout, levelA, f->changed && blocked.empty(), v);
    const float vb = session().getFloat(levelB).value_or(v);
    if (!blocked.empty()) {
      blockedValue(blocked, w);
    } else if (std::abs(vb - v) > 0.002f) {
      centeredText(std::format("{} | {:.3f}", shownValue(*f->param), vb), w, theme::kValueMismatch);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("L and R levels differ; moving the fader sets both");
    } else {
      centeredText(shownValue(*f->param), w);
    }
  }
  faderPanel.end();
  markOnSurface();
  stripSelection(a.number);
  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto colors = stripColors(colorOf(session().param(std::format("mix.{}.color", layout.mix))),
                                  theme::kHeaderMix, layout.colorStrips);
  beginStrip("##mixstrip", ImVec2(kMixStripWidth, height), colors.body);
  const float w = ImGui::GetContentRegionAvail().x;
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string label = mix == m.mixes.end() ? layout.mix : layout.mixLabelFor(*mix);
  // Second line: the physical outputs when the mix has its own name, else "mix out".
  const std::string sub =
      mix != m.mixes.end() && !mix->hardwareLabel.empty() && mix->hardwareLabel != label ? mix->hardwareLabel : "mix out";
  const ImVec2 hp = stripHeader(w, colors.header, label, colors.text, sub, colors.subText);
  headerMenu("##mixmenu", hp, w, mix != m.mixes.end() ? mix->hardwareLabel : layout.mix, {"mix." + layout.mix + ".name"},
             {"mix." + layout.mix + ".color"});
  if (const auto why = mixBlockedWhy(session(), layout.mix); !why.empty()) blockedMark(hp, w, why);

  const std::string base = "mix." + layout.mix;
  ImGui::BeginDisabled(mixerBypassed(session()));
  toggleControl(base + ".mute", "Mute this mix", w, kMuteColor, ui::Icon::Mute);
  if (layout.mix != "main") {  // aux mixes only
    toggleControl(base + ".mono", "MONO", w, kLinkColor);
  }
  drawStripSections(m, nullptr, base + ".", w);
  busFader("mixlevel", base, w, theme::kMasterText);
  ImGui::EndDisabled();
  ImGui::EndChild();
}

void App::enumCombo(const std::string& id, float width) {
  const auto* p = session().param(id);
  if (!p || p->info.enumLabels.empty()) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const auto& labels = p->info.enumLabels;
  const auto n = labels.size();
  const float v = session().getFloat(id).value_or(0.0f);
  const auto current = std::min(n - 1, static_cast<std::size_t>(v * static_cast<float>(n - 1) + 0.5f));
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(std::format("##{}", id).c_str(), labels[current].c_str())) {
    for (std::size_t i = 0; i < n; ++i)
      if (ImGui::Selectable(labels[i].c_str(), i == current) && i != current && n > 1)
        setParam(id, enumValue(i, n));
    ImGui::EndCombo();
  }
}

void App::volumeKnob(const std::string& id, const char* label, float w) {
  const auto* p = session().param(id);
  if (!p) return;
  centeredText(label, w, theme::kMasterText);
  float v = session().getFloat(id).value_or(0.0f);
  const float d = std::min(w, 44.0f);
  const auto text = shownValue(*p);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
  const bool changed = ui::knob(id.c_str(), &v, d, text.c_str());
  floatControl(id, changed, v);
}

// A device's outputs as numbered pairs ("output.<p>.volume/.mute/.knob", Scarlett): monitor
// mute/dim, then per pair a volume knob with mute and "follows the knob" under it.
void App::drawOutputsSection(float w) {
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  const bool soft = session().model() && session().model()->info.backend == "system";
  toggleControl("device.mute", soft ? "Mute every mix (in Tormix)" : "Mute the outputs that follow the monitor knob", half,
                kMuteColor, ui::Icon::Mute);
  ImGui::SameLine();
  toggleControl("device.dim", "DIM", half, kDimColor);
  if (soft && ImGui::IsItemHovered()) ImGui::SetTooltip("Dim every mix by 20 dB (in Tormix)");
  // Per output pair: a volume and/or a mute, as the device has them (a plain interface's
  // driver may offer only a mute).
  for (int pair = 1; session().param(std::format("output.{}.volume", pair)) || session().param(std::format("output.{}.mute", pair));
       ++pair) {
    const auto base = std::format("output.{}", pair);
    const auto* vp = session().param(base + ".volume");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::PushID(pair);
    if (vp) {
      const bool knob = on(session(), base + ".knob");
      ImGui::BeginDisabled(knob);
      volumeKnob(base + ".volume", vp->info.label.c_str(), w);
      ImGui::EndDisabled();
      if (knob && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s follows the front-panel monitor knob", vp->info.label.c_str());
    }
    toggleControl(base + ".mute", "Mute (the interface's own)", half, kMuteColor, ui::Icon::Mute);
    if (session().param(base + ".knob")) {
      ImGui::SameLine();
      toggleControl(base + ".knob", "KNOB", half, kNeutralOn);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Follow the front-panel monitor knob");
    }
    ImGui::PopID();
  }
  drawPlayingMeter(w);
}

// What the interface plays, every program's sound with Tormix's (Linux: PipeWire's monitor of
// its outputs). Only where the backend sends it ("device.out.l/r"), at the strip's foot.
void App::drawPlayingMeter(float w) {
  const auto l = meterView("device.out.l"), r = meterView("device.out.r");
  if (!l || !r) return;
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  caption("ALL PLAYING", w);
  const float h = std::max(40.0f, ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ItemSpacing.y);
  const float barW = std::min(10.0f, (w - 6.0f) * 0.5f);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float x = p.x + (w - (barW * 2.0f + 3.0f)) * 0.5f;
  auto* dl = ImGui::GetWindowDrawList();
  ui::meterBar(dl, ImVec2(x, p.y), ImVec2(x + barW, p.y + h), *l, true);
  ui::meterBar(dl, ImVec2(x + barW + 3.0f, p.y), ImVec2(x + barW * 2.0f + 3.0f, p.y + h), *r, true);
  ImGui::Dummy(ImVec2(w, h));
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Everything the interface plays: Tormix and every other program (a browser, a player), together.\n"
                      "Only a meter: other programs' levels are set in them or in the system's sound settings.");
}

void App::drawMonitorStrip(float height) {
  beginStrip("##monitor", ImVec2(kMonitorStripWidth, height), std::nullopt);
  const float w = ImGui::GetContentRegionAvail().x;
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  (void)stripHeader(w, theme::kHeaderMonitor, "Monitor", theme::kText, "interface", theme::kHeaderSubtext);

  if (!session().param("device.mainOutVolume")) {
    drawOutputsSection(w);
    ImGui::EndChild();
    return;
  }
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

  ImGui::EndChild();
}

void App::headerMenu(const char* popupId, ImVec2 hp, float w, const std::string& title,
                     const std::vector<std::string>& nameIds, const std::vector<std::string>& colorIds,
                     const std::function<void()>& extra) {
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
      ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight())) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    for (std::size_t i = 0; i < nameEdit_.size(); ++i) {
      nameEdit_[i].fill('\0');
      const auto* p = i < nameIds.size() ? session().param(nameIds[i]) : nullptr;
      if (const auto* s = p ? std::get_if<std::string>(&p->value) : nullptr) {
        std::string clean;
        for (char c : *s)
          if (!(c == ' ' && (clean.empty() || clean.back() == ' '))) clean.push_back(c);
        copyToBuffer(nameEdit_[i], clean);
      }
    }
    ImGui::OpenPopup(popupId);
  }
  if (!ImGui::BeginPopup(popupId)) return;
  ImGui::TextDisabled("%s  (stored on the device)", title.c_str());
  for (std::size_t i = 0; i < nameIds.size() && i < nameEdit_.size(); ++i) {
    if (!session().param(nameIds[i])) continue;
    ImGui::PushID(static_cast<int>(i));
    ImGui::SetNextItemWidth(200);
    const bool enter = ImGui::InputText(nameIds.size() > 1 ? (i == 0 ? "L name" : "R name") : "Name", nameEdit_[i].data(),
                                        nameEdit_[i].size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter || ImGui::IsItemDeactivatedAfterEdit()) setParam(nameIds[i], std::string(nameEdit_[i].data()));
    ImGui::PopID();
  }
  if (!colorIds.empty() && session().param(colorIds.front())) {
    ImGui::Separator();
    ImGui::TextUnformatted("Color");
    std::uint32_t rgb = 0;
    if (colorPalette(colorOf(session().param(colorIds.front())), &rgb))
      for (const auto& id : colorIds) setParam(id, std::format("#{:06X}", rgb));
    if (ImGui::Button("No color"))
      for (const auto& id : colorIds) setParam(id, std::string{});
  }
  if (extra) extra();
  ImGui::EndPopup();
}

void App::recallScene(const DeviceModel& m, surface::DeviceLayout& layout, const std::string& name) {
  auto* s = devices_.sessionOf(m.info.id);
  if (!s || busyWithScenes(*s)) return;
  if (auto r = s->recallScene(name); !r) {
    status_ = "Scene recall failed: " + r.error().message;
    return;
  }
  layout.sceneRecalled(name, m);
  layout.showAll = false;
  markLayoutDirty();
  status_ = std::format("Scene: {}", name);
}

void App::storeScene(const DeviceModel& m, surface::DeviceLayout& layout, const std::string& name) {
  auto* s = devices_.sessionOf(m.info.id);
  if (!s || busyWithScenes(*s)) return;
  if (auto r = s->storeScene(name); !r) {
    status_ = "Storing the scene failed: " + r.error().message;
    return;
  }
  layout.sceneStored(name, m);
  markLayoutDirty();
  status_ = std::format("Scene stored: {}", name);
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
      bool visible = layout.isChosen(ch.number);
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
      copyToBuffer(buf, custom);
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

void App::drawLinkMeters(const Channel& ch, const Channel* partner, float w) {
  const float h = ImGui::GetFrameHeight();
  std::vector<DeviceSet::LinkedSource> sources;
  for (const Channel* c : {&ch, partner})
    if (c)
      if (auto l = devices_.linkedSource(layouts_, *c)) sources.push_back(std::move(*l));
  if (sources.empty()) {
    ImGui::Dummy(ImVec2(w, h));
    return;
  }
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  // The link mark: two chain links, so the borrowed meter never passes for this device's own.
  const float markW = 14.0f;
  {
    const float cy = p0.y + h * 0.5f, x = p0.x + 2.0f;
    dl->AddRect(ImVec2(x, cy - 3.5f), ImVec2(x + 7.0f, cy + 1.5f), theme::kStateLink, 2.5f, 0, 1.5f);
    dl->AddRect(ImVec2(x + 4.0f, cy - 1.5f), ImVec2(x + 11.0f, cy + 3.5f), theme::kStateLink, 2.5f, 0, 1.5f);
  }
  const ImVec2 p(p0.x + markW, p0.y);
  w -= markW;
  if (!sources.front().session) {
    // Other gear: no level to show, just where it comes from.
    const std::string text = fitText(std::format("from {}", sources.front().device), w - 4);
    dl->AddText(ImVec2(p.x + 2, p.y + (h - ImGui::GetTextLineHeight()) * 0.5f), theme::kTextMuted, text.c_str());
    ImGui::InvisibleButton("##linkmeter", ImVec2(w + markW, h));
    if (ImGui::IsItemHovered()) {
      std::string outs;
      for (const auto& l : sources) outs += (outs.empty() ? "" : ", ") + l.paramId;
      ImGui::SetTooltip("Cabled from %s (%s).\nTormix can't read its level: it has no connection to it.\n\nSet up under Settings > Devices.",
                        sources.front().device.c_str(), outs.c_str());
    }
    return;
  }
  const float barH = 5.0f, gap = 2.0f;
  const auto n = static_cast<float>(sources.size());
  float y = p.y + (h - (n * barH + (n - 1) * gap)) * 0.5f;
  std::string tip = std::format("Linked: cabled from the {}.\nIts level there, before it arrives here:", sources.front().device);
  for (const auto& l : sources) {
    const auto* param = l.session->param(l.paramId);
    const bool off = !param || enumIndex(*param) == 0;
    const auto v = meters_.smooth(l.session->model()->info.id + "/" + l.paramId, l.session->meter(l.paramId).value_or(0.0f));
    hMeter(dl, ImVec2(p.x + 2, y), ImVec2(p.x + w - 2, y + barH), off ? ui::MeterView{} : v);
    y += barH + gap;
    const std::string out = param && !param->info.label.empty() ? param->info.label : l.paramId;
    tip += off ? std::format("\n  {}: nothing routed to it", out)
               : std::format("\n  {} -> {}: {}", shownValue(*param), out,
                             v.db <= ui::kMeterFloorDb ? std::string("silent") : std::format("{:.0f} dBFS", v.db));
  }
  ImGui::InvisibleButton("##linkmeter", ImVec2(w + markW, h));
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n\nSet up under Settings > Devices.", tip.c_str());
}

}  // namespace tormix::desktop
