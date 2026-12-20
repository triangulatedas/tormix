// App: the devices: the switcher, Settings > Devices (which devices, the cables between them), a
// device's own settings, and the routing matrix of a device without a mixer.

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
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

// "ADAT out 1", "ADAT out 8" -> "ADAT out 1-8"; different families -> "a - b".
std::string rangeLabel(const std::string& a, const std::string& b) {
  if (a == b) return a;
  const auto fa = sourceFamily(a), fb = sourceFamily(b);
  if (fa == fb && fa != a) return std::format("{} {}-{}", fa, a.substr(fa.size() + 1), b.substr(fb.size() + 1));
  return std::format("{} - {}", a, b);
}

// "route.adat.10" -> 10, for ordering numbered params; 0 when there is no number.
int trailingNumber(std::string_view id) {
  const auto dot = id.find_last_of('.');
  int n = 0;
  if (dot != std::string_view::npos) std::from_chars(id.data() + dot + 1, id.data() + id.size(), n);
  return n;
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
        ImGui::TextUnformatted(formatValue(*p).c_str());
      } else if (p->info.kind == ParamKind::Enum) {
        enumCombo(id, -1);
      } else if (p->info.kind == ParamKind::Toggle) {
        bool b = session().getFloat(id).value_or(0.0f) >= 0.5f;
        if (ImGui::Checkbox("##v", &b)) setParam(id, b ? 1.0f : 0.0f);
      } else {
        float v = session().getFloat(id).value_or(0.0f);
        std::string text = formatValue(*p);  // shown on the slider; '%' must be doubled for ImGui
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

void App::drawSettingsTransfer(const DeviceModel& model) {
  static constexpr std::array<SDL_DialogFileFilter, 2> kFilter{{{"Tormix device settings", "json"}, {"All files", "*"}}};
  if (auto path = exportSettings_.take()) {
    if (!path->ends_with(".json")) *path += ".json";
    const auto settings = captureSettings(model);
    if (auto r = platform::writeFileAtomic(*path, settingsJson(settings)); r)
      status_ = std::format("{} settings of the {} saved in {}", settings.values.size(), model.info.name,
                            std::filesystem::path(*path).filename().string());
    else
      status_ = std::format("Saving the settings failed: {}", r.error());
  }
  if (const auto path = importSettings_.take()) importSettings(*path);
  ImGui::SameLine();
  if (ImGui::SmallButton("Export settings...")) exportSettings_.save(kFilter);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The %s's settings in a file, its names and mix too,\nto carry them to another computer",
                      model.info.name.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton("Import settings...")) importSettings_.open(kFilter);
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
    if (ImGui::IsItemHovered()) {
      std::string why;
      for (std::size_t i = 0; i < plan.skipped.size() && i < 20; ++i)
        why += std::format("{}{}: {}", i ? "\n" : "", settingName(model, plan.skipped[i].id), plan.skipped[i].why);
      if (plan.skipped.size() > 20) why += std::format("\n... and {} more", plan.skipped.size() - 20);
      ImGui::SetTooltip("%s", why.c_str());
    }
  }
  ImGui::Dummy(ImVec2(0, 4));
  // Fixed labels; the count is in the line above the list. Nothing to change: only Close.
  const bool nothing = plan.changes.empty();
  if (!nothing && ImGui::Button("Write", ImVec2(120, 0))) {
    // Straight to the session, the mix too while the mixer is off: the device has it when it's
    // turned on.
    std::size_t done = 0;
    std::string failed;
    for (const auto& c : plan.changes) {
      if (auto r = session().set(c.id, c.value); r) ++done;
      else if (failed.empty()) failed = std::format("{}: {}", c.id, r.error().message);
    }
    if (failed.empty())
      status_ = std::format("{} settings from {} written to the {}", done, importingFile_, model.info.name);
    else
      status_ = std::format("{} of {} settings written to the {} ({})", done, plan.changes.size(), model.info.name, failed);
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
  // One list of interfaces, the ones plugged in (and ticked ones that aren't, so they can be
  // switched off). Whether Tormix drives an interface's own mixer (the Quantum, the Scarlett)
  // or mixes in software (any other one, docs/INTERFACES.md) is said on its row, not by
  // separate lists: to the user both are just their interface.
  caption("AUDIO INTERFACES");
  ImGui::TextDisabled("Tick the ones Tormix mixes for.");
  ImGui::BeginDisabled(fixedDevices_);
  const auto now = ImGui::GetTime();
  if (now - systemDevicesAt_ > 3.0) {
    systemDevicesAt_ = now;
    systemDevices_.clear();
    for (auto& d : audio::systemDevices())
      if (d.outputs() > 0) systemDevices_.push_back(std::move(d));
  }
  struct Row {
    std::string id, name, what, tip;
  };
  std::vector<Row> list;
  // Interfaces Tormix has a backend of its own for: plugged in when the system has a device of
  // theirs, or their session is connected.
  for (const auto& desc : backends::builtinBackends()) {
    if (!desc.create || desc.id == "system" || desc.id == "mock") continue;
    const auto dev = std::ranges::find_if(systemDevices_, [&](const auto& d) { return backends::nativeBackendOf(d.name) == desc.id; });
    const bool connected = std::ranges::any_of(
        std::views::iota(std::size_t{0}, devices_.size()),
        [&](std::size_t i) { return devices_[i].backend == desc.id && devices_[i].session->connected(); });
    const bool present = dev != systemDevices_.end() || connected;
    if (!present && !std::ranges::contains(layouts_.devices, desc.id)) continue;
    list.push_back({desc.id, dev != systemDevices_.end() ? dev->name : desc.displayName, present ? "its own mixer" : "not connected",
                    "Tormix works the interface's own mixer, as its maker's app does."});
  }
  // Any other interface: speakers and HDMI included. A choice saved under another name that
  // means a connected device (audio::matchDevice: Linux, a name from ALSA's days) is that
  // device's tick.
  const char* softTip = "Tormix mixes its inputs and what it plays in software (Settings > Audio for the latency).";
  std::map<std::string, std::string> chosenAs;  // device name: the id it was chosen under
  for (const auto& d : systemDevices_)
    if (!backends::nativeAudioDevice(d.name)) list.push_back({{}, d.name, std::format("{} in, {} out", d.inputs(), d.outputs()), softTip});
  for (const auto& id : layouts_.devices)
    if (backends::kindOf(id) == "system") {
      const auto name = backends::optionsFor(id, {}).device;
      if (std::ranges::any_of(list, [&](const auto& r) { return r.id.empty() && r.name == name; })) continue;
      const auto means = std::ranges::find_if(systemDevices_, [&](const auto& d) { return audio::matchDevice(d.name, name); });
      if (means != systemDevices_.end() && !std::ranges::contains(layouts_.devices, backends::systemId(means->name)))
        chosenAs.emplace(means->name, id);
      else
        list.push_back({id, name, "not connected", softTip});
    }
  // The mock (no hardware) only while it is chosen: --backend mock is the way to it.
  if (std::ranges::contains(layouts_.devices, "mock")) list.push_back({"mock", "Mock mixer", "no hardware", "A made-up mixer, for trying Tormix."});
  for (auto& r : list)
    if (r.id.empty()) {
      const auto as = chosenAs.find(r.name);
      r.id = as != chosenAs.end() ? as->second : backends::systemId(r.name);
    }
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

  // CABLED TOGETHER: only with two devices or more. A picture: each device a box, its output
  // groups as jacks on the right edge, its input groups on the left; a cable for each link.
  // Drag from an output to an input to connect; click a cable to change or remove it.
  std::vector<std::size_t> shown;
  for (std::size_t i = 0; i < devices_.size(); ++i)
    if (devices_[i].session->model()) shown.push_back(i);
  if (shown.empty()) return;
  ImGui::Dummy(ImVec2(0, 10));
  caption("CABLED TOGETHER");
  const bool picture = shown.size() + layouts_.gear.size() >= 2;
  ImGui::TextDisabled(picture ? "Is one device cabled into another (e.g. by ADAT)? Drag from its outputs to the other's inputs."
                              : "Gear cabled into your interface that Tormix can't talk to (an ADAT preamp, a converter)?");
  ImGui::Dummy(ImVec2(0, 4));
  drawAddGear();
  if (!picture) return;

  auto shortName = [](const std::string& id) {
    const auto* d = backends::findBackend(id);
    return d && !d->shortName.empty() ? d->shortName : id;
  };
  struct Jack {
    std::string key;    // outputs: param prefix ("route.adat."); inputs: first input's label
    std::string label;  // "ADAT out 1-8", "ADAT 1-16"
    int count = 0;
    ImVec2 pos;         // where cables attach
  };
  struct Box {
    std::size_t device;
    std::string backend;  // a device's backend id, or "gear:<id>"
    std::vector<Jack> outs, ins;
    ImVec2 a, b;
    std::string title;
    bool gear = false;
    // Its channels by name, in sections that fold out (inputs, outputs, from the computer).
    struct Row {
      std::string hw, name;
      std::vector<std::string> nameIds;  // the device's name params ("input.1.name", ...)
      std::vector<int> channels;         // its channel numbers (names kept by Tormix when it can't)
      std::string mixId;                 // or its mix
    };
    struct Section {
      std::string title;
      std::vector<Row> rows;
    };
    std::vector<Section> sections;
    float jacksBottom = 0.0f;
  };
  std::vector<Box> boxes;
  for (const auto i : shown) {
    const auto& d = devices_[i];
    const auto& m = *d.session->model();
    Box box{i, d.backend, {}, {}, {}, {}, DeviceSet::nameOf(d), false, {}, 0.0f};
    // Outputs: groups of numbered routing outputs ("route.adat.1".."route.adat.8").
    std::map<std::string, std::vector<std::string>> groups;
    // Only sockets a cable plugs into: not the routes to an internal mixer or to the computer.
    for (const auto& [id, prm] : m.params)
      if (id.starts_with("route.") && !id.starts_with("route.mixer.") && !id.starts_with("route.usb.") && !prm.info.group.empty() &&
          trailingNumber(id) > 0)
        groups[id.substr(0, id.find_last_of('.') + 1)].push_back(id);
    // "Line out 1 (Monitor L)" -> "Line out 1": the jack, not what the user calls it.
    auto plain = [](std::string label) {
      if (const auto paren = label.find(" ("); paren != std::string::npos) label.resize(paren);
      return label;
    };
    for (auto& [prefix, ids] : groups) {
      std::ranges::sort(ids, {}, [](const std::string& x) { return trailingNumber(x); });
      const auto* f = m.find(ids.front());
      const auto* l = m.find(ids.back());
      box.outs.push_back({prefix, f && l && !f->info.label.empty() ? rangeLabel(plain(f->info.label), plain(l->info.label)) : prefix,
                          static_cast<int>(ids.size()), {}});
    }
    // Inputs: hardware inputs grouped by name without the number ("ADAT 1".."ADAT 16").
    std::vector<std::pair<std::string, std::vector<const Channel*>>> ins;
    for (const auto& ch : m.inputs) {
      if (ch.kind == ChannelKind::Playback) continue;
      auto stem = ch.hardwareLabel;
      while (!stem.empty() && (std::isdigit(static_cast<unsigned char>(stem.back())) || stem.back() == ' ')) stem.pop_back();
      if (ins.empty() || ins.back().first != stem) ins.push_back({stem, {}});
      ins.back().second.push_back(&ch);
    }
    // A group split where cables land on it (Scarlett into ADAT 1-8, a preamp into 9-16): a jack each.
    for (const auto& [stem, chans] : ins) {
      std::set<std::size_t> cuts{0, chans.size()};
      for (const auto& l : layouts_.links) {
        if (l.to != d.backend) continue;
        const auto at = std::ranges::find(chans, l.toFirst, &Channel::hardwareLabel);
        if (at == chans.end()) continue;
        const auto k = static_cast<std::size_t>(at - chans.begin());
        cuts.insert(k);
        cuts.insert(std::min(chans.size(), k + static_cast<std::size_t>(l.count)));
      }
      for (auto it = cuts.begin(); std::next(it) != cuts.end(); ++it) {
        const auto* f = chans[*it];
        const auto* last = chans[*std::next(it) - 1];
        box.ins.push_back({f->hardwareLabel, rangeLabel(f->hardwareLabel, last->hardwareLabel), static_cast<int>(*std::next(it) - *it), {}});
      }
    }
    // Its channels by name: pairs as one row ("In 1/2 · D-05"), the mixes, the computer's.
    const auto& devLayout = layouts_.forDevice(m.info.id);
    auto pairRows = [&](auto keep) {
      std::vector<Box::Row> rows;
      for (const auto& ch : m.inputs) {
        if (!keep(ch)) continue;
        const Channel* partner = ch.stereoPartner ? m.input(*ch.stereoPartner) : nullptr;
        if (partner && partner->number < ch.number) continue;  // shown with its left side
        // The device's own name, else the one Tormix keeps for it.
        std::string name = ch.userLabel;
        if (name.empty())
          if (auto it = devLayout.channels.find(ch.number); it != devLayout.channels.end()) name = it->second.label;
        if (partner && name.size() > 2 && (name.ends_with(" L") || name.ends_with(" l"))) name.resize(name.size() - 2);
        Box::Row r{stripSource(ch, partner), name, {ch.id + ".name"}, {ch.number}, {}};
        if (partner) {
          r.nameIds.push_back(partner->id + ".name");
          r.channels.push_back(partner->number);
        }
        rows.push_back(std::move(r));
      }
      return rows;
    };
    box.sections.push_back({"Inputs", pairRows([](const Channel& c) { return c.kind == ChannelKind::Analog || c.kind == ChannelKind::Digital; })});
    {
      Box::Section outs{"Outputs", {}};
      for (const auto& mix : m.mixes) {
        const auto name = devLayout.mixLabelFor(mix);
        outs.rows.push_back({mix.hardwareLabel.empty() ? mix.label : mix.hardwareLabel, name == mix.hardwareLabel ? std::string{} : name,
                             {"mix." + mix.id + ".name"}, {}, mix.id});
      }
      box.sections.push_back(std::move(outs));
    }
    box.sections.push_back({"From the computer", pairRows([](const Channel& c) { return c.kind == ChannelKind::Playback; })});
    std::erase_if(box.sections, [](const Box::Section& sec) { return sec.rows.empty(); });
    boxes.push_back(std::move(box));
  }

  // Other gear: outputs only.
  for (const auto& g : layouts_.gear) {
    Box box{0, std::string(surface::kGearPrefix) + g.id, {}, {}, {}, {}, g.name, true, {}, 0.0f};
    for (const auto& o : g.outputs) box.outs.push_back({o.name, std::format("{} 1-{}", o.name, o.count), o.count, {}});
    boxes.push_back(std::move(box));
  }
  // Senders on the left, receivers on the right: cables run left to right through the gap.
  std::ranges::stable_sort(boxes, [&](const Box& x, const Box& y) {
    auto sends = [&](const Box& b) { return std::ranges::any_of(layouts_.links, [&](const auto& l) { return l.from == b.backend; }); };
    return sends(x) && !sends(y);
  });
  // Layout: senders stacked in a left column, the others in a right one; cables cross the gap.
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float gap = 120.0f, rowH = ImGui::GetFrameHeight() + 4.0f, headH = ImGui::GetFrameHeight() + 10.0f;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float boxW = std::min(360.0f, (avail - gap) * 0.5f);
  auto sendsAny = [&](const Box& b) { return std::ranges::any_of(layouts_.links, [&](const auto& l) { return l.from == b.backend; }); };
  float colY[2] = {origin.y, origin.y};
  for (auto& b : boxes) {
    const int col = sendsAny(b) ? 0 : 1;
    float h = headH + rowH * static_cast<float>(std::max(b.outs.size(), b.ins.size())) + 8.0f;
    b.jacksBottom = h;
    const float secH = ImGui::GetTextLineHeight() + 8.0f, lineH = ImGui::GetFrameHeight() + 3.0f;  // a row: a name field
    for (const auto& sec : b.sections)
      h += secH + (unfoldRigSections || openRigSections_.contains(b.backend + "/" + sec.title)
                       ? lineH * static_cast<float>(sec.rows.size()) + 4.0f
                       : 0.0f);
    if (!b.sections.empty()) h += 6.0f;
    b.a = ImVec2(origin.x + static_cast<float>(col) * (boxW + gap), colY[col]);
    b.b = ImVec2(b.a.x + boxW, b.a.y + h);
    colY[col] += h + 10.0f;
    for (std::size_t r = 0; r < b.ins.size(); ++r) b.ins[r].pos = ImVec2(b.a.x, b.a.y + headH + rowH * (static_cast<float>(r) + 0.5f));
    for (std::size_t r = 0; r < b.outs.size(); ++r) b.outs[r].pos = ImVec2(b.b.x, b.a.y + headH + rowH * (static_cast<float>(r) + 0.5f));
  }
  const float maxH = std::max(colY[0], colY[1]) - origin.y;
  // The boxes.
  for (const auto& b : boxes) {
    dl->AddRectFilled(b.a, b.b, theme::kSurfaceCard, theme::kRadiusCard);
    dl->AddRect(b.a, b.b, theme::kBorder, theme::kRadiusCard);
    const float is = ImGui::GetFrameHeight() * 0.8f;
    // Other gear: the icon dimmed (Tormix doesn't talk to it); click its name for rename/remove.
    ui::drawIcon(dl, ui::Icon::Interface, ImVec2(b.a.x + 10 + is * 0.5f, b.a.y + headH * 0.5f), is,
                 b.gear ? theme::kTextMuted : theme::kBrandElectric, b.gear ? theme::kTextMuted : theme::kBrandSpark);
    dl->AddText(ImVec2(b.a.x + 18 + is, b.a.y + (headH - ImGui::GetTextLineHeight()) * 0.5f), theme::kText, b.title.c_str());
    if (b.gear) {
      ImGui::SetCursorScreenPos(b.a);
      ImGui::InvisibleButton(std::format("##gearhead{}", b.backend).c_str(), ImVec2(b.b.x - b.a.x, headH));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s: gear Tormix has no connection to\nClick to rename or remove it", b.title.c_str());
      if (ImGui::IsItemClicked()) {
        gearEditing_ = b.backend.substr(surface::kGearPrefix.size());
        copyToBuffer(gearName_, b.title);
        ImGui::OpenPopup("##gearedit");
      }
    }
    for (const auto& j : b.ins) {
      dl->AddCircleFilled(j.pos, 5.0f, theme::kSurfaceWell);
      dl->AddCircle(j.pos, 5.0f, theme::kTextMuted, 12, 1.5f);
      dl->AddText(ImVec2(j.pos.x + 10, j.pos.y - ImGui::GetTextLineHeight() * 0.5f), theme::kTextCaption, j.label.c_str());
    }
    for (const auto& j : b.outs) {
      dl->AddCircleFilled(j.pos, 5.0f, theme::kSurfaceWell);
      dl->AddCircle(j.pos, 5.0f, theme::kBrandSpark, 12, 1.5f);
      const float tw = ImGui::CalcTextSize(j.label.c_str()).x;
      dl->AddText(ImVec2(j.pos.x - 10 - tw, j.pos.y - ImGui::GetTextLineHeight() * 0.5f), theme::kTextCaption, j.label.c_str());
    }
    // Its channels by name, in sections that fold out; click a name to rename it.
    if (!b.sections.empty()) {
      float y = b.a.y + b.jacksBottom;
      dl->AddLine(ImVec2(b.a.x + 8, y), ImVec2(b.b.x - 8, y), theme::kBorderDivider);
      y += 4.0f;
      const float secH = ImGui::GetTextLineHeight() + 8.0f, lineH = ImGui::GetFrameHeight() + 3.0f;  // a row: a name field
      float portColumn = 0.0f;  // as wide as the box's longest port name: names line up in every section
      for (const auto& sec : b.sections)
        for (const auto& r : sec.rows) portColumn = std::max(portColumn, ImGui::CalcTextSize(r.hw.c_str()).x);
      portColumn += 16.0f;
      for (const auto& sec : b.sections) {
        const std::string key = b.backend + "/" + sec.title;
        if (unfoldRigSections) openRigSections_.insert(key);
        const bool open = openRigSections_.contains(key);
        ImGui::SetCursorScreenPos(ImVec2(b.a.x + 4, y));
        if (ImGui::InvisibleButton(("##sec" + key).c_str(), ImVec2(b.b.x - b.a.x - 8, secH))) {
          if (open) openRigSections_.erase(key);
          else openRigSections_.insert(key);
        }
        const bool hot = ImGui::IsItemHovered();
        if (hot) dl->AddRectFilled(ImVec2(b.a.x + 4, y), ImVec2(b.b.x - 4, y + secH), theme::kSurfaceCardHover, theme::kRadiusFrame);
        const float cy = y + secH * 0.5f, t = 4.0f, cx = b.a.x + 16;
        if (open) dl->AddTriangleFilled(ImVec2(cx - t, cy - t * 0.5f), ImVec2(cx + t, cy - t * 0.5f), ImVec2(cx, cy + t * 0.6f), theme::kTextMuted);
        else dl->AddTriangleFilled(ImVec2(cx - t * 0.5f, cy - t), ImVec2(cx - t * 0.5f, cy + t), ImVec2(cx + t * 0.6f, cy), theme::kTextMuted);
        dl->AddText(ImVec2(b.a.x + 28, cy - ImGui::GetTextLineHeight() * 0.5f), theme::kText, sec.title.c_str());
        const auto count = std::format("{}", sec.rows.size());
        dl->AddText(ImVec2(b.b.x - 12 - ImGui::CalcTextSize(count.c_str()).x, cy - ImGui::GetTextLineHeight() * 0.5f), theme::kTextMuted,
                    count.c_str());
        y += secH;
        if (!open) continue;
        for (const auto& r : sec.rows) {
          // The port (grey), and a field with the user's name for it: click and type, Enter saves.
          const float nx = b.a.x + 28, namesX = nx + portColumn;
          const float fh = ImGui::GetFrameHeight();
          dl->AddText(ImVec2(nx, y + (fh - ImGui::GetTextLineHeight()) * 0.5f), theme::kTextMuted, r.hw.c_str());
          const std::string id = b.backend + "/" + r.hw;
          auto& buf = rigNameBufs_[id];
          ImGui::SetCursorScreenPos(ImVec2(namesX, y));
          ImGui::SetNextItemWidth(b.b.x - namesX - 10);
          ImGui::PushID(id.c_str());
          const bool editing = ImGui::GetActiveID() == ImGui::GetID("##name");
          if (!editing) {  // follow the device's name while not typing; the port's own when it has none
            copyToBuffer(buf, r.name.empty() ? r.hw : r.name);
          }
          ImGui::InputText("##name", buf.data(), buf.size());
          if (ImGui::IsItemDeactivatedAfterEdit() && b.device < devices_.size()) {
            // Into the device when it stores names (a pair gets "Name L" and "Name R", like the
            // strips write it); else Tormix keeps the name (the Scarlett 2nd gen stores none).
            // The port's own name (or nothing) means no name of its own.
            const std::string typed = buf.data();
            const std::string name = typed == r.hw ? std::string{} : typed;
            auto& ses = *devices_[b.device].session;
            const bool onDevice = !r.nameIds.empty() && ses.param(r.nameIds.front()) && !ses.param(r.nameIds.front())->info.readOnly;
            const bool pair = r.nameIds.size() == 2 || r.channels.size() == 2;
            auto named = [&](std::size_t i) { return pair && !name.empty() ? name + (i == 0 ? " L" : " R") : name; };
            if (onDevice) {
              for (std::size_t i = 0; i < r.nameIds.size(); ++i) setParam(ses, r.nameIds[i], named(i));
            } else if (const auto& md = ses.model()) {
              auto& lay = layouts_.forDevice(md->info.id);
              if (!r.mixId.empty()) lay.mixLabels[r.mixId] = name;
              for (std::size_t i = 0; i < r.channels.size(); ++i) lay.channels[r.channels[i]].label = named(i);
              markLayoutDirty();
            }
          }
          if (ImGui::IsItemHovered() && !editing) ImGui::SetTooltip("%s: its name in the mixer (stored in the device)", r.hw.c_str());
          ImGui::PopID();
          y += lineH;
        }
        y += 4.0f;
      }
    }
  }
  auto findBox = [&](const std::string& backend) -> Box* {
    for (auto& b : boxes)
      if (b.backend == backend) return &b;
    return nullptr;
  };
  auto cable = [&](ImVec2 p, ImVec2 q, ImU32 col, float thick) {
    const float dx = std::max(40.0f, std::abs(q.x - p.x) * 0.5f);
    dl->AddBezierCubic(p, ImVec2(p.x + dx, p.y), ImVec2(q.x - dx, q.y), q, col, thick, 24);
  };
  auto nearCable = [&](ImVec2 p, ImVec2 q, ImVec2 m) {
    const float dx = std::max(40.0f, std::abs(q.x - p.x) * 0.5f);
    for (int i = 0; i <= 24; ++i) {
      const float t = static_cast<float>(i) / 24.0f, u = 1.0f - t;
      const ImVec2 c(u * u * u * p.x + 3 * u * u * t * (p.x + dx) + 3 * u * t * t * (q.x - dx) + t * t * t * q.x,
                     u * u * u * p.y + 3 * u * u * t * p.y + 3 * u * t * t * q.y + t * t * t * q.y);
      if ((c.x - m.x) * (c.x - m.x) + (c.y - m.y) * (c.y - m.y) < 49.0f) return true;
    }
    return false;
  };
  // The cables, and where the input they land on starts.
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  std::optional<std::size_t> hotCable;
  std::string hotCableText;  // "<device> ADAT out 1-8 into <device>, from ADAT 1"
  for (std::size_t i = 0; i < layouts_.links.size(); ++i) {
    const auto& l = layouts_.links[i];
    auto* fb = findBox(l.from);
    auto* tb = findBox(l.to);
    if (!fb || !tb) continue;
    const auto o = std::ranges::find(fb->outs, l.fromPrefix, &Jack::key);
    if (o == fb->outs.end()) continue;
    // The input group that holds its first input.
    const Jack* in = nullptr;
    for (const auto& j : tb->ins)
      if (j.key == l.toFirst) in = &j;
    if (!in) continue;
    const bool hot = ImGui::IsWindowHovered() && nearCable(o->pos, in->pos, mouse);
    if (hot) {
      hotCable = i;
      hotCableText = std::format("{} {} into {}, from {}", fb->title, o->label, tb->title, l.toFirst);
    }
    cable(o->pos, in->pos, hot ? theme::kBrandSpark : theme::kBrandElectric, hot ? 4.0f : 3.0f);
    dl->AddCircleFilled(o->pos, 4.0f, theme::kBrandSpark);
    dl->AddCircleFilled(in->pos, 4.0f, theme::kBrandElectric);
  }
  // Dragging a new cable from an output.
  auto& dragging = cableDrag_;
  for (auto& b : boxes)
    for (const auto& j : b.outs) {
      ImGui::SetCursorScreenPos(ImVec2(j.pos.x - 9, j.pos.y - 9));
      ImGui::InvisibleButton(std::format("##out{}{}", b.backend, j.key).c_str(), ImVec2(18, 18));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nDrag to the inputs it's cabled into", j.label.c_str());
      if (ImGui::IsItemActivated()) dragging = std::pair{b.backend, j.key};
    }
  if (dragging && !findBox(dragging->first)) dragging.reset();  // its device went meanwhile
  if (dragging) {
    if (auto* fb = findBox(dragging->first)) {
      const auto o = std::ranges::find(fb->outs, dragging->second, &Jack::key);
      if (o != fb->outs.end()) cable(o->pos, mouse, theme::kBrandSpark, 3.0f);
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        // Dropped: on an input jack of another device?
        for (auto& tb : boxes)
          for (const auto& j : tb.ins)
            if (tb.backend != dragging->first && std::abs(mouse.x - j.pos.x) < 14 && std::abs(mouse.y - j.pos.y) < 12 && o != fb->outs.end()) {
              std::erase_if(layouts_.links, [&](const surface::DeviceLink& l) { return l.from == fb->backend && l.fromPrefix == o->key; });
              layouts_.links.push_back({.from = fb->backend, .fromPrefix = o->key, .count = o->count, .to = tb.backend, .toFirst = j.key});
              markLayoutDirty();
            }
        dragging.reset();
      }
    }
  }
  // Click a cable: where it starts on the inputs, or remove it.
  auto& editing = cableEditing_;
  if (hotCable && !dragging) {
    ImGui::SetTooltip("%s\nClick to change or remove", hotCableText.c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      editing = *hotCable;
      ImGui::OpenPopup("##cable");
    }
  }
  if (ImGui::BeginPopup("##gearedit")) {
    auto it = std::ranges::find(layouts_.gear, gearEditing_, &surface::OtherGear::id);
    if (it != layouts_.gear.end()) {
      ImGui::SetNextItemWidth(200);
      if (ImGui::InputText("Name", gearName_.data(), gearName_.size()) && gearName_[0]) {
        it->name = gearName_.data();
        markLayoutDirty();
      }
      ImGui::Separator();
      if (ImGui::MenuItem(std::format("Remove {}", it->name).c_str())) {
        const auto from = std::string(surface::kGearPrefix) + it->id;
        std::erase_if(layouts_.links, [&](const surface::DeviceLink& l) { return l.from == from; });
        layouts_.gear.erase(it);
        markLayoutDirty();
      }
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("##cable")) {
    if (editing < layouts_.links.size()) {
      auto& l = layouts_.links[editing];
      ImGui::TextDisabled("%s: %d outputs into %s", shortName(l.from).c_str(), l.count, shortName(l.to).c_str());
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted("Starting at");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(140);
      if (const auto* dst = devices_.sessionFor(l.to); dst && dst->model() && ImGui::BeginCombo("##first", l.toFirst.c_str())) {
        for (const auto& ch : dst->model()->inputs)
          if (ch.kind != ChannelKind::Playback && ImGui::Selectable(ch.hardwareLabel.c_str(), ch.hardwareLabel == l.toFirst)) {
            l.toFirst = ch.hardwareLabel;
            markLayoutDirty();
          }
        ImGui::EndCombo();
      }
      ImGui::Separator();
      if (ImGui::MenuItem("Remove this cable")) {
        layouts_.links.erase(layouts_.links.begin() + static_cast<std::ptrdiff_t>(editing));
        markLayoutDirty();
      }
    }
    ImGui::EndPopup();
  }
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + maxH + 6.0f));
  ImGui::Dummy(ImVec2(0, 0));
}

