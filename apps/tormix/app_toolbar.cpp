// App: the toolbar (views, the device's page, controllers, tools and help) and the status bar.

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
#include "key_bindings.hpp"
#include "midi_view.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

bool App::dawHolds() const { return !dawWatch_.running().empty() && dawOverride_ != dawWatch_.running(); }

// A running DAW holds the devices and Tormix let go of something (the controller, the MIDI
// routing with the instruments' audio): the toolbar's badge and the notifications show it.
bool App::pausedForDaw() const {
  const auto& cs = layouts_.controller;
  const bool anyOn = std::ranges::any_of(cs.surfaces, &surface::SurfaceSettings::enabled);
  return dawHolds() && ((anyOn && cs.releaseForDaw) || cs.pauseMidiForDaw);
}

namespace {
// "Paused for Cubase 14": a filled pill, as tall as a button, to be seen at a glance.
float dawBadgeWidth(const std::string& text) { return ImGui::CalcTextSize(text.c_str()).x + ImGui::GetFrameHeight(); }
void drawDawBadge(const std::string& text) {
  const float h = ImGui::GetFrameHeight();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const ImVec2 size(dawBadgeWidth(text), h);
  ImGui::Dummy(size);
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), theme::kStateWarning, h * 0.5f);
  const ImVec2 t = ImGui::CalcTextSize(text.c_str());
  dl->AddText(ImVec2(at.x + h * 0.5f, at.y + (h - t.y) * 0.5f), theme::kTextOnLit, text.c_str());
}
}  // namespace

float App::controllerButtonsWidth() const {
  float w = ui::iconSegmentWidth();  // the controller
  if (const auto p = devices_.problems(layouts_); !p.empty())
    w += ImGui::CalcTextSize(p.front().c_str()).x + ImGui::GetStyle().ItemSpacing.x;
  if (pausedForDaw())
    w += dawBadgeWidth(std::format("Paused for {}", dawWatch_.running())) + ImGui::CalcTextSize("Take over").x +
         ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x * 2;
  return w;
}

void App::drawControllerButtons() {
  const auto& cs = layouts_.controller;
  const bool anyOn = std::ranges::any_of(cs.surfaces, &surface::SurfaceSettings::enabled);
  if (pausedForDaw()) {
    drawDawBadge(std::format("Paused for {}", dawWatch_.running()));
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s is running and uses the same devices, so this app has let go of%s%s.\nIt takes over again when %s quits.",
                        dawWatch_.running().c_str(), anyOn && cs.releaseForDaw ? " the controller" : "",
                        cs.pauseMidiForDaw ? (anyOn && cs.releaseForDaw ? " and paused its MIDI routing" : " (paused its MIDI routing)") : "",
                        dawWatch_.running().c_str());
    ImGui::SameLine();
    if (ImGui::Button("Take over")) dawOverride_ = dawWatch_.running();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Use the controller and MIDI routing anyway, while %s runs.\nNotes may then sound twice (from both programs).",
                        dawWatch_.running().c_str());
    ImGui::SameLine();
  }
  if (const auto problems = devices_.problems(layouts_); !problems.empty()) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", problems.front().c_str());
    // A device chosen but gone: unplugged, or swapped for another. Clicking opens the list
    // where it is unticked.
    const bool missing = std::ranges::any_of(problems, [](const std::string& p) { return p.ends_with(" not found"); });
    if (missing && ImGui::IsItemClicked()) openPrefs(Prefs::Devices);
    if (ImGui::IsItemHovered()) {
      std::string all;
      for (const auto& p : problems) all += (all.empty() ? "" : "\n") + p;
      if (missing) all += "\nPlugged in again, Tormix takes it up again. Swapped it for another? Click to untick it in Settings > Devices.";
      ImGui::SetTooltip("%s", all.c_str());
    }
    ImGui::SameLine();
  }
  const bool active = surfaces_.anyConnected();
  if (ui::iconSegment("##controller", ui::Icon::Controller, false, active ? kControllerOn : kNeutralOn, ui::Seg::Only))
    openPrefs(Prefs::Controller);
  if (ImGui::IsItemHovered()) {
    std::string text;
    for (std::size_t i = 0; i < cs.surfaces.size(); ++i) {
      const auto* m = surface::surfaceModel(cs.surfaces[i].unit);
      const bool on = surfaces_.connected(i);
      const char* state = !cs.surfaces[i].enabled              ? "off"
                          : on                                 ? "connected"
                          : dawHolds() && cs.releaseForDaw     ? "paused while a DAW runs"
                                                               : "not found";
      text += std::format("\n{}: {}", m ? m->name : "?", state);
    }
    ImGui::SetTooltip("Control surfaces%s", text.empty() ? ": none (click to add one)" : text.c_str());
  }
}

