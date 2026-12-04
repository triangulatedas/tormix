#include "cubase_names.hpp"

#include <format>
#include <utility>

#include <imgui.h>

#include "daw_watch.hpp"
#include "tormix/platform/files.hpp"
#include "ui_common.hpp"

namespace tormix::desktop {

CubaseNames::Result CubaseNames::draw() {
  Result r;
  ImGui::Dummy(ImVec2(0, 8));
  caption("PORT LABELS");
  const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  if (ImGui::Button("Import from Cubase...", ImVec2(half, 0))) ImGui::OpenPopup("##cubaseFrom");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Take the names given in Cubase (Studio > MIDI Port Setup, \"Show As\")");
  Toolbar::popupBelowItem();
  drawFrom(r);
  ImGui::SameLine();
  if (ImGui::Button("Export to Cubase...", ImVec2(-FLT_MIN, 0))) ImGui::OpenPopup("##cubaseTo");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Write the names given here into Cubase's MIDI Port Setup");
  Toolbar::popupBelowItem();
  drawTo(r);
  return r;
}

void CubaseNames::drawFrom(Result& r) {
  if (!ImGui::BeginPopup("##cubaseFrom")) return;
  if (ImGui::IsWindowAppearing()) setups_ = midi::findCubaseSetups();
  ImGui::TextUnformatted("Take port names FROM Cubase");
  ImGui::TextDisabled("Tormix's names change; Cubase stays as it is.");
  ImGui::Separator();
  if (setups_.empty()) ImGui::TextDisabled("No Cubase or Nuendo found");
  for (const auto& s : setups_) {
    ImGui::TextDisabled("%s", s.app.c_str());
    for (bool replace : {false, true}) {
      if (!ImGui::MenuItem(std::format("{}##{}{}", replace ? "Replace all names with Cubase's" : "Fill in missing names",
                                       s.app, replace).c_str()))
        continue;
      auto names = midi::loadCubasePortSetup(s.file);
      if (!names) {
        r.status = names.error();
        continue;
      }
      auto before = rig_.portNames;
      const int n = midi::importCubaseNames(rig_, *names, engine_.inputs(), engine_.outputs(), replace);
      r.status = n == 0 ? std::format("{}: no new port names", s.app)
                        : std::format("{}: {} port name{} taken over (From Cubase > Undo puts them back)", s.app, n,
                                      n == 1 ? "" : "s");
      if (n > 0) {
        namesBeforeImport_ = std::move(before);
        r.changed = true;
      }
    }
  }
  if (namesBeforeImport_) {
    ImGui::Separator();
    if (ImGui::MenuItem("Undo the last import")) {
      rig_.portNames = *std::exchange(namesBeforeImport_, std::nullopt);
      r.status = "Port names as they were before the import";
      r.changed = true;
    }
  }
  ImGui::EndPopup();
}

void CubaseNames::drawTo(Result& r) {
  if (!ImGui::BeginPopup("##cubaseTo")) return;
  if (ImGui::IsWindowAppearing()) setups_ = midi::findCubaseSetups();
  ImGui::TextUnformatted("Write port names TO Cubase");
  ImGui::TextDisabled("Cubase's MIDI Port Setup gets the names given here. Only names change;\n"
                      "Cubase must be closed. The old file is kept next to it as a backup.");
  ImGui::Separator();
  if (setups_.empty()) ImGui::TextDisabled("No Cubase or Nuendo found");
  for (const auto& s : setups_) {
    // Not while Cubase runs: it writes the file itself when it quits, which would undo this.
    if (!ImGui::MenuItem(std::format("Write into {}##to{}", s.app, s.app).c_str())) continue;
    const auto daw = findRunningDaw();
    if (daw.starts_with("Cubase") || daw.starts_with("Nuendo")) {
      r.status = std::format("Quit {} first: it saves its port names when it quits", daw);
      continue;
    }
    const auto ex =
        midi::exportCubaseNames(platform::readFile(s.file).value_or(""), rig_, engine_.inputs(), engine_.outputs());
    std::string status;
    if (ex.changed == 0) status = std::format("{} already has these names", s.app);
    else if (auto w = midi::writeCubasePortSetup(s.file, ex.xml); !w) status = w.error();
    else
      status = std::format("{}: {} port name{} written (the old file is kept as \"Port Setup.xml.tormix-backup\")",
                           s.app, ex.changed, ex.changed == 1 ? "" : "s");
    if (!ex.unknown.empty())
      status += std::format("; {} port{} Cubase hasn't seen yet: open Cubase with them connected, then write again",
                            ex.unknown.size(), ex.unknown.size() == 1 ? "" : "s");
    r.status = std::move(status);
  }
  ImGui::EndPopup();
}

}  // namespace tormix::desktop