void App::drawAddGear() {
  if (ImGui::Button("+  Other gear...")) {
    gearName_.fill('\0');
    gearOutput_ = 0;
    gearCount_ = 8;
    ImGui::OpenPopup("##addgear");
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Gear Tormix can't talk to but that's cabled into a device (an ADAT preamp, a converter):\n"
                      "shown here with its cable, and on the strips it feeds");
  if (ImGui::BeginPopup("##addgear")) {
    caption("OTHER GEAR");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##gearname", "Its name, e.g. Ultragain", gearName_.data(), gearName_.size());
    static constexpr std::array<std::pair<const char*, int>, 4> kOuts{{{"ADAT out", 8}, {"S/PDIF out", 2}, {"AES out", 2}, {"Line out", 8}}};
    ImGui::SetNextItemWidth(140);
    if (ImGui::BeginCombo("##gearout", kOuts[static_cast<std::size_t>(gearOutput_)].first)) {
      for (int i = 0; i < static_cast<int>(kOuts.size()); ++i)
        if (ImGui::Selectable(kOuts[static_cast<std::size_t>(i)].first, i == gearOutput_)) {
          gearOutput_ = i;
          gearCount_ = kOuts[static_cast<std::size_t>(i)].second;
        }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::InputInt("##gearcount", &gearCount_);
    gearCount_ = std::clamp(gearCount_, 1, 64);
    ImGui::SameLine();
    ImGui::TextDisabled("outputs");
    const std::string name = gearName_.data();
    ImGui::BeginDisabled(name.empty());
    if (ImGui::Button("Add", ImVec2(120, 0))) {
      std::string id = platform::slug(name);
      for (int n = 2; std::ranges::any_of(layouts_.gear, [&](const auto& g) { return g.id == id; }); ++n) id += std::to_string(n);
      layouts_.gear.push_back({id, name, {{kOuts[static_cast<std::size_t>(gearOutput_)].first, gearCount_}}});
      markLayoutDirty();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Then drag a cable from it.");
    ImGui::EndPopup();
  }
}

void App::drawRouterView(const DeviceModel& m, float height) {
  auto& layout = layouts_.forDevice(m.info.id);
  // Rows: routing params by group; groups with a linked output first.
  std::map<std::string, std::vector<const Param*>> groups;
  for (const auto& [id, p] : m.params)
    if (p.info.kind == ParamKind::Enum && !p.info.group.empty() && p.info.group != "Device") groups[p.info.group].push_back(&p);
  if (groups.empty()) {
    ImGui::TextDisabled("This device has nothing to route.");
    return;
  }
  for (auto& [g, ps] : groups) std::ranges::sort(ps, {}, [](const Param* p) { return trailingNumber(p->info.id); });
  std::vector<std::pair<std::string, bool>> order;  // group, linked
  for (const auto& [g, ps] : groups)
    order.emplace_back(g, std::ranges::any_of(ps, [&](const Param* p) { return devices_.linkArrival(layouts_, p->info.id).has_value(); }));
  std::ranges::stable_sort(order, [](const auto& a, const auto& b) { return a.second && !b.second; });

  // Columns: the sources every routing param offers (its enum labels; 0 = Off). Physical inputs
  // always; other families (computer playback, mixes) when switched on.
  const auto& labels = groups.begin()->second.front()->info.enumLabels;
  const auto nLabels = labels.size();
  auto inputFor = [&](const std::string& label) -> const Channel* {
    const auto it = std::ranges::find(m.inputs, label, &Channel::hardwareLabel);
    return it == m.inputs.end() ? nullptr : &*it;
  };
  // Always shown: the physical inputs. The rest (the computer's playback, the mixes) by family, when switched on.
  auto alwaysShown = [&](const std::string& label) {
    const auto* ch = inputFor(label);
    return ch && ch->kind != ChannelKind::Playback;
  };
  std::vector<std::string> families;  // other families, in order
  for (std::size_t i = 1; i < nLabels; ++i)
    if (!alwaysShown(labels[i]) && std::ranges::find(families, sourceFamily(labels[i])) == families.end())
      families.push_back(sourceFamily(labels[i]));
  struct Col {
    int source = -1;  // -1: a gap between families
  };
  std::vector<Col> cols;
  std::string prevFamily;
  for (std::size_t i = 1; i < nLabels; ++i) {
    const bool input = alwaysShown(labels[i]);
    const auto fam = sourceFamily(labels[i]);
    if (!input && !matrixShown_.contains(fam)) continue;
    if (!prevFamily.empty() && fam != prevFamily) cols.push_back({});
    cols.push_back({static_cast<int>(i)});
    prevFamily = fam;
  }
  auto sourceName = [&](int src) {
    if (const auto* ch = inputFor(labels[static_cast<std::size_t>(src)])) return layout.labelFor(*ch);
    return labels[static_cast<std::size_t>(src)];
  };
  auto sourceTitle = [&](int src) {  // "TD-25 L (In 3)"
    const auto name = sourceName(src);
    const auto& hw = labels[static_cast<std::size_t>(src)];
    return name == hw ? name : std::format("{} ({})", name, hw);
  };

  // Header line: what the view is, what else can be shown.
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("Click a cell to send that source to that output. Each output takes one source; a source can feed any number.");
  for (const auto& fam : families) {
    ImGui::SameLine();
    bool on = matrixShown_.contains(fam);
    const auto label = fam == "Playback" ? std::string("From the computer") : fam == "Mix" ? std::string("Internal mixes") : fam;
    if (ImGui::Checkbox(std::format("{}##fam", label).c_str(), &on)) {
      if (on) matrixShown_.insert(fam);
      else matrixShown_.erase(fam);
    }
  }

  const float cellW = 22.0f, gapW = 8.0f, rowH = ImGui::GetFrameHeight();
  const float nameLen = 96.0f, meterLen = 48.0f;
  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit |
                                ImGuiTableFlags_NoPadInnerX | ImGuiTableFlags_BordersOuter;
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
  if (!ImGui::BeginTable("##matrix", static_cast<int>(cols.size()) + 2, flags, ImVec2(0, height - ImGui::GetFrameHeightWithSpacing()))) {
    ImGui::PopStyleVar();
    return;
  }
  ImGui::TableSetupScrollFreeze(1, 1);
  ImGui::TableSetupColumn("out", ImGuiTableColumnFlags_WidthFixed, 230.0f);
  for (std::size_t c = 0; c < cols.size(); ++c)
    ImGui::TableSetupColumn(std::format("##c{}", c).c_str(), ImGuiTableColumnFlags_WidthFixed, cols[c].source < 0 ? gapW : cellW);
  ImGui::TableSetupColumn("level", ImGuiTableColumnFlags_WidthFixed, 220.0f);

  auto* dl = ImGui::GetWindowDrawList();
  std::pair<int, int> hover{-1, -1};
  const auto [hoverRow, hoverSrc] = matrixHover_;

  // Header row: source names (standing up) and their levels.
  ImGui::TableNextRow(ImGuiTableRowFlags_Headers, nameLen + meterLen + 14.0f);
  ImGui::TableNextColumn();
  {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(ImVec2(p.x + 8, p.y + nameLen + meterLen - ImGui::GetTextLineHeight()), theme::kTextCaption, "Outputs");
    dl->AddText(ImVec2(p.x + 8, p.y + 4), theme::kTextCaption, "Sources");
  }
  for (const auto& col : cols) {
    ImGui::TableNextColumn();
    if (col.source < 0) continue;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (col.source == hoverSrc) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, theme::kSurfaceCardHover);
    const auto* ch = inputFor(labels[static_cast<std::size_t>(col.source)]);
    bool used = false;
    for (const auto& [g, ps] : groups)
      used = used || std::ranges::any_of(ps, [&](const Param* q) { return enumIndex(*q) == static_cast<std::size_t>(col.source); });
    const float lineH = ImGui::GetTextLineHeight();
    verticalText(dl, ImVec2(p.x + (cellW - lineH) * 0.5f, p.y + nameLen), sourceName(col.source),
                 used ? theme::kText : theme::kTextMuted, nameLen - 4.0f);
    if (ch) {
      const float mx = p.x + cellW * 0.5f - 3.0f;
      vMeter(dl, ImVec2(mx, p.y + nameLen + 6), ImVec2(mx + 6, p.y + nameLen + 6 + meterLen),
             meterView(ch->id).value_or(ui::MeterView{}));
    }
    ImGui::PushID(col.source);
    ImGui::InvisibleButton("##src", ImVec2(cellW, nameLen + meterLen + 10));
    auto& rename = sourceRename_;
    if (ch && (ImGui::IsItemClicked(ImGuiMouseButton_Right) ||
               (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)))) {
      const auto cur = layout.labelFor(*ch);
      copyToBuffer(rename, cur != ch->hardwareLabel ? cur : std::string{});
      ImGui::OpenPopup("##rename");
    }
    if (ch && ImGui::BeginPopup("##rename")) {
      ImGui::TextDisabled("Name for %s on this device (empty: %s)", ch->hardwareLabel.c_str(), ch->hardwareLabel.c_str());
      if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
      ImGui::SetNextItemWidth(220);
      if (ImGui::InputText("##name", rename.data(), rename.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        layout.channels[ch->number].label = rename.data();
        markLayoutDirty();
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
    if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
      const auto v = ch ? meterView(ch->id) : std::nullopt;
      ImGui::SetTooltip("%s%s%s", sourceTitle(col.source).c_str(),
                        !ch ? "" : !used ? "\nNot sent anywhere" : v && v->peakDb > ui::kMeterFloorDb ? std::format("\nPeak {:.0f} dBFS", v->peakDb).c_str() : "\nSilent",
                        ch ? "\nDouble-click to name it" : "");
      hover = {-1, col.source};
    }
  }
  ImGui::TableNextColumn();

  // Rows: per group, a header (fold, link hint), then one row per output.
  int row = 0;
  for (const auto& [g, linked] : order) {
    const auto& ps = groups[g];
    ImGui::TableNextRow(0, rowH + (linked ? ImGui::GetTextLineHeight() : 0.0f) + 6.0f);
    ImGui::TableNextColumn();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f);
    const auto fed = std::ranges::count_if(ps, [](const Param* q) { return enumIndex(*q) != 0; });
    ImGui::SetNextItemOpen(ps.size() <= 10, ImGuiCond_FirstUseEver);
    const bool open = ImGui::TreeNodeEx(std::format("{}##grp", g).c_str(), ImGuiTreeNodeFlags_NoTreePushOnOpen);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%zd of %zu fed", fed, ps.size());
    if (linked) {
      // Where these outputs are cabled to (a rig link), as a hint: the device, not its channels.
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
    for (std::size_t c = 0; c < cols.size() + 1; ++c) ImGui::TableNextColumn();
    if (!open) {
      row += static_cast<int>(ps.size());
      continue;
    }

    for (const auto* p : ps) {
      const int r = row++;
      const std::string& id = p->info.id;
      const auto cur = static_cast<int>(enumIndex(*p).value_or(0));
      const auto to = devices_.linkArrival(layouts_, id);
      ImGui::PushID(id.c_str());
      ImGui::TableNextRow(0, rowH);
      if (r == hoverRow) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, theme::kSurfaceCardHover);
      ImGui::TableNextColumn();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetTreeNodeToLabelSpacing());
      ImGui::AlignTextToFramePadding();
      const auto& label = p->info.label.empty() ? id : p->info.label;
      if (cur == 0 && to) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", label.c_str());
      else ImGui::TextUnformatted(label.c_str());
      if (ImGui::IsItemHovered()) {
        hover = {r, -1};
        if (to) ImGui::SetTooltip("%s\nCabled to the %s (%s)%s", label.c_str(), to->device.c_str(), to->hardware.c_str(),
                                  cur == 0 ? "\nNothing feeds it: that input gets silence" : "");
      }

      for (const auto& col : cols) {
        ImGui::TableNextColumn();
        if (col.source < 0) continue;
        const auto si = static_cast<std::size_t>(col.source);
        const std::string& why = si < p->info.enumBlocked.size() ? p->info.enumBlocked[si] : std::string{};
        const bool lit = cur == col.source;
        if (col.source == hoverSrc && r != hoverRow) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, theme::kSurfaceCardHover);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton(std::format("##{}", col.source).c_str(), ImVec2(cellW, rowH));
        const bool hov = ImGui::IsItemHovered();
        const ImVec2 c(a.x + cellW * 0.5f, a.y + rowH * 0.5f);
        if (hov) {
          hover = {r, col.source};
          dl->AddRectFilled(ImVec2(a.x + 1, a.y + 1), ImVec2(a.x + cellW - 1, a.y + rowH - 1), theme::kControlHover, 3.0f);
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
          const auto src = sourceTitle(col.source);
          if (!why.empty()) ImGui::SetTooltip("%s can't take %s:\n%s", label.c_str(), src.c_str(), why.c_str());
          else if (lit) ImGui::SetTooltip("%s gets %s.\nClick: turn it off", label.c_str(), src.c_str());
          else ImGui::SetTooltip("Click: %s gets %s\n(now: %s)", label.c_str(), src.c_str(), cur == 0 ? "nothing" : sourceTitle(cur).c_str());
        }
        if (ImGui::IsItemClicked() && why.empty())
          setParam(id, enumValue(lit ? 0 : si, nLabels));
      }

      // Its level, and its source when that column is hidden.
      ImGui::TableNextColumn();
      {
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const auto v = cur == 0 ? std::nullopt : meterView(id);
        hMeter(dl, ImVec2(a.x + 10, a.y + rowH * 0.5f - 3), ImVec2(a.x + 80, a.y + rowH * 0.5f + 3), v.value_or(ui::MeterView{}));
        ImGui::Dummy(ImVec2(84, rowH));
        const bool shown = std::ranges::any_of(cols, [&](const Col& c) { return c.source == cur; });
        if (cur != 0 && !shown) {
          ImGui::SameLine();
          ImGui::AlignTextToFramePadding();
          ImGui::TextDisabled("<- %s", sourceTitle(cur).c_str());
        }
      }
      ImGui::PopID();
    }
  }
  ImGui::EndTable();
  ImGui::PopStyleVar();
  matrixHover_ = hover;
}

}  // namespace tormix::desktop