void App::drawViewSwitch(Toolbar& tb) {
  tb.beginGroup("PAGE", ui::iconSegmentWidth() * 3 + 2);
  using V = surface::AppView;
  const std::array items{std::tuple{"##mixer", V::Mixer, ui::Icon::Mixer}, std::tuple{"##midi", V::Midi, ui::Icon::Midi},
                         std::tuple{"##recorder", V::Recorder, ui::Icon::Tape}};
  for (std::size_t i = 0; i < items.size(); ++i) {
    auto [label, id, icon] = items[i];
    if (i) ImGui::SameLine(0, 1);
    if (ui::iconSegment(label, icon, layouts_.view == id, kNeutralOn, segPos(i, items.size())) && layouts_.view != id) {
      layouts_.view = id;
      markLayoutDirty();
    }
    if (ImGui::IsItemHovered()) {
      // The keys as bound now: the view's own key, and for Mixer/MIDI the key that switches between them.
      using C = surface::Command;
      const std::array show{C::ShowMixer, C::ShowMidi, C::ShowRecorder};
      std::string keys;
      if (auto k = keyTextFor(layouts_.shortcuts, show[i]); !k.empty()) keys = std::format("\nKey: {}", keyboardText(k));
      if (auto k = keyTextFor(layouts_.shortcuts, C::ToggleView); i < 2 && !k.empty())
        {
        auto line = keyboardText(k);
        line[0] = 'C';  // it starts the line
        keys += std::format("\n{}: switches between Mixer and MIDI", line);
      }
      ImGui::SetTooltip("%s%s", i == 0   ? "Mixer\nYour devices: mixer, routing, levels"
                                : i == 1 ? "MIDI\nMIDI tracks: keyboards to sound modules"
                                         : "Recorder\nA tape machine for your MIDI tracks and audio inputs",
                        keys.c_str());
    }
  }
  tb.endGroup();
}

