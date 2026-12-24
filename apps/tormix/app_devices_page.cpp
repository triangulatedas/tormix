// App: the devices: the switcher, Settings > Devices (which devices; the cables between them are
// app_cabling.cpp), a device's own settings, and the routing matrix of a device without a mixer.

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <ranges>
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
#include "tormix/platform/files.hpp"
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

void vMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const ui::MeterView& v) { ui::meterBar(dl, a, b, v, true, kRouteMeter); }

// Text reading bottom to top, its baseline side at `bottomLeft.x`, ending at most `maxLen` up.
void verticalText(ImDrawList* dl, ImVec2 bottomLeft, const std::string& text, ImU32 color, float maxLen) {
  const std::string t = fitText(text, maxLen);
  const int first = dl->VtxBuffer.Size;
  // Laid out flat at the pivot (unclipped: the clip rect applies after turning), then turned -90 degrees.
  ImGui::GetFont()->RenderText(dl, ImGui::GetFontSize(), bottomLeft, color, ImVec4(-1e6f, -1e6f, 1e6f, 1e6f), t.c_str(),
                               t.c_str() + t.size());
  for (int i = first; i < dl->VtxBuffer.Size; ++i) {
    auto& v = dl->VtxBuffer[i];
    const float dx = v.pos.x - bottomLeft.x, dy = v.pos.y - bottomLeft.y;
    v.pos = ImVec2(bottomLeft.x + dy, bottomLeft.y - dx);
  }
}

// "Playback 3" -> "Playback", "Mix A" -> "Mix": a source's family, for grouping columns.
std::string sourceFamily(const std::string& label) {
  const auto sp = label.find_last_of(' ');
  return sp == std::string::npos ? label : label.substr(0, sp);
}

// The routing matrix: a cell's width, the gap between families, the names' and meters' height.
constexpr float kCellW = 22.0f, kGapW = 8.0f, kNameLen = 96.0f, kMeterLen = 48.0f;

// What an import writes to the device of `model`: the changes in a table (now, from the file),
// and how many are left out, why in the tooltip.
void drawImportPlan(const DeviceModel& model, const ImportPlan& plan) {
  if (plan.changes.empty()) {
    ImGui::Text("The %s already has these settings (%zu the same).", model.info.name.c_str(), plan.same);
  } else {
    ImGui::Text("Writes %zu to the %s (%zu the same):", plan.changes.size(), model.info.name.c_str(), plan.same);
    const float rowH = ImGui::GetTextLineHeightWithSpacing();
    const float h = std::min(static_cast<float>(plan.changes.size()) + 1.0f, 14.0f) * rowH + ImGui::GetStyle().CellPadding.y * 2;
    if (ImGui::BeginTable("##changes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
                          ImVec2(ImGui::GetFontSize() * 34, h))) {
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableSetupColumn("Setting");
      ImGui::TableSetupColumn("Now");
      ImGui::TableSetupColumn("From the file");
      ImGui::TableHeadersRow();
      auto value = [](const std::string& v) {
        if (v.empty()) ImGui::TextDisabled("none");
        else ImGui::TextUnformatted(v.c_str());
      };
      for (const auto& c : plan.changes) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(settingName(model, c.id).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.id.c_str());
        ImGui::TableNextColumn();
        value(c.from);
        ImGui::TableNextColumn();
        value(c.to);
      }
      ImGui::EndTable();
    }
  }
  if (!plan.skipped.empty()) {
    ImGui::TextDisabled("%zu left out", plan.skipped.size());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", briefList(plan.skipped, 20, [&](const SettingSkipped& k) {
                                return std::format("{}: {}", settingName(model, k.id), k.why);
                              }).c_str());
  }
}

}  // namespace

