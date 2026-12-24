// App: the Settings window and its General, Controller, DAW and Commands pages.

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
#include "platform_shell.hpp"

namespace tormix::desktop {

namespace {

using Row = std::pair<const char*, const char*>;
constexpr auto kKeyLab = std::to_array<Row>({
    {"Faders 1-8, select buttons, Solo, Mute", "the strips"},
    {"Select button held a second", "MIDI and recorder: the select buttons become the track's 8 sound slots, and back"},
    {"Save, then a slot", "store the track's sound in that slot (the same again empties it)"},
    {"Encoders 1-8", "the strips"},
    {"< > below the display", "what the encoders do: Pan, Track, Send, Plug-in, EQ"},
    {"Prev / Next", "select the previous / next track (with Live lit: move the faders by 8)"},
    {"Jog wheel", "the selected track's sound (push: load it); in the recorder the playhead, its push: zoom, then the sound (it changes as you turn)"},
    {"Rewind / Forward", "wind back / forward"},
    {"Stop, Play, Record", "the recorder: stop, play / pause, record"},
    {"Loop", "loop between the markers"},
    {"Punch In / Punch Out", "punch in / out"},
    {"Save", "save what the view shows: the scene, the performance, the reel (in slot mode: store a sound)"},
    {"Fader 9", "the level of the mix the faders control"},
    {"Encoder 9", "the aux mix's level"},
    {"Display", "what you move; else the performance and track"},
    {"Metro", "the click (metronome) on/off"},
    {"Undo", "free"},
});
constexpr auto kMap = std::to_array<Row>({
    {"Faders, Mute, Solo, Select, REC, encoders", "the strips (REC: record on its track)"},
    {"Bank / Channel", "move the faders along"},
    {"Pan, Track, Send, Inst, Plug-in, EQ", "what the encoders do"},
    {"Inputs, Aux, MIDI Tracks, Audio Tracks", "the app's view: mixer, mixer on the aux mix, MIDI, recorder"},
    {"F1 - F8", "mixer: scenes 1-8; MIDI: performances 1-8; recorder: nothing"},
    {"Rewind / Forward", "wind back / forward (with Shift: previous / next performance)"},
    {"Stop, Play, Record", "the recorder (Shift+Stop: panic, Shift+Record: ARMED)"},
    {"Marker", "the left marker (with Shift: the right one)"},
    {"Cycle", "loop between the markers"},
    {"Drop", "punch in / out"},
    {"Jog wheel, Enter, Cancel", "browse the setlist; in the recorder the playhead (Zoom: zoom)"},
    {"Flip", "mixer: the faders on Main L/R or the last aux mix"},
    {"Save", "save what the view shows: mixer the scene, MIDI the performance, recorder the reel (lit: changes to save)"},
    {"Name/Value", "what the scribble strips show"},
    {"Master fader", "the level of the mix the faders control"},
});

}  // namespace

void App::drawControllerPrefs() {
  auto& cs = layouts_.controller;
  const auto before = cs;
  const float lw = 90.0f, w = 300.0f;
  auto row = [&](const char* label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(lw);
    ImGui::SetNextItemWidth(w);
  };
  caption("CONNECTED CONTROLLERS");
  ImGui::SameLine();
  if (ui::iconSegment("##ctlhelp", ui::Icon::Help, false, theme::kControlOn, ui::Seg::Only)) help_.open();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("What does a button do? Press any control on a controller to see");
  midi_->drawSupportedControllers(surfaces_.connectedUnits());
  ImGui::Dummy(ImVec2(0, 10));
  caption("CONTROL SURFACES");
  ImGui::TextDisabled("Mackie Control units for the mixer, the MIDI tracks and the recorder. Several can work at\n"
                      "once (an X-Touch and a KeyLab, say): each has its own faders, bank and modes; the\n"
                      "transport is the same on all of them.");
  ImGui::Dummy(ImVec2(0, 4));
  const auto ports = surfaces_.portChoices();
  std::optional<std::size_t> remove;
  for (std::size_t i = 0; i < cs.surfaces.size(); ++i) {
    auto& set = cs.surfaces[i];
    ImGui::PushID(static_cast<int>(i));
    const auto* model = surface::surfaceModel(set.unit);
    row("Unit");
    if (ImGui::BeginCombo("##unit", model ? std::string(model->name).c_str() : "Choose ...")) {
      for (const auto& m : surface::kSurfaceModels)
        if (ImGui::Selectable(std::string(m.name).c_str(), model && model->id == m.id)) {
          set.unit = m.id;
          if (!m.defaultPort.empty()) set.port = m.defaultPort;
        }
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
      const std::string_view id = model ? model->id : "";
      ImGui::SetTooltip("%s", id == "xtouch"       ? "In MC mode over USB\n(hold SELECT 1 while switching it on to choose)"
                              : id == "keylab-mk2" ? "Its DAW port, with the DAW mode set to Cubase\n(works in Cubase and Tormix without switching)"
                                                   : "Any unit that speaks Mackie Control (MCU): faders, buttons,\nencoders and its display");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Remove")) remove = i;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop using this control surface (it goes dark)");
    row("Port");
    if (ImGui::BeginCombo("##port", set.port.c_str())) {
      for (const auto& name : ports)
        if (ImGui::Selectable(name.c_str(), name == set.port)) set.port = name;
      ImGui::EndCombo();
    }
    row("Use it");
    if (ui::segment("On##ctl", set.enabled, kControllerOn, ui::Seg::First)) set.enabled = true;
    ImGui::SameLine(0, 1);
    if (ui::segment("Off##ctl", !set.enabled, kNeutralOn, ui::Seg::Last)) set.enabled = false;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Status");
    ImGui::SameLine(lw);
    const bool connected = surfaces_.connected(i);
    const bool dup = std::ranges::any_of(cs.surfaces.begin(), cs.surfaces.begin() + static_cast<std::ptrdiff_t>(i),
                                         [&](const surface::SurfaceSettings& o) { return o.enabled && o.port == set.port; });
    const auto warn = ImGui::ColorConvertU32ToFloat4(theme::kStateWarning);
    if (!set.enabled) ImGui::TextDisabled("off");
    else if (dup) ImGui::TextColored(warn, "that port is used above already");
    else if (connected) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "connected");
    else if (dawHolds() && cs.releaseForDaw) ImGui::TextColored(warn, "paused: %s is running", dawWatch_.running().c_str());
    else ImGui::TextColored(warn, "%s", set.unit == "xtouch"       ? "not found (switched on, in MC mode, USB?)"
                                        : set.unit == "keylab-mk2" ? "not found (switched on, USB, DAW mode Cubase?)"
                                                                   : "not found (switched on, USB, Mackie Control mode?)");
    const bool keylab = model && model->id == "keylab-mk2";
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + lw);
    if (ImGui::TreeNode("What its buttons do")) {
      if (ImGui::BeginTable("##map", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        const std::span<const Row> rows = keylab ? std::span<const Row>(kKeyLab) : std::span<const Row>(kMap);
        for (const auto& [button, what] : rows) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(button);
          ImGui::TableNextColumn();
          ImGui::TextDisabled("%s", what);
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }
    ImGui::Separator();
    ImGui::PopID();
  }
  if (remove) cs.surfaces.erase(cs.surfaces.begin() + static_cast<std::ptrdiff_t>(*remove));
  if (ImGui::Button("+ Add a control surface")) {
    // The first known unit whose port is there and not used yet; else an X-Touch to set up.
    surface::SurfaceSettings add{"xtouch", "X-Touch INT", true};
    for (const auto& m : surface::kSurfaceModels)
      if (!m.defaultPort.empty() && std::ranges::contains(ports, std::string(m.defaultPort)) &&
          std::ranges::none_of(cs.surfaces, [&](const auto& o) { return o.port == m.defaultPort; })) {
        add = {std::string(m.id), std::string(m.defaultPort), true};
        break;
      }
    cs.surfaces.push_back(add);
  }
  ImGui::Dummy(ImVec2(0, 8));
  if (std::ranges::any_of(cs.surfaces, [](const auto& s) { return s.unit != "keylab-mk2"; })) {
    caption("ENCODERS");  // the KeyLab's jog wheel loads sounds: no Sound mode on its encoders
    midi_->drawControllerOptions();
    ImGui::Dummy(ImVec2(0, 8));
  }
  caption("BUTTONS");
  ImGui::TextDisabled("Free buttons (Write, Nudge, Replace, Read, Trim, Touch, Latch, Group ...) can run commands: Settings > Commands > MIDI.");
  ImGui::Dummy(ImVec2(0, 10));
  caption("OTHER CONTROLLERS");
  midi_->drawControllerProfiles();
  if (cs != before) markLayoutDirty();
}

void App::drawDawPrefs() {
  auto& cs = layouts_.controller;
  const auto before = cs;
  caption("WHEN A DAW IS RUNNING");
  ImGui::TextDisabled("Cubase, Nuendo, Logic, Live, Bitwig, Studio One, Reaper, Pro Tools ...");
  ImGui::Dummy(ImVec2(0, 4));
  ImGui::Checkbox("Let go of the control surfaces", &cs.releaseForDaw);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The DAW drives the X-Touch, KeyLab ... while it runs; Tormix takes them back when the DAW quits");
  ImGui::Checkbox("Pause MIDI routing and the software instruments", &cs.pauseMidiForDaw);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("So notes don't sound twice (from Tormix and the DAW), and the DAW gets the audio interface\n"
                      "to itself. When the DAW quits, every track's sound is sent again and the instruments play.");
  ImGui::Dummy(ImVec2(0, 4));
  if (!dawWatch_.running().empty())
    ImGui::TextDisabled("Running now: %s%s", dawWatch_.running().c_str(), dawHolds() ? "" : " (you took over)");
  else
    ImGui::TextDisabled("No DAW is running now");
  if (cs != before) markLayoutDirty();
}

void App::drawGeneralPrefs() {
  caption("TORMIX");
  if (ImGui::Checkbox(std::format("Keep running in the {} when the window is closed", kTrayPlace).c_str(), &layouts_.keepRunning)) markLayoutDirty();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Routing, instruments and the controller go on; the icon in the %s opens it again", kTrayPlace);
  bool login = startsAtLogin();
  if (ImGui::Checkbox("Start at login", &login)) {
    const auto error = setStartAtLogin(login);
    status_ = !error.empty() ? error : login ? "Tormix starts at login" : "Tormix no longer starts at login";
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("With \"Keep running\" on, it starts in the %s", kTrayPlace);
  ImGui::Dummy(ImVec2(0, 8));
  caption("PROJECTS");
  {
    const auto folder = recorder_.reelsFolderRoot().empty() ? projectsFolder() : recorder_.reelsFolderRoot();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Reels are kept in");
    ImGui::SameLine(140);
    const auto shown = platform::tildePath(folder);
    ImGui::TextUnformatted(shown.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every reel is a folder here: its tape, its takes' audio files");
    auto moveTo = [&](const std::filesystem::path& to) {
      const auto e = recorder_.moveReels(to);
      if (!e.empty()) {
        status_ = std::format("Reels not moved: {}", e);
        return;
      }
      layouts_.projectsFolder = to == defaultProjectsFolder() ? std::string{} : to.string();
      markLayoutDirty();
      status_ = std::format("Reels are kept in {} now", to.string());
    };
    ImGui::SameLine();
    if (ui::iconSegment("##projects", ui::Icon::File, false, theme::kControlOn, ui::Seg::Only))
      if (const auto p = chooseFolder("Where Tormix keeps its reels (they move there)", folder.string()); !p.empty()) moveTo(p);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose another folder: the reels move there");
    if (!layouts_.projectsFolder.empty()) {
      ImGui::SameLine(0, 2);
      if (ui::iconSegment("##projectsdefault", ui::Icon::Undo, false, theme::kControlOn, ui::Seg::Only)) moveTo(defaultProjectsFolder());
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to %s: the reels move there", defaultProjectsFolder().string().c_str());
    }
  }
  ImGui::Dummy(ImVec2(0, 8));
  caption("LOOKS");
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("Track panel text");
  ImGui::SameLine(140);
  const float scale = midi_->textScale();
  int i = 0;
  for (auto [label, value] : {std::pair{"Small", 0.8f}, {"Medium", 0.9f}, {"Large", 1.0f}}) {
    if (i) ImGui::SameLine(0, 1);
    if (ui::segment(label, std::abs(scale - value) < 0.01f, kNeutralOn, segPos(static_cast<std::size_t>(i), 3))) midi_->setTextScale(value);
    ++i;
  }
  if (ImGui::Checkbox("Show the frame rate (fps) in the status bar", &layouts_.showFps)) markLayoutDirty();
  drawRigTransfer();
}

void App::drawPrefsWindow() {
  const auto* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(980, 600), ImGuiCond_Appearing);
  if (!ImGui::Begin("Settings", &showPrefs_, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  struct Page {
    Prefs page;
    ui::Icon icon;
    const char* title;
  };
  static constexpr std::array kPages{Page{Prefs::General, ui::Icon::Gear, "General"},
                                     Page{Prefs::Devices, ui::Icon::Interface, "Devices"},
                                     Page{Prefs::Midi, ui::Icon::Midi, "MIDI"},
                                     Page{Prefs::Audio, ui::Icon::Wave, "Audio"},
                                     Page{Prefs::Calibration, ui::Icon::Calibrate, "Calibration"},
                                     Page{Prefs::Controller, ui::Icon::Controller, "Controller"},
                                     Page{Prefs::Daw, ui::Icon::Mixer, "When a DAW runs"},
                                     Page{Prefs::Shortcuts, ui::Icon::Keyboard, "Commands"}};
  // Left: the pages, an icon (the logo's colours) and a name each; the current one lit.
  ImGui::BeginChild("##prefpages", ImVec2(200, 0));
  auto* dl = ImGui::GetWindowDrawList();
  // One row: icon (or none, indented, for a device under Devices) and name; lit when current.
  auto pageRow = [&](const char* id, std::optional<ui::Icon> icon, const std::string& title, bool cur, float indent) {
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight() + (icon ? 8.0f : 2.0f), w = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hot = ImGui::IsItemHovered();
    if (cur || hot) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), cur ? theme::kControlHover : theme::kSurfaceCardHover, theme::kRadiusFrame);
    if (cur) dl->AddRectFilled(ImVec2(a.x, a.y + 5), ImVec2(a.x + 3, a.y + h - 5), theme::kBrandElectric, 1.5f);
    const float is = ImGui::GetFrameHeight() * 0.85f;
    if (icon) ui::drawIcon(dl, *icon, ImVec2(a.x + 12 + is * 0.5f, a.y + h * 0.5f), is, theme::kBrandElectric, theme::kBrandSpark);
    dl->AddText(ImVec2(a.x + 20 + is + indent, a.y + (h - ImGui::GetTextLineHeight()) * 0.5f),
                cur ? theme::kText : icon ? ImGui::GetColorU32(ImGuiCol_Text) : theme::kTextMuted, title.c_str());
    return clicked;
  };
  for (const auto& p : kPages) {
    if (pageRow(p.title, p.icon, p.title, prefsPage_ == p.page, 0.0f)) prefsPage_ = p.page;
    if (p.page != Prefs::Devices) continue;
    // Each device with settings of its own, under Devices.
    for (std::size_t i = 0; i < devices_.size(); ++i) {
      const auto& m = devices_[i].session->model();
      if (!m || settingRows(*m).empty()) continue;
      if (pageRow(std::format("##hw{}", i).c_str(), std::nullopt, DeviceSet::nameOf(devices_[i]),
                  prefsPage_ == Prefs::Hardware && prefsDevice_ == devices_[i].backend, 0.0f)) {
        prefsPage_ = Prefs::Hardware;
        prefsDevice_ = devices_[i].backend;
      }
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  // Right: the page.
  ImGui::BeginChild("##prefpage", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
  switch (prefsPage_) {
    case Prefs::General: drawGeneralPrefs(); break;
    case Prefs::Devices: drawDevicesPopup(); break;
    case Prefs::Hardware:  // none picked (opened with --settings hardware): the focused device
      drawHardwarePrefs(prefsDevice_.empty() ? devices_.focus() : devices_.indexOf(prefsDevice_).value_or(devices_.size()));
      break;
    case Prefs::Midi: midi_->drawMidiSettings(); break;
    case Prefs::Audio:
      caption("SOFTWARE INSTRUMENTS");
      midi_->drawAudioSettings();
      break;
    case Prefs::Calibration: drawCalibrationPrefs(); break;
    case Prefs::Controller: drawControllerPrefs(); break;
    case Prefs::Daw: drawDawPrefs(); break;
    case Prefs::Shortcuts: drawShortcutsTable(); break;
  }
  ImGui::EndChild();
  ImGui::End();
}

void App::stopBinding() {
  capturingCommand_.clear();
  clash_.reset();
  if (learningCommand_.empty()) return;
  midi_->stopLearn();
  learningCommand_.clear();
}

void App::drawShortcutsTable() {
  caption("COMMANDS");
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("Click a key or MIDI cell, then press the key, or a button or pedal on any MIDI device. Backspace clears, Esc cancels.");
  ImGui::PopTextWrapPos();
  if (ImGui::BeginTable("##shortcuts", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
    ImGui::TableSetupColumn("Command");
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableSetupColumn("MIDI", ImGuiTableColumnFlags_WidthFixed, 170);
    ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, 60);
    ImGui::TableHeadersRow();
    // By name, A to Z (case ignored): "Recorder: ..." and the like end up together.
    static const auto sorted = [] {
      std::vector<const surface::CommandInfo*> v;
      for (const auto& info : surface::kCommands) v.push_back(&info);
      const auto lower = [](std::string_view t) {
        std::string out(t);
        for (auto& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return out;
      };
      std::ranges::stable_sort(v, {}, [&](const surface::CommandInfo* i) { return lower(i->label); });
      return v;
    }();
    for (const auto* infoPtr : sorted) {
      const auto& info = *infoPtr;
      const std::string id(info.id);
      ImGui::PushID(id.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(std::string(info.label).c_str());
      ImGui::TableNextColumn();
      const bool capturing = capturingCommand_ == id;
      const std::string key = keyFor(layouts_.shortcuts, info);
      const std::string shown = keyText(key);
      if (ui::toggle(capturing ? "press a key..." : key.empty() ? "none" : shown.c_str(), capturing, ImVec2(-1, 0), theme::kStateDim)) {
        capturingCommand_ = capturing ? std::string{} : id;
        if (!learningCommand_.empty()) {
          midi_->stopLearn();
          learningCommand_.clear();
        }
      }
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
            const std::string name = chordName(ik);
            capturingCommand_.clear();
            // One key, one command: another that has it is asked about first.
            const auto other = std::ranges::find_if(surface::kCommands, [&](const surface::CommandInfo& o) {
              return o.id != info.id && keyFor(layouts_.shortcuts, o) == name;
            });
            if (other != surface::kCommands.end()) {
              clash_ = BindingClash{.command = id, .other = std::string(other->id), .key = name, .trigger = {}};
              break;
            }
            layouts_.shortcuts[id] = name;
            markLayoutDirty();
            break;
          }
        }
      }
      // MIDI learn: the next button, pad or pedal pressed on any MIDI input.
      ImGui::TableNextColumn();
      {
        const bool learning = learningCommand_ == id;
        const auto* t = midi_->trigger(id);
        // Short in the cell (the message and channel); the port in the tooltip.
        const std::string label = t ? midi_->triggerShort(*t) : std::string("learn");
        const std::string full = t ? midi_->triggerLabel(*t) : std::string{};
        std::string use;  // what the X-Touch's own layout does with that button
        if (t && t->port.name.starts_with("X-Touch") && t->kind == midi::MidiTrigger::Kind::Note)
          use = std::string(surface::xtouchButtonUse(t->number));
        if (ui::toggle(learning ? "press a button..." : fitText(label, 160).c_str(), learning, ImVec2(-1, 0), theme::kStateDim)) {
          if (learning) {
            midi_->stopLearn();
            learningCommand_.clear();
          } else {
            capturingCommand_.clear();
            learningCommand_ = id;
            midi_->startLearn();
          }
        }
        if (ImGui::IsItemHovered()) {
          if (!use.empty()) ImGui::SetTooltip("%s\nThe X-Touch also uses this button for %s", full.c_str(), use.c_str());
          else if (t) ImGui::SetTooltip("%s\nOnly from this input and channel; it doesn't reach your tracks", full.c_str());
          else ImGui::SetTooltip("Click, then press a button, pad or pedal on any MIDI device");
        }
        if (!use.empty() && !learning) {
          const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
          ImGui::GetWindowDrawList()->AddRect(a, b, theme::kStateWarning, theme::kRadiusFrame);
        }
        if (learning) {
          if (auto got = midi_->takeLearned()) {
            if (got->kind == midi::MidiTrigger::Kind::Control && got->number == 64)
              status_ = "Learned the sustain pedal (CC 64): it runs the command now and no longer sustains. "
                        "A second footswitch is better";
            learningCommand_.clear();
            if (auto other = midi_->triggerUser(*got, id); !other.empty())
              clash_ = BindingClash{.command = id, .other = std::move(other), .key = {}, .trigger = std::move(*got)};
            else
              midi_->setTrigger(id, std::move(*got));
          } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            midi_->stopLearn();
            learningCommand_.clear();
          } else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
            midi_->stopLearn();
            midi_->setTrigger(id, std::nullopt);
            learningCommand_.clear();
          }
        }
      }
      ImGui::TableNextColumn();
      if (ImGui::SmallButton("Reset")) {  // its default key, and no MIDI trigger
        layouts_.shortcuts.erase(id);
        midi_->setTrigger(id, std::nullopt);
        markLayoutDirty();
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  drawBindingClash();
}

void App::drawBindingClash() {
  if (!clash_) return;
  constexpr const char* kTitle = "Already in use";
  if (!ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
  if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  const auto label = [](const std::string& id) {
    const auto it = std::ranges::find(surface::kCommands, id, &surface::CommandInfo::id);
    return it != surface::kCommands.end() ? std::string(it->label) : id;
  };
  const auto& c = *clash_;
  const std::string what = c.trigger ? midi_->triggerShort(*c.trigger) : keyText(c.key);
  ImGui::TextUnformatted(std::format("{} ({}) is used on \"{}\".", c.trigger ? "This button" : "This key", what, label(c.other)).c_str());
  ImGui::TextDisabled("%s", std::format("Use it for \"{}\" instead? \"{}\" then has none.", label(c.command), label(c.other)).c_str());
  ImGui::Spacing();
  bool done = false;
  if (ImGui::Button("Move it here")) {
    if (c.trigger) {
      midi_->setTrigger(c.command, *c.trigger);  // takes it from the other command too
    } else {
      layouts_.shortcuts[c.other] = "";
      layouts_.shortcuts[c.command] = c.key;
      markLayoutDirty();
    }
    status_ = std::format("{} moved from \"{}\" to \"{}\"", what, label(c.other), label(c.command));
    done = true;
  }
  ImGui::SameLine();
  if (ImGui::Button("Keep it there") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) done = true;
  if (done) {
    clash_.reset();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

}  // namespace tormix::desktop