void App::drawPageSwitch(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout) {
  const std::array pages{std::pair{surface::DevicePage::Mixer, "Mixer"}, std::pair{surface::DevicePage::Routing, "Routing"}};
  std::vector<std::string> labels{"Mixer", "Routing"};
  tb.beginGroup("", segmentsWidth(labels));
  const auto current = pageOf(m, layout);
  for (std::size_t i = 0; i < pages.size(); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const auto [id, label] = pages[i];
    if (ui::segment(std::format("{}##page", label).c_str(), current == id, kNeutralOn, segPos(i, pages.size())) &&
        current != id) {
      layout.page = id;
      markLayoutDirty();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(i == 0 ? "Mixer: the %s's channel strips and mixes" : "Routing: what feeds each output of the %s",
                        m.info.name.c_str());
  }
  tb.endGroup();
}

void App::drawStatusBar() {
  const auto& log = session().log();
  // A new app message (reel links, sound slots, a failed write...) shows in every view for a
  // while: many come from actions that don't belong to the view shown.
  constexpr double kFreshSeconds = 8;
  if (status_ != statusSeen_) {
    statusSeen_ = status_;
    statusChangedAt_ = ImGui::GetTime();
  }
  const bool fresh = !status_.empty() && ImGui::GetTime() - statusChangedAt_ < kFreshSeconds;
  const auto join = [](std::string a, const std::string& b) { return b.empty() ? a : a.empty() ? b : a + "     " + b; };
  std::string text;
  if (midiView()) {
    // The newer of the two: an app message (a scene recalled) must not hide a later one of
    // the MIDI page's own (the performance it recalled next).
    const auto& own = midi_->status();
    if (own != midiStatusSeen_) {
      midiStatusSeen_ = own;
      midiStatusChangedAt_ = ImGui::GetTime();
    }
    text = fresh && statusChangedAt_ >= midiStatusChangedAt_ ? status_ : own;
  } else if (recorderView()) {
    text = join(recorder_.info(), recorder_.status());
    if (fresh) text = join(text, status_);
  } else {
    text = fresh ? status_ : log.empty() ? std::string() : log.back().text;
  }
  auto hint = std::string("Shift = fine  |  wheel adjusts");
  if (const auto audio = midi_->audioStatus(); !audio.empty()) hint += "  |  " + audio;
  // The frame rate in a slot of its own, as wide as three digits, so nothing left of it moves as it changes.
  std::string fps;
  float fpsWidth = 0.0f;
  if (layouts_.showFps) {
    hint += "  |  ";
    fps = std::format("{:.0f} fps", std::min(ImGui::GetIO().Framerate, 999.0f));
    fpsWidth = ImGui::CalcTextSize("000 fps").x;
  }
  // The message ends before the hint (cut with ".."), never under it; its tooltip shows it all.
  const float right = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x;
  // Placed by its widest form ("CPU 100%"), so the words stay put as the CPU figure changes.
  auto widest = hint;
  if (const auto c = widest.find("CPU "); c != std::string::npos)
    if (const auto pct = widest.find('%', c); pct != std::string::npos) widest.replace(c + 4, pct - c - 4, "100");
  const float hintX = right - fpsWidth - ImGui::CalcTextSize(widest.c_str()).x;
  const float room = hintX - ImGui::GetCursorPosX() - ImGui::GetFontSize();
  const std::string shown = fitText(text, std::max(room, 0.0f));
  ImGui::TextDisabled("%s", shown.c_str());
  if (shown != text && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text.c_str());
  ImGui::SameLine(hintX);
  ImGui::TextDisabled("%s", hint.c_str());
  if (!fps.empty()) {
    ImGui::SameLine(right - ImGui::CalcTextSize(fps.c_str()).x, 0.0f);
    ImGui::TextDisabled("%s", fps.c_str());
  }
}

void App::drawRightGroup(Toolbar& tb, const DeviceModel* m) {
  struct Item {
    const char* id;
    ui::Icon icon;
    bool* flag;
    std::string tip;
  };
  std::vector<Item> items;
  if (m && !midiView()) {
    const std::string name = m->info.name;
    if (!settingRows(*m).empty())
      items.push_back({"##settings", ui::Icon::Gear, &deviceSettings_, std::format("{} settings (stored in the interface)", name)});
  }
  items.push_back({"##tools", ui::Icon::Tools, &toolsMenu_, "Tools: settings, instruments per device, SysEx (backups, firmware)"});
  items.push_back({"##help", ui::Icon::Help, &helpMenu_, "Help: keyboard shortcuts, about Tormix"});
  tb.beginRightGroup(controllerButtonsWidth() + ImGui::GetStyle().ItemSpacing.x +
                     ui::iconSegmentWidth() * static_cast<float>(items.size()) + static_cast<float>(items.size() - 1));
  drawControllerButtons();
  ImGui::SameLine();
  for (std::size_t i = 0; i < items.size(); ++i) {
    auto& it = items[i];
    if (i) ImGui::SameLine(0, 1);
    const bool lit = it.flag == &helpMenu_ ? showAbout_ : it.flag == &toolsMenu_ ? false : *it.flag;
    if (ui::iconSegment(it.id, it.icon, lit, kNeutralOn, segPos(i, items.size()))) {
      *it.flag = !*it.flag;
      anchorWindow(it.flag);
      if (std::exchange(deviceSettings_, false)) {  // the shown device's own settings
        prefsDevice_ = devices_.focused().backend;
        openPrefs(Prefs::Hardware);
      }
    }
    if (it.flag == &toolsMenu_) {
      if (std::exchange(toolsMenu_, false)) ImGui::OpenPopup("##toolsmenu");
      Toolbar::popupBelowItem();
      if (ImGui::BeginPopup("##toolsmenu")) {
        if (ImGui::MenuItem("Settings...", menuKey("Cmd+,").c_str())) openPrefs(Prefs::General);
        ImGui::Separator();
        if (ImGui::MenuItem("Instruments: sound lists per device...")) midi_->showInstruments();
        if (ImGui::MenuItem("SysEx: back up, restore, update firmware...")) midi_->showSysex();
        ImGui::EndPopup();
      }
    }
    if (it.flag == &helpMenu_) {
      if (std::exchange(helpMenu_, false)) ImGui::OpenPopup("##helpmenu");
      anchorWindow(&showAbout_);
      Toolbar::popupBelowItem();
      if (ImGui::BeginPopup("##helpmenu")) {
        if (ImGui::MenuItem("What does a button do?")) help_.open();
        if (ImGui::MenuItem("Commands and their keys")) openPrefs(Prefs::Shortcuts);
        if (ImGui::MenuItem("About Tormix", nullptr, showAbout_)) showAbout_ = !showAbout_;
        ImGui::EndPopup();
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", it.tip.c_str());
  }
  tb.endGroup();
}

float App::windowButtonWidth() const { return std::round(ImGui::GetFrameHeight() * 1.75f); }

void App::drawWindowButtons() {
  // Minimise, maximise (restore), close: flush with the window's top right corner, as tall as
  // the toolbar's first row, drawn the way Windows draws its own (thin glyphs, a red close).
  if (!windowButtons_) return;
  const ImVec2 wp = ImGui::GetWindowPos();
  const float h = toolbarBand_.rowBottom - wp.y;
  if (h <= 0.0f) return;  // the first frame: the band's size isn't known yet
  const float w = windowButtonWidth();
  const float right = wp.x + ImGui::GetWindowWidth();
  const float g = std::round(h * 0.16f);  // half a glyph
  const ImVec2 keep = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  struct Button {
    const char* id;
    const char* tip;
    WindowRequest request;
  };
  const std::array<Button, 3> buttons{{{"##window-minimize", "Minimize", WindowRequest::Minimize},
                                       {"##window-maximize", windowMaximized_ ? "Restore Down" : "Maximize", WindowRequest::Maximize},
                                       {"##window-close", "Close", WindowRequest::Close}}};
  for (std::size_t i = 0; i < buttons.size(); ++i) {
    const auto& b = buttons[i];
    const ImVec2 a(right - static_cast<float>(buttons.size() - i) * w, wp.y);
    const ImVec2 z(a.x + w, a.y + h);
    ImGui::SetCursorScreenPos(a);
    if (ImGui::InvisibleButton(b.id, ImVec2(w, h))) windowRequest_ = b.request;
    ImGui::SetItemTooltip("%s", b.tip);
    const bool close = b.request == WindowRequest::Close;
    // The maximise button: on Windows the system has the mouse there (the snap layouts), and
    // says how it is on it.
    const bool maximize = b.request == WindowRequest::Maximize;
    if (maximize) maximizeButton_ = ImVec4(a.x, a.y, z.x, z.y);
    const bool pressed = ImGui::IsItemActive() || (maximize && maximizeState_ == 2);
    const bool hovered = ImGui::IsItemHovered() || (maximize && maximizeState_ == 1);
    if (pressed) dl->AddRectFilled(a, z, close ? theme::kWindowCloseActive : theme::kWindowButtonActive);
    else if (hovered) dl->AddRectFilled(a, z, close ? theme::kWindowCloseHover : theme::kWindowButtonHover);
    toolbarBand_.groups.emplace_back(a.x, a.y, z.x, z.y);  // a control: no window drag here
    const ImVec2 c(std::floor((a.x + z.x) * 0.5f) + 0.5f, std::floor((a.y + z.y) * 0.5f) + 0.5f);
    const ImU32 ink = theme::kText;
    switch (b.request) {
      case WindowRequest::Minimize: dl->AddLine(ImVec2(c.x - g, c.y), ImVec2(c.x + g, c.y), ink); break;
      case WindowRequest::Maximize:
        if (!windowMaximized_) {
          dl->AddRect(ImVec2(c.x - g, c.y - g), ImVec2(c.x + g, c.y + g), ink);
        } else {  // two windows, one behind the other
          const float o = std::max(2.0f, std::round(g * 0.4f));
          dl->AddRect(ImVec2(c.x - g, c.y - g + o), ImVec2(c.x + g - o, c.y + g), ink);
          const ImVec2 back[] = {ImVec2(c.x - g + o, c.y - g + o), ImVec2(c.x - g + o, c.y - g), ImVec2(c.x + g, c.y - g),
                                 ImVec2(c.x + g, c.y + g - o), ImVec2(c.x + g - o, c.y + g - o)};
          dl->AddPolyline(back, 5, ink, ImDrawFlags_None, 1.0f);
        }
        break;
      default:
        dl->AddLine(ImVec2(c.x - g, c.y - g), ImVec2(c.x + g, c.y + g), ink);
        dl->AddLine(ImVec2(c.x - g, c.y + g), ImVec2(c.x + g, c.y - g), ink);
        break;
    }
  }
  ImGui::SetCursorScreenPos(keep);
}

}  // namespace tormix::desktop