void App::drawHardwarePrefs(std::size_t device) {
  if (device >= devices_.size()) return;
  // The controls below work on the focused device's session: point it at this one meanwhile.
  const DeviceSet::FocusOn focusOn(devices_, device);
  const auto& model = session().model();
  if (!model) {
    caption(DeviceSet::nameOf(devices_[device]).c_str());
    ImGui::TextDisabled("Not connected");
    return;
  }
  std::string title = std::format("{} settings", model->info.name);
  for (auto& c : title) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  caption(title.c_str());
  // A plain interface (the system backend) stores nothing itself: Tormix keeps its settings.
  if (model->info.backend == "system") ImGui::TextDisabled("Kept by Tormix for the %s", model->info.name.c_str());
  else ImGui::TextDisabled("Stored in the %s itself", model->info.name.c_str());
  drawSettingsTransfer(*model);
  ImGui::Dummy(ImVec2(0, 4));
  const auto rows = settingRows(*model);
  float labelW = 200.0f;  // as wide as the longest label, so none runs under its control
  for (const auto& [id, label] : rows) labelW = std::max(labelW, ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().CellPadding.x * 2 + 8.0f);
  if (ImGui::BeginTable("##settings", 2, ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthFixed, labelW);
    ImGui::TableSetupColumn("Value");
    for (const auto& [id, label] : rows) {
      const auto* p = session().param(id);
      if (!p) continue;
      ImGui::PushID(id.c_str());
      if (id == "device.mixerMode" && !p->info.readOnly && p->info.kind == ParamKind::Enum)
        if (const auto sw = mixerSwitch(*p, mixerModeOn_)) {
          const auto n = p->info.enumLabels.size();
          const auto current = enumIndex(session().getFloat(id).value_or(0.0f), n);
          bool enabled = current && *current != sw->bypass;
          if (enabled) mixerModeOn_ = *current;
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted("Enable mixer");
          ImGui::TableNextColumn();
          if (ImGui::Checkbox("##mixer", &enabled)) setParam(id, enumValue(enabled ? sw->on : sw->bypass, n));
          if (!enabled) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Bypassed: faders, mutes and sends don't change the %s", model->info.name.c_str());
          }
        }
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(label.c_str());
      ImGui::TableNextColumn();
      // Why the device ignores this setting now (its read-only <id>.blocked), "" when it doesn't.
      const auto* blockedParam = session().param(id + ".blocked");
      const auto* why = blockedParam ? std::get_if<std::string>(&blockedParam->value) : nullptr;
      const bool blocked = why && !why->empty();
      ImGui::BeginDisabled(blocked);
      if (p->info.readOnly) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(shownValue(*p).c_str());
      } else if (p->info.kind == ParamKind::Enum) {
        enumCombo(id, -1);
      } else if (p->info.kind == ParamKind::Toggle) {
        bool b = session().getFloat(id).value_or(0.0f) >= 0.5f;
        if (ImGui::Checkbox("##v", &b)) setParam(id, b ? 1.0f : 0.0f);
      } else {
        float v = session().getFloat(id).value_or(0.0f);
        std::string text = shownValue(*p);  // shown on the slider; '%' must be doubled for ImGui
        for (std::size_t i = text.find('%'); i != std::string::npos; i = text.find('%', i + 2)) text.insert(i, "%");
        ImGui::SetNextItemWidth(-1);
        const bool changed = ImGui::SliderFloat("##v", &v, 0.0f, 1.0f, text.c_str());
        floatControl(id, changed, v);
      }
      ImGui::EndDisabled();
      if (blocked) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why->c_str());
        if (p->info.readOnly || p->info.kind != ParamKind::Continuous) {  // a slider fills the row
          ImGui::SameLine();
          ImGui::AlignTextToFramePadding();
          ImGui::TextDisabled("%s", why->c_str());
        }
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
}

void App::importSettings(const std::filesystem::path& file) {
  auto parsed = platform::readFile(file).and_then(parseSettings);
  if (!parsed) {
    status_ = std::format("{}: {}", file.filename().string(), parsed.error());
    return;
  }
  importing_ = std::move(*parsed);
  importingFile_ = file.filename().string();
  askImport_ = true;
  if (!showPrefs_ || prefsPage_ != Prefs::Hardware) {
    prefsDevice_ = devices_.size() ? devices_.focused().backend : std::string{};
    openPrefs(Prefs::Hardware);
  }
}

