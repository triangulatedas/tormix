// Settings > General: the whole rig in one file (docs/RIG_TRANSFER.md): export, and an import
// that shows how the file's MIDI ports are matched to the ones here and what each audio
// interface's settings would change, before anything is replaced or written.

#include <array>
#include <format>

#include <imgui.h>

#include "rig_transfer_page.hpp"
#include "midi_view.hpp"
#include "tormix/platform/files.hpp"
#include "ui_common.hpp"

namespace tormix::desktop {

namespace {

constexpr std::array<SDL_DialogFileFilter, 2> kRigFilter{{{"Tormix rig", "json"}, {"All files", "*"}}};

// "the Quantum HD 8" when it's connected here, the index of its session; else nullopt.
std::optional<std::size_t> connectedDevice(const DeviceSet& devices, const DeviceInfo& from) {
  std::optional<std::size_t> byName;
  for (std::size_t i = 0; i < devices.size(); ++i) {
    const auto& m = devices[i].session->model();
    if (!devices[i].session->connected() || !m) continue;
    if (!from.id.empty() && m->info.id == from.id) return i;
    if (!byName && m->info.name == from.name) byName = i;
  }
  return byName;
}

}  // namespace

void RigTransferPage::importRig(const std::filesystem::path& file) {
  auto parsed = platform::readFile(file).and_then(midi::parseRigTransfer);
  if (!parsed) {
    status_ = std::format("{}: {}", file.filename().string(), parsed.error());
    return;
  }
  rigImport_ = RigImport{};
  rigImport_->file = file.filename().string();
  rigImport_->matches = midi::matchPorts(*parsed, midi_.midiInputs(), midi_.midiOutputs());
  for (const auto& d : parsed->devices) {
    RigImport::Device dev;
    if (auto s = parseSettings(d)) {
      dev.write = connectedDevice(devices_, s->device).has_value();
      dev.settings = std::move(*s);
      rigImport_->devices.push_back(std::move(dev));
    }
  }
  rigImport_->transfer = std::move(*parsed);
  askRigImport_ = true;
  showPage_();
}

void RigTransferPage::exportRigTo(const std::string& path) {
  auto t = midi_.exportRig();
  for (const auto& d : devices_)
    if (const auto& m = d.session->model(); m && d.session->connected()) t.devices.push_back(settingsJson(captureSettings(*m)));
  if (auto r = platform::writeFileAtomic(path, midi::rigTransferJson(t)); r)
    status_ = std::format("The rig saved in {}: {} tracks, {} performances, {} files, {} audio interface{}",
                          std::filesystem::path(path).filename().string(), t.rig.tracks.size(), t.rig.performances.size(),
                          t.files.size(), t.devices.size(), t.devices.size() == 1 ? "" : "s");
  else
    status_ = std::format("Saving the rig failed: {}", r.error());
}

void RigTransferPage::takeFiles() {
  if (auto path = exportRig_.take()) {
    if (const auto file = saveName(std::move(*path), ".json")) exportRigTo(*file);
    else status_ = file.error();
  }
  if (const auto path = importRig_.take()) importRig(*path);
}

void RigTransferPage::update() {
  if (!pendingRigImport_.empty() && midi_.started()) importRig(std::exchange(pendingRigImport_, {}));
}

void RigTransferPage::draw() {
  ImGui::Dummy(ImVec2(0, 8));
  caption("RIG");
  ImGui::TextDisabled("The whole setup in one file, to carry it to another computer: tracks, performances,\n"
                      "port names and sound lists, and the settings of the audio interfaces connected.");
  if (ImGui::Button("Export rig...")) exportRig_.save(kRigFilter);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Saves the rig and the connected audio interfaces' settings in a file");
  ImGui::SameLine();
  if (ImGui::Button("Import rig...")) importRig_.open(kRigFilter);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Shows how the file's MIDI ports are matched to the ones here,\n"
                      "and what it would change, before anything is replaced.\n"
                      "A rig.json from another computer's settings folder works too.");

