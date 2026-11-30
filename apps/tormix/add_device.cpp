#include "add_device.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <set>

#include <SDL3/SDL_dialog.h>
#include <imgui.h>


namespace tormix::desktop {

namespace {

constexpr std::array<SDL_DialogFileFilter, 2> kFilter{
    {{"Sound lists (Cubase scripts, Cakewalk .ins, MIDNAM, CSV)", "txt;ins;midnam;csv"}, {"All files", "*"}}};

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

}  // namespace

void AddDeviceWindow::load(const std::filesystem::path& file) {
  auto all = midi::soundfiles::readFile(file);
  profile_.reset();
  found_.clear();
  error_.clear();
  if (!all) {
    error_ = all.error();
    return;
  }
  found_ = std::move(*all);
  show(0);
}

void AddDeviceWindow::show(int index) {
  which_ = std::clamp(index, 0, static_cast<int>(found_.size()) - 1);
  profile_ = found_[static_cast<std::size_t>(which_)];
  name_.fill('\0');
  std::copy_n(profile_->name.begin(), std::min(profile_->name.size(), name_.size() - 1), name_.begin());
}

std::optional<AddDeviceWindow::Result> AddDeviceWindow::draw(bool* open, const std::vector<std::string>& ports) {
  {
    std::lock_guard lock(dialogMutex_);
    if (pendingOpen_) {
      const auto path = *std::exchange(pendingOpen_, std::nullopt);
      chosen_ = std::filesystem::path(path).filename().string();
      load(path);
    }
  }
  ImGui::SetNextWindowSize(ImVec2(760, 520), ImGuiCond_Appearing);
  if (!ImGui::Begin("Add a device", open, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return std::nullopt;
  }
  if (!libraryRead_) {
    library_ = midi::soundfiles::cubaseLibrary();
    libraryRead_ = true;
  }
  std::optional<Result> result;
  const float listW = 300.0f;
  // Cubase's sound lists belong to Cubase: offered only when it is installed here, read from
  // its own folders (Tormix ships none of them).
  const bool cubase = !library_.empty();

  // Left: where the sound list comes from.
  ImGui::BeginChild("##from", ImVec2(listW, 0));
  if (cubase) {
    ImGui::TextUnformatted("Cubase's sound lists");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##search", "Search maker or device", search_.data(), search_.size());
    ImGui::BeginChild("##library", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 2.2f), ImGuiChildFlags_Borders);
    const auto want = lower(search_.data());
    std::string maker;
    for (const auto& s : library_) {
      const auto label = s.maker.empty() || lower(s.device).starts_with(lower(s.maker)) ? s.device : s.maker + " " + s.device;
      if (!want.empty() && !lower(label).contains(want)) continue;
      if (s.maker != maker) {
        maker = s.maker;
        ImGui::TextDisabled("%s", maker.empty() ? "Other" : maker.c_str());
      }
      ImGui::PushID(s.file.string().c_str());
      if (ImGui::Selectable(label.c_str(), chosen_ == s.file.string())) {
        chosen_ = s.file.string();
        load(s.file);
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", s.app.c_str(), s.file.filename().string().c_str());
      ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::TextDisabled("Or a file of your own:");
  } else {
    ImGui::TextUnformatted("A sound list file");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Cakewalk instrument definitions (.ins), MIDNAM (.midnam: Pro Tools, Digital Performer, "
                        "Ardour), a Cubase patch name script (.txt), or a CSV file with a header line, e.g.");
    ImGui::TextUnformatted("program,name,bank msb,bank lsb,group");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
  }
  if (ImGui::Button("Open a file...", ImVec2(-FLT_MIN, 0)))
    SDL_ShowOpenFileDialog(
        [](void* self, const char* const* files, int) {
          if (!files || !files[0]) return;
          auto* w = static_cast<AddDeviceWindow*>(self);
          std::lock_guard lock(w->dialogMutex_);
          w->pendingOpen_ = files[0];
        },
        this, nullptr, kFilter.data(), static_cast<int>(kFilter.size()), nullptr, false);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Cakewalk instrument definitions (.ins), MIDNAM (.midnam), a Cubase patch name script (.txt),\n"
                      "or a CSV with a header line: bank msb, bank lsb, program, name, group");
  ImGui::EndChild();
  ImGui::SameLine();

  // Right: what it holds, and where it goes.
  ImGui::BeginChild("##preview", ImVec2(0, 0));
  if (!error_.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(std::format("Can't read it: {}", error_).c_str());
    ImGui::PopTextWrapPos();
  } else if (!profile_) {
    ImGui::PushTextWrapPos(0.0f);
    if (cubase)
      ImGui::TextDisabled("Pick a device on the left to see its sounds. Your Cubase comes with lists for about 150 "
                          "synths, sound modules and effects; your own Cubase scripts are there too.");
    else
      ImGui::TextDisabled("Open a file on the left to see its sounds.");
    ImGui::PopTextWrapPos();
  } else {
    // A file with several instruments (.ins, MIDNAM): which one.
    if (found_.size() > 1) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted("In file");
      ImGui::SameLine(70);
      ImGui::SetNextItemWidth(-FLT_MIN);
      if (ImGui::BeginCombo("##which", found_[static_cast<std::size_t>(which_)].name.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < static_cast<int>(found_.size()); ++i)
          if (ImGui::Selectable(std::format("{}##{}", found_[static_cast<std::size_t>(i)].name, i).c_str(), i == which_)) show(i);
        ImGui::EndCombo();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("This file holds %zu instruments", found_.size());
    }
    auto& p = *profile_;
    std::set<std::string> groups;
    for (const auto& x : p.patches) groups.insert(x.group);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Name");
    ImGui::SameLine(70);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##name", name_.data(), name_.size());
    ImGui::TextDisabled("%zu sounds in %zu groups%s", p.patches.size(), groups.size(),
                        p.drumNotes.empty() ? "" : std::format(", {} drum key names", p.drumNotes.size()).c_str());
    // The first sounds, as a taste.
    ImGui::BeginChild("##sounds", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 3.4f), ImGuiChildFlags_Borders);
    std::string group = "\x01";
    for (std::size_t i = 0; i < p.patches.size() && i < 200; ++i) {
      const auto& x = p.patches[i];
      if (x.group != group) {
        group = x.group;
        if (!group.empty()) ImGui::TextDisabled("%s", group.c_str());
      }
      ImGui::Text("   %s", x.name.c_str());
    }
    if (p.patches.size() > 200) ImGui::TextDisabled("   ... and %zu more", p.patches.size() - 200);
    ImGui::EndChild();
    // The port the device is on: its tracks get this list.
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("On port");
    ImGui::SameLine(70);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (port_ >= static_cast<int>(ports.size())) port_ = -1;
    if (ImGui::BeginCombo("##port", port_ < 0 ? "Not connected yet" : ports[static_cast<std::size_t>(port_)].c_str())) {
      if (ImGui::Selectable("Not connected yet", port_ < 0)) port_ = -1;
      for (std::size_t i = 0; i < ports.size(); ++i)
        if (ImGui::Selectable(ports[i].c_str(), port_ == static_cast<int>(i))) port_ = static_cast<int>(i);
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Tracks to this port get the list by default");
    ImGui::BeginDisabled(std::string_view(name_.data()).empty());
    if (ImGui::Button("Add", ImVec2(120, 0))) {
      Result r{p, port_ < 0 ? std::string{} : ports[static_cast<std::size_t>(port_)]};
      r.profile.name = name_.data();
      if (r.profile.name != p.name) r.profile.id = midi::soundfiles::profileId("", r.profile.name);
      result = std::move(r);
      profile_.reset();
      chosen_.clear();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Saved in Tormix's sound lists; pick it as a track's instrument.");
  }
  ImGui::EndChild();
  ImGui::End();
  return result;
}

}  // namespace tormix::desktop