void App::takeTransferFiles() {
  if (auto path = exportSettings_.take()) {
    const auto* s = devices_.sessionFor(transferDevice_);
    const auto file = saveName(std::move(*path), ".json");
    if (!file) status_ = file.error();
    else if (!s || !s->model()) status_ = "Not saved: the device isn't connected any more";
    else exportSettingsTo(*s->model(), *file);
  }
  if (const auto path = importSettings_.take()) {
    prefsDevice_ = transferDevice_;
    openPrefs(Prefs::Hardware);
    importSettings(*path);
  }
  if (auto path = exportRig_.take()) {
    if (const auto file = saveName(std::move(*path), ".json")) exportRigTo(*file);
    else status_ = file.error();
  }
  if (const auto path = importRig_.take()) importRig(*path);
}

void App::exportSettingsTo(const DeviceModel& model, const std::string& path) {
  const auto settings = captureSettings(model);
  if (auto r = platform::writeFileAtomic(path, settingsJson(settings)); r)
    status_ = std::format("{} settings of the {} saved in {}", settings.values.size(), model.info.name,
                          std::filesystem::path(path).filename().string());
  else
    status_ = std::format("Saving the settings failed: {}", r.error());
}

void App::drawSettingsTransfer(const DeviceModel& model) {
  static constexpr std::array<SDL_DialogFileFilter, 2> kFilter{{{"Tormix device settings", "json"}, {"All files", "*"}}};
  ImGui::SameLine();
  if (ImGui::SmallButton("Export settings...")) {
    transferDevice_ = devices_.focused().backend;
    exportSettings_.save(kFilter);
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The %s's settings in a file, its names and mix too,\nto carry them to another computer",
                      model.info.name.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton("Import settings...")) {
    transferDevice_ = devices_.focused().backend;
    importSettings_.open(kFilter);
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Shows what a file would change before writing it");

  if (askImport_) {
    ImGui::OpenPopup("Import settings");
    askImport_ = false;
  }
  if (!ImGui::BeginPopupModal("Import settings", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  if (!importing_) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  const auto& from = importing_->device;
  const auto plan = planImport(model, *importing_);
  ImGui::Text("%s: %zu settings of the %s%s", importingFile_.c_str(), importing_->values.size(),
              from.name.empty() ? "device" : from.name.c_str(),
              from.serial.empty() ? "" : std::format(" ({})", from.serial).c_str());
  if (!importing_->exported.empty()) ImGui::TextDisabled("Exported %s", importing_->exported.c_str());
  if (from.name != model.info.name)
    ImGui::TextDisabled("Into a %s: what it has no such setting for is left out", model.info.name.c_str());
  ImGui::Dummy(ImVec2(0, 4));
  drawImportPlan(model, plan);
  ImGui::Dummy(ImVec2(0, 4));
  // Fixed labels; the count is in the line above the list. Nothing to change: only Close.
  const bool nothing = plan.changes.empty();
  if (!nothing && ImGui::Button("Write", ImVec2(120, 0))) {
    const auto w = writeImport(session(), plan);
    if (w.failed.empty())
      status_ = std::format("{} settings from {} written to the {}", w.done, importingFile_, model.info.name);
    else
      status_ = std::format("{} of {} settings written to the {} ({})", w.done, plan.changes.size(), model.info.name, w.failed);
    importing_.reset();
    ImGui::CloseCurrentPopup();
  }
  if (!nothing) ImGui::SameLine();
  if (ImGui::Button(nothing ? "Close" : "Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    importing_.reset();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void App::drawDeviceSwitcher(Toolbar& tb) {
  // One dropdown, however many devices: the one shown, its connection light, the X-Touch's
  // mark when it controls it.
  const float w = std::round(ImGui::GetFrameHeight() * 7.5f);
  tb.beginGroup("", w);
  auto dotOf = [](const DeviceSet::Device& d) {
    return d.session->connected() ? theme::kStateOn : d.wasConnected ? theme::kStateWarning : theme::kStateDim;
  };
  auto statusOf = [](const DeviceSet::Device& d) {
    return std::string(d.session->connected() ? "connected" : d.wasConnected ? "not found" : "not connected");
  };
  auto onController = [&](std::size_t i) { return surfaces_.anyConnected() && devices_[i].backend == devices_.controllerBackend(); };
  const auto& cur = devices_.focused();
  if (ui::dropButton("##devdrop", DeviceSet::nameOf(cur), w,
                     {ui::Icon::Interface, dotOf(cur), 0, onController(devices_.focus()) ? theme::kSurfaceMark : 0}))
    ImGui::OpenPopup("##devlist");
  if (ImGui::IsItemHovered()) {
    const auto* desc = backends::findBackend(cur.backend);
    std::string tip = std::format("{}: {}", desc ? desc->displayName : cur.backend, statusOf(cur));
    if (!cur.session->log().empty()) tip += "\n" + cur.session->log().back().text;
    if (onController(devices_.focus())) tip += "\nThe X-Touch controls this device";
    ImGui::SetTooltip("%s", tip.c_str());
  }
  Toolbar::popupBelowItem();
  if (ImGui::BeginPopup("##devlist")) {
    caption("DEVICES");
    for (std::size_t i = 0; i < devices_.size(); ++i) {
      const auto& d = devices_[i];
      if (ui::dropItem(std::format("##dev{}", i).c_str(), DeviceSet::nameOf(d), statusOf(d), i == devices_.focus(), dotOf(d), 0,
                       onController(i) ? theme::kSurfaceMark : 0)) {
        devices_.requestFocus(i);
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Devices and their connections...")) openPrefs(Prefs::Devices);
    ImGui::EndPopup();
  }
  tb.endGroup();
}

void App::drawDevicesPopup() {
  drawInterfaceChoice();
  drawCabling();  // app_cabling.cpp
}

namespace {

// A row of Settings > Devices' interface list.
struct InterfaceRow {
  std::string id, name, what, tip;
};

// One list of interfaces, the ones plugged in (and ticked ones that aren't, so they can be
// switched off). Whether Tormix drives an interface's own mixer (the Quantum, the Scarlett) or
// mixes in software (any other one, docs/INTERFACES.md) is said on its row, not by separate
// lists: to the user both are just their interface.
std::vector<InterfaceRow> interfaceRows(const std::vector<audio::SystemDevice>& present, const DeviceSet& sessions,
                                        const std::vector<std::string>& chosen) {
  std::vector<InterfaceRow> list;
  // Interfaces Tormix has a backend of its own for: plugged in when the system has a device of
  // theirs, or their session is connected.
  for (const auto& desc : backends::builtinBackends()) {
    if (!desc.create || desc.id == "system" || desc.id == "mock") continue;
    const auto dev = std::ranges::find_if(present, [&](const auto& d) { return backends::nativeBackendOf(d.name) == desc.id; });
    const bool connected = std::ranges::any_of(std::views::iota(std::size_t{0}, sessions.size()), [&](std::size_t i) {
      return sessions[i].backend == desc.id && sessions[i].session->connected();
    });
    const bool plugged = dev != present.end() || connected;
    if (!plugged && !std::ranges::contains(chosen, desc.id)) continue;
    list.push_back({desc.id, dev != present.end() ? dev->name : desc.displayName, plugged ? "its own mixer" : "not connected",
                    "Tormix works the interface's own mixer, as its maker's app does."});
  }
  // Any other interface: speakers and HDMI included. A choice saved under another name that
  // means a connected device (audio::matchDevice: Linux, a name from ALSA's days) is that
  // device's tick.
  const char* softTip = "Tormix mixes its inputs and what it plays in software (Settings > Audio for the latency).";
  std::map<std::string, std::string> chosenAs;  // device name: the id it was chosen under
  for (const auto& d : present)
    if (!backends::nativeAudioDevice(d.name)) list.push_back({{}, d.name, std::format("{} in, {} out", d.inputs(), d.outputs()), softTip});
  for (const auto& id : chosen)
    if (backends::kindOf(id) == "system") {
      const auto name = backends::optionsFor(id, {}).device;
      if (std::ranges::any_of(list, [&](const auto& r) { return r.id.empty() && r.name == name; })) continue;
      const auto means = std::ranges::find_if(present, [&](const auto& d) { return audio::matchDevice(d.name, name); });
      if (means != present.end() && !std::ranges::contains(chosen, backends::systemId(means->name)))
        chosenAs.emplace(means->name, id);
      else
        list.push_back({id, name, "not connected", softTip});
    }
  // The mock (no hardware) only while it is chosen: --backend mock is the way to it.
  if (std::ranges::contains(chosen, "mock")) list.push_back({"mock", "Mock mixer", "no hardware", "A made-up mixer, for trying Tormix."});
  for (auto& r : list)
    if (r.id.empty()) {
      const auto as = chosenAs.find(r.name);
      r.id = as != chosenAs.end() ? as->second : backends::systemId(r.name);
    }
  return list;
}

}  // namespace

void App::drawInterfaceChoice() {
  caption("AUDIO INTERFACES");
  ImGui::TextDisabled("Tick the ones Tormix mixes for.");
  ImGui::BeginDisabled(fixedDevices_);
  if (const auto now = ImGui::GetTime(); now - systemDevicesAt_ > 3.0) {
    systemDevicesAt_ = now;
    systemDevices_.clear();
    for (auto& d : audio::systemDevices())
      if (d.outputs() > 0) systemDevices_.push_back(std::move(d));
  }
  const auto list = interfaceRows(systemDevices_, devices_, layouts_.devices);
  if (list.empty()) ImGui::TextDisabled("None found. Plug one in, or check the system's sound settings.");
  for (const auto& r : list) {
    bool use = std::ranges::contains(layouts_.devices, r.id);
    const bool last = use && layouts_.devices.size() == 1;
    ImGui::BeginDisabled(last);
    if (ImGui::Checkbox(std::format("{}##use{}", r.name, r.id).c_str(), &use)) {
      if (use) layouts_.devices.push_back(r.id);
      else std::erase(layouts_.devices, r.id);
      devicesChanged_ = true;  // at the next update(): this frame still draws with the sessions it began with
      markLayoutDirty();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", r.tip.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", r.what.c_str());
  }
  ImGui::EndDisabled();
  if (fixedDevices_) ImGui::TextDisabled("Chosen on the command line (--backend) for this run.");
}

// What the routing matrix shows: the outputs by group, and the sources across.
struct App::RouteMatrix {
  RouteMatrix(const DeviceModel& model, surface::DeviceLayout& deviceLayout) : m(model), layout(deviceLayout) {
    for (const auto& [id, p] : m.params)
      if (p.info.kind == ParamKind::Enum && !p.info.group.empty() && p.info.group != "Device") groups[p.info.group].push_back(&p);
    for (auto& [g, ps] : groups) std::ranges::sort(ps, {}, [](const Param* p) { return platform::trailingNumber(p->info.id); });
    if (!groups.empty()) labels = groups.begin()->second.front()->info.enumLabels;
  }
  const DeviceModel& m;
  surface::DeviceLayout& layout;
  std::map<std::string, std::vector<const Param*>> groups;
  std::vector<std::pair<std::string, bool>> order;  // group, linked; the linked first
  // The sources every routing param offers (its enum labels; 0 = Off).
  std::vector<std::string> labels;
  std::vector<std::string> families;  // those not always shown, in order
  std::vector<int> cols;              // the sources shown; kGap: a gap between families
  std::pair<int, int> hover{-1, -1};  // row, source of the cell under the mouse
  static constexpr int kGap = -1;

  [[nodiscard]] const Channel* inputFor(int src) const {
    const auto it = std::ranges::find(m.inputs, labels[static_cast<std::size_t>(src)], &Channel::hardwareLabel);
    return it == m.inputs.end() ? nullptr : &*it;
  }
  // Always shown: the physical inputs. The rest (the computer's playback, the mixes) by
  // family, when switched on.
  [[nodiscard]] bool alwaysShown(int src) const {
    const auto* ch = inputFor(src);
    return ch && ch->kind != ChannelKind::Playback;
  }
  [[nodiscard]] std::string sourceName(int src) const {
    const auto* ch = inputFor(src);
    return ch ? layout.labelFor(*ch) : labels[static_cast<std::size_t>(src)];
  }
  [[nodiscard]] std::string sourceTitle(int src) const {  // "TD-25 L (In 3)"
    const auto name = sourceName(src);
    const auto& hw = labels[static_cast<std::size_t>(src)];
    return name == hw ? name : std::format("{} ({})", name, hw);
  }
  [[nodiscard]] bool used(int src) const {  // some output takes it
    return std::ranges::any_of(groups, [&](const auto& g) {
      return std::ranges::any_of(g.second, [&](const Param* q) { return enumIndex(*q) == static_cast<std::size_t>(src); });
    });
  }
  void chooseColumns(const std::set<std::string>& shownFamilies) {
    std::string prevFamily;
    for (int i = 1; i < static_cast<int>(labels.size()); ++i) {
      const bool input = alwaysShown(i);
      const auto fam = sourceFamily(labels[static_cast<std::size_t>(i)]);
      if (!input && !std::ranges::contains(families, fam)) families.push_back(fam);
      if (!input && !shownFamilies.contains(fam)) continue;
      if (!prevFamily.empty() && fam != prevFamily) cols.push_back(kGap);
      cols.push_back(i);
      prevFamily = fam;
    }
  }
};

// What the view is, and what else can be shown.
void App::routerFamilies(const RouteMatrix& x) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("Click a cell to send that source to that output. Each output takes one source; a source can feed any number.");
  for (const auto& fam : x.families) {
    ImGui::SameLine();
    bool on = matrixShown_.contains(fam);
    const auto label = fam == "Playback" ? std::string("From the computer") : fam == "Mix" ? std::string("Internal mixes") : fam;
    if (ImGui::Checkbox(std::format("{}##fam", label).c_str(), &on)) {
      if (on) matrixShown_.insert(fam);
      else matrixShown_.erase(fam);
    }
  }
}

// A source's name at the mouse's right-click or double-click.
void App::renameSource(const Channel& ch, surface::DeviceLayout& layout) {
  auto& rename = sourceRename_;
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right) ||
      (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))) {
    const auto cur = layout.labelFor(ch);
    copyToBuffer(rename, cur != ch.hardwareLabel ? cur : std::string{});
    ImGui::OpenPopup("##rename");
  }
  if (ImGui::BeginPopup("##rename")) {
    ImGui::TextDisabled("Name for %s on this device (empty: %s)", ch.hardwareLabel.c_str(), ch.hardwareLabel.c_str());
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(220);
    if (ImGui::InputText("##name", rename.data(), rename.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
      layout.channels[ch.number].label = rename.data();
      markLayoutDirty();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

// A column's top: the source's name (standing up) and its level.
void App::routerSource(RouteMatrix& x, int source) {
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  if (source == matrixHover_.second) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, theme::kSurfaceCardHover);
  const auto* ch = x.inputFor(source);
  const bool used = x.used(source);
  const float lineH = ImGui::GetTextLineHeight();
  verticalText(dl, ImVec2(p.x + (kCellW - lineH) * 0.5f, p.y + kNameLen), x.sourceName(source),
               used ? theme::kText : theme::kTextMuted, kNameLen - 4.0f);
  if (ch) {
    const float mx = p.x + kCellW * 0.5f - 3.0f;
    vMeter(dl, ImVec2(mx, p.y + kNameLen + 6), ImVec2(mx + 6, p.y + kNameLen + 6 + kMeterLen),
           meterView(ch->id).value_or(ui::MeterView{}));
  }
  ImGui::PushID(source);
  ImGui::InvisibleButton("##src", ImVec2(kCellW, kNameLen + kMeterLen + 10));
  if (ch) renameSource(*ch, x.layout);
  ImGui::PopID();
  if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
    const auto v = ch ? meterView(ch->id) : std::nullopt;
    ImGui::SetTooltip("%s%s%s", x.sourceTitle(source).c_str(),
                      !ch ? "" : !used ? "\nNot sent anywhere" : v && v->peakDb > ui::kMeterFloorDb ? std::format("\nPeak {:.0f} dBFS", v->peakDb).c_str() : "\nSilent",
                      ch ? "\nDouble-click to name it" : "");
    x.hover = {-1, source};
  }
}

// A group of outputs: its name (folds it) and where it is cabled to. Returns whether it is open.
bool App::routerGroup(const RouteMatrix& x, const std::string& g, bool linked) {
  const auto& ps = x.groups.at(g);
  ImGui::TableNextRow(0, ImGui::GetFrameHeight() + (linked ? ImGui::GetTextLineHeight() : 0.0f) + 6.0f);
  ImGui::TableNextColumn();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f);
  const auto fed = std::ranges::count_if(ps, [](const Param* q) { return enumIndex(*q) != 0; });
  ImGui::SetNextItemOpen(ps.size() <= 10, ImGuiCond_FirstUseEver);
  const bool open = ImGui::TreeNodeEx(std::format("{}##grp", g).c_str(), ImGuiTreeNodeFlags_NoTreePushOnOpen);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%zd of %zu fed", fed, ps.size());
  if (linked) routerLink(ps);
  for (std::size_t c = 0; c < x.cols.size() + 1; ++c) ImGui::TableNextColumn();
  return open;
}

// Where a group's outputs are cabled to (a rig link), as a hint: the device, not its channels.
void App::routerLink(const std::vector<const Param*>& ps) {
  std::string dev, first, last;
  for (const auto* q : ps)
    if (auto a = devices_.linkArrival(layouts_, q->info.id)) {
      if (dev.empty()) dev = a->device, first = q->info.label;
      last = q->info.label;
    }
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetTreeNodeToLabelSpacing());
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateLink), "Linked to %s", dev.c_str());
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s to %s are cabled to the %s.\nSet up under Devices (the ... in the device switcher).",
                      first.c_str(), last.c_str(), dev.c_str());
}

