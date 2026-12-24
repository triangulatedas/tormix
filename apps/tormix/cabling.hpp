#pragma once
// Settings > Devices, "CABLED TOGETHER": the devices and other gear with the cables between them.

#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "app_page.hpp"

namespace tormix::desktop {

struct RigBox;  // cabling.cpp
struct RigNameRow;

class Cabling : AppPage {
 public:
  explicit Cabling(PageShare share) : AppPage(std::move(share)) {}
  void draw();
  bool unfoldRigSections = false;  // screenshots: every section of the picture open

 private:
  std::vector<RigBox> rigBoxes(const std::vector<std::size_t>& sessions);
  float layOutRig(std::vector<RigBox>& boxes, ImVec2 origin);  // its height
  void drawRigBox(const RigBox& b);
  void drawRigNames(const RigBox& b);
  void renameInRig(std::size_t device, const RigNameRow& row, const std::string& typed);
  void drawCables(std::vector<RigBox>& boxes);
  void drawGearMenu();
  void drawCableMenu();
  void drawAddGear();  // "+ Other gear..."
  std::array<char, 48> gearName_{};
  int gearOutput_ = 0, gearCount_ = 8;
  std::string gearEditing_;
  std::optional<std::pair<std::string, std::string>> cableDrag_;  // a cable being drawn: backend, output prefix
  std::size_t cableEditing_ = 0;                                  // the cable whose menu is open
  std::set<std::string> openRigSections_;                         // "backend/Inputs" ... folded out in the picture
  std::map<std::string, std::array<char, 48>> rigNameBufs_;       // their name fields, by "backend/port"
};

}  // namespace tormix::desktop