  if (askRigImport_) {
    ImGui::OpenPopup("Import rig");
    askRigImport_ = false;
  }
  if (!ImGui::BeginPopupModal("Import rig", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  if (!rigImport_) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  auto& imp = *rigImport_;
  const auto& t = imp.transfer;
  ImGui::Text("%s: %zu tracks, %zu performances%s", imp.file.c_str(), t.rig.tracks.size(), t.rig.performances.size(),
              t.files.empty() ? "" : std::format(", {} files", t.files.size()).c_str());
  if (!t.system.empty() || !t.exported.empty())
    ImGui::TextDisabled("Exported%s%s", t.system.empty() ? "" : std::format(" on {}", t.system).c_str(),
                        t.exported.empty() ? "" : std::format(", {}", t.exported).c_str());
  if (t.bare) ImGui::TextDisabled("A plain rig.json: no sound files, ports or audio interface settings in it");
  const bool listWasOpen = std::exchange(imp.listOpen, false);  // Esc closes an open list first
  drawRigPorts(imp);
  const auto writes = drawRigDevices(imp);

  ImGui::Dummy(ImVec2(0, 4));
  ImGui::TextDisabled("Replaces this computer's MIDI setup; this computer's audio output settings stay.\n"
                      "The rig as it was is kept as \"rig before import.json\" in the settings folder.");
  ImGui::Dummy(ImVec2(0, 4));
  if (ImGui::Button("Import", ImVec2(120, 0))) {
    finishRigImport(imp, writes);
    rigImport_.reset();
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel", ImVec2(120, 0)) || (!listWasOpen && ImGui::IsKeyPressed(ImGuiKey_Escape))) {
    rigImport_.reset();
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

// The file's ports, and the one here each becomes (the user may choose another).
void RigTransferPage::drawRigPorts(RigImport& imp) {
  const auto& t = imp.transfer;
  ImGui::Dummy(ImVec2(0, 4));
  caption("MIDI PORTS");
  const float rowH = ImGui::GetFrameHeightWithSpacing();
  const float h = std::min(static_cast<float>(imp.matches.size()) + 1.0f, 12.0f) * rowH + ImGui::GetStyle().CellPadding.y * 2;
  if (imp.matches.empty()) {
    ImGui::TextDisabled("The rig uses no MIDI ports");
  } else if (ImGui::BeginTable("##ports", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
                               ImVec2(ImGui::GetFontSize() * 40, h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("");
    ImGui::TableSetupColumn("In the file", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 17);
    ImGui::TableSetupColumn("Here", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    int row = 0;
    for (auto& m : imp.matches) {
      ImGui::PushID(row++);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%s", m.direction == midi::Direction::In ? "in" : "out");
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(m.from.label().c_str());
      if (const auto named = t.rig.portName(m.direction, m.from); !named.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", named.c_str());
      }
      if (ImGui::IsItemHovered() && !m.device.empty()) ImGui::SetTooltip("On the device %s", m.device.c_str());
      ImGui::TableNextColumn();
      const auto& live = m.direction == midi::Direction::In ? midi_.midiInputs() : midi_.midiOutputs();
      const std::string shown = m.to ? m.to->label() : "Not mapped";
      ImGui::SetNextItemWidth(-FLT_MIN);
      if (ImGui::BeginCombo("##to", shown.c_str())) {
        imp.listOpen = true;
        if (ImGui::Selectable("Not mapped", !m.to)) {
          m.to.reset();
          m.how = midi::PortMatch::How::None;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Kept under the file's name: it plays if a port of that name appears");
        for (const auto& p : live) {
          if (ImGui::Selectable(p.ref.label().c_str(), m.to && *m.to == p.ref)) {
            m.to = p.ref;
            m.how = p.ref.name == m.from.name ? midi::PortMatch::How::Same : midi::PortMatch::How::Similar;
          }
          if (!p.device.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("On the device %s", p.device.c_str());
        }
        ImGui::EndCombo();
      }
      if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("##to"))
        ImGui::SetTooltip("%s", m.how == midi::PortMatch::How::Same      ? "The same port"
                                : m.how == midi::PortMatch::How::Similar ? "Matched by a similar name, or the same place on its device: check it"
                                                                         : "No port like it here: choose one, or leave it not mapped");
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  const auto unmapped = std::ranges::count_if(imp.matches, [](const midi::PortMatch& m) { return !m.to; });
  if (unmapped) ImGui::TextDisabled("%zu not mapped: kept under the file's names", static_cast<std::size_t>(unmapped));
}

// The file's audio interface settings: a checkbox for each connected here, with what it would
// change. Returns the ones checked, with their plans.
std::vector<std::pair<std::size_t, ImportPlan>> RigTransferPage::drawRigDevices(RigImport& imp) {
  std::vector<std::pair<std::size_t, ImportPlan>> writes;
  if (imp.devices.empty()) return writes;
  ImGui::Dummy(ImVec2(0, 4));
  caption("AUDIO INTERFACES");
  int i = 0;
  for (auto& d : imp.devices) {
    ImGui::PushID(i++);
    const auto& from = d.settings.device;
    if (const auto at = connectedDevice(devices_, from); !at) {
      bool off = false;
      ImGui::BeginDisabled();
      ImGui::Checkbox(std::format("{}: not connected, left out", from.name.empty() ? "a device" : from.name).c_str(), &off);
      ImGui::EndDisabled();
    } else {
      const auto& model = *devices_[*at].session->model();
      auto plan = planImport(model, d.settings);
      const bool none = plan.changes.empty();
      const std::string label = none ? std::format("{}: already has these settings", model.info.name)
                                     : std::format("{}: {} settings to write ({} the same)", model.info.name,
                                                   plan.changes.size(), plan.same);
      ImGui::BeginDisabled(none);
      ImGui::Checkbox(label.c_str(), &d.write);
      ImGui::EndDisabled();
      if (ImGui::IsItemHovered() && !none)
        ImGui::SetTooltip("%s", briefList(plan.changes, 16, [&](const SettingChange& c) {
                                  return std::format("{}: {} -> {}", settingName(model, c.id), c.from.empty() ? "none" : c.from,
                                                     c.to.empty() ? "none" : c.to);
                                }).c_str());
      if (d.write && !none) writes.emplace_back(*at, std::move(plan));
    }
    ImGui::PopID();
  }
  return writes;
}

void RigTransferPage::finishRigImport(const RigImport& imp, const std::vector<std::pair<std::size_t, ImportPlan>>& writes) {
  midi::Rig rig = imp.transfer.rig;
  midi::applyPortMatches(rig, imp.matches);
  if (auto r = midi_.importRig(std::move(rig), imp.transfer.files); !r) {
    status_ = std::format("Rig not imported: {}", r.error());
    return;
  }
  status_ = std::format("Rig imported from {}", imp.file);
  for (const auto& [at, plan] : writes) {
    auto& session = *devices_[at].session;
    const auto w = writeImport(session, plan);
    status_ += std::format("; {} of {} settings written to the {}{}", w.done, plan.changes.size(), session.model()->info.name,
                           w.failed.empty() ? "" : std::format(" ({})", w.failed));
  }
}

}  // namespace tormix::desktop