// Where an output (it takes `cur`) and a source meet: lit when it takes it, a cross when it can't.
void App::routerCell(RouteMatrix& x, const Param& p, int cur, int r, int source) {
  auto* dl = ImGui::GetWindowDrawList();
  const float rowH = ImGui::GetFrameHeight();
  const std::string& id = p.info.id;
  const auto& label = p.info.label.empty() ? id : p.info.label;
  const auto si = static_cast<std::size_t>(source);
  const std::string& why = si < p.info.enumBlocked.size() ? p.info.enumBlocked[si] : std::string{};
  const bool lit = cur == source;
  if (source == matrixHover_.second && r != matrixHover_.first) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, theme::kSurfaceCardHover);
  const ImVec2 a = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(std::format("##{}", source).c_str(), ImVec2(kCellW, rowH));
  const bool hov = ImGui::IsItemHovered();
  const ImVec2 c(a.x + kCellW * 0.5f, a.y + rowH * 0.5f);
  if (hov) {
    x.hover = {r, source};
    dl->AddRectFilled(ImVec2(a.x + 1, a.y + 1), ImVec2(a.x + kCellW - 1, a.y + rowH - 1), theme::kControlHover, 3.0f);
  }
  if (lit) {
    dl->AddCircleFilled(c, 6.5f, theme::kStateCheck);
  } else if (!why.empty()) {
    const float k = 3.0f;
    dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), theme::kControl, 1.5f);
    dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), theme::kControl, 1.5f);
  } else {
    dl->AddCircleFilled(c, 2.5f, hov ? theme::kTextMuted : theme::kControlActive);
  }
  if (hov) {
    const auto src = x.sourceTitle(source);
    if (!why.empty()) ImGui::SetTooltip("%s can't take %s:\n%s", label.c_str(), src.c_str(), why.c_str());
    else if (lit) ImGui::SetTooltip("%s gets %s.\nClick: turn it off", label.c_str(), src.c_str());
    else ImGui::SetTooltip("Click: %s gets %s\n(now: %s)", label.c_str(), src.c_str(), cur == 0 ? "nothing" : x.sourceTitle(cur).c_str());
  }
  if (ImGui::IsItemClicked() && why.empty()) setParam(id, enumValue(lit ? 0 : si, x.labels.size()));
}

// An output: its name, a cell per source, its level.
void App::routerOutput(RouteMatrix& x, const Param& p, int r) {
  auto* dl = ImGui::GetWindowDrawList();
  const float rowH = ImGui::GetFrameHeight();
  const std::string& id = p.info.id;
  const auto cur = static_cast<int>(enumIndex(p).value_or(0));
  const auto to = devices_.linkArrival(layouts_, id);
  ImGui::PushID(id.c_str());
  ImGui::TableNextRow(0, rowH);
  if (r == matrixHover_.first) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, theme::kSurfaceCardHover);
  ImGui::TableNextColumn();
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetTreeNodeToLabelSpacing());
  ImGui::AlignTextToFramePadding();
  const auto& label = p.info.label.empty() ? id : p.info.label;
  if (cur == 0 && to) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", label.c_str());
  else ImGui::TextUnformatted(label.c_str());
  if (ImGui::IsItemHovered()) {
    x.hover = {r, -1};
    if (to) ImGui::SetTooltip("%s\nCabled to the %s (%s)%s", label.c_str(), to->device.c_str(), to->hardware.c_str(),
                              cur == 0 ? "\nNothing feeds it: that input gets silence" : "");
  }

  for (const int col : x.cols) {
    ImGui::TableNextColumn();
    if (col == RouteMatrix::kGap) continue;
    routerCell(x, p, cur, r, col);
  }

  // Its level, and its source when that column is hidden.
  ImGui::TableNextColumn();
  {
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const auto v = cur == 0 ? std::nullopt : meterView(id);
    hMeter(dl, ImVec2(a.x + 10, a.y + rowH * 0.5f - 3), ImVec2(a.x + 80, a.y + rowH * 0.5f + 3), v.value_or(ui::MeterView{}));
    ImGui::Dummy(ImVec2(84, rowH));
    const bool shown = std::ranges::contains(x.cols, cur);
    if (cur != 0 && !shown) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("<- %s", x.sourceTitle(cur).c_str());
    }
  }
  ImGui::PopID();
}

void App::drawRouterView(const DeviceModel& m, float height) {
  RouteMatrix x(m, layouts_.forDevice(m.info.id));
  if (x.groups.empty()) {
    ImGui::TextDisabled("This device has nothing to route.");
    return;
  }
  for (const auto& [g, ps] : x.groups)
    x.order.emplace_back(g, std::ranges::any_of(ps, [&](const Param* p) { return devices_.linkArrival(layouts_, p->info.id).has_value(); }));
  std::ranges::stable_sort(x.order, [](const auto& a, const auto& b) { return a.second && !b.second; });
  x.chooseColumns(matrixShown_);
  routerFamilies(x);

  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit |
                                ImGuiTableFlags_NoPadInnerX | ImGuiTableFlags_BordersOuter;
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
  if (!ImGui::BeginTable("##matrix", static_cast<int>(x.cols.size()) + 2, flags, ImVec2(0, height - ImGui::GetFrameHeightWithSpacing()))) {
    ImGui::PopStyleVar();
    return;
  }
  ImGui::TableSetupScrollFreeze(1, 1);
  ImGui::TableSetupColumn("out", ImGuiTableColumnFlags_WidthFixed, 230.0f);
  for (std::size_t c = 0; c < x.cols.size(); ++c)
    ImGui::TableSetupColumn(std::format("##c{}", c).c_str(), ImGuiTableColumnFlags_WidthFixed, x.cols[c] == RouteMatrix::kGap ? kGapW : kCellW);
  ImGui::TableSetupColumn("level", ImGuiTableColumnFlags_WidthFixed, 220.0f);

  // Header row: source names (standing up) and their levels.
  ImGui::TableNextRow(ImGuiTableRowFlags_Headers, kNameLen + kMeterLen + 14.0f);
  ImGui::TableNextColumn();
  {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + 8, p.y + kNameLen + kMeterLen - ImGui::GetTextLineHeight()), theme::kTextCaption, "Outputs");
    ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + 8, p.y + 4), theme::kTextCaption, "Sources");
  }
  for (const int source : x.cols) {
    ImGui::TableNextColumn();
    if (source != RouteMatrix::kGap) routerSource(x, source);
  }
  ImGui::TableNextColumn();

  // Rows: per group, a header (fold, link hint), then one row per output.
  int row = 0;
  for (const auto& [g, linked] : x.order) {
    const auto& ps = x.groups.at(g);
    if (!routerGroup(x, g, linked)) {
      row += static_cast<int>(ps.size());
      continue;
    }
    for (const auto* p : ps) routerOutput(x, *p, row++);
  }
  ImGui::EndTable();
  ImGui::PopStyleVar();
  matrixHover_ = x.hover;
}

}  // namespace tormix::desktop
