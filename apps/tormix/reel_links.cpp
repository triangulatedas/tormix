#include "reel_links.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <system_error>

#include <imgui.h>

#include "device_set.hpp"
#include "tormix/platform/files.hpp"
#include "midi_view.hpp"

namespace tormix::desktop {

void ReelLinks::saved(const std::filesystem::path& reelDir) {
  // A reel whose question is still open keeps what it has: it is what the question is about.
  if (opened_ && opened_->dir == reelDir) return;
  std::error_code ec;
  if (!reelDir.empty() && std::filesystem::is_directory(reelDir, ec)) store(reelDir);
}

void ReelLinks::store(const std::filesystem::path& reelDir) {
  if (reelDir.empty()) return;
  midi::RecordedWith w;
  const auto& rig = midi_.rig();
  if (rig.currentPerformance >= 0 && rig.currentPerformance < static_cast<int>(rig.performances.size()))
    w.performance = rig.performances[static_cast<std::size_t>(rig.currentPerformance)].name;
  w.tracks = rig.tracks;
  if (auto* s = devices_.sceneSession()) {
    const auto& m = *s->model();
    w.scene = layouts_.forDevice(m.info.id).activeScene;
    w.mixDevice = m.info.id;
    for (const auto& [id, p] : m.params)
      if (id.starts_with("mix."))
        if (const auto v = s->getFloat(id)) w.mix[id] = *v;
  }
  // The software instruments' sounds, as they are now (only those a track plays).
  std::error_code ec;
  std::filesystem::create_directories(reelDir / midi::kRecordedSounds, ec);
  for (const auto& si : rig.instruments) {
    if (std::ranges::none_of(rig.tracks, [&](const midi::Track& t) { return !t.out.isPort() && t.out.instrument == si.id; })) continue;
    const std::string file = std::format("{}/{}.vstpreset", midi::kRecordedSounds, si.id);
    if (midi_.saveInstrumentSound(si.id, reelDir / file)) w.sounds[si.id] = file;
  }
  // The tracks' stored slot sounds: the rig tidies away the ones it no longer uses, the reel
  // keeps its own copy (As recorded puts them back).
  for (const auto& t : w.tracks)
    for (const auto& slot : t.slots)
      if (slot.stored && !slot.state.empty()) {
        const auto from = midi_.settingsDir() / slot.state;
        const auto to = reelDir / midi::kRecordedSounds / std::filesystem::path(slot.state).filename();
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::skip_existing, ec);
      }
  if (auto r = midi::saveRecordedWith(w, reelDir); !r) hooks_.status(r.error());
}

void ReelLinks::opened(const std::filesystem::path& reelDir) {
  opened_.reset();
  auto w = midi::loadRecordedWith(reelDir);
  if (!w) return;  // recorded before there were links
  Opened l{.dir = reelDir, .with = std::move(*w)};
  const bool found = !l.with.performance.empty() && midi_.recallByName(l.with.performance);
  l.checkAt = ImGui::GetTime() + (found ? 1.5 : 0.2);  // its scene answers first
  opened_ = std::move(l);
}

std::set<std::string> ReelLinks::changedSounds(const std::filesystem::path& reelDir, const midi::RecordedWith& w) {
  std::set<std::string> out;
  std::error_code ec;
  const auto now = std::filesystem::temp_directory_path(ec) / "tormix-sound-now.vstpreset";
  for (const auto& [id, file] : w.sounds) {
    if (!midi_.instrumentLoaded(id)) continue;
    const auto then = platform::readFile(reelDir / file);
    if (!then || !midi_.saveInstrumentSound(id, now)) continue;
    const auto cur = platform::readFile(now);
    if (cur && *cur != *then) out.insert(id);
  }
  std::filesystem::remove(now, ec);
  return out;
}

std::vector<std::string> ReelLinks::changes(const std::filesystem::path& reelDir, const midi::RecordedWith& w) {
  std::vector<std::string> out;
  const auto& rig = midi_.rig();
  const auto sounds = changedSounds(reelDir, w);
  const bool exists = std::ranges::contains(rig.performances, w.performance, &midi::Performance::name);
  if (!w.performance.empty() && !exists) out.push_back(std::format("Performance \"{}\" no longer exists", w.performance));
  for (const auto& t : w.tracks) {
    const auto it = std::ranges::find(rig.tracks, t.id, &midi::Track::id);
    if (it == rig.tracks.end()) {
      out.push_back(std::format("{}: not in the rig now", t.name));
      continue;
    }
    std::vector<std::string> what;
    if (it->program != t.program || it->bankMsb != t.bankMsb || it->bankLsb != t.bankLsb || it->scene != t.scene ||
        (!it->out.isPort() && sounds.contains(it->out.instrument)))
      what.emplace_back("sound");
    if (it->volume != t.volume) what.emplace_back("volume");
    if (it->pan != t.pan) what.emplace_back("pan");
    if (it->transpose != t.transpose) what.emplace_back("transpose");
    if (it->out != t.out || it->outChannel != t.outChannel) what.emplace_back("output");
    if (it->lowNote != t.lowNote || it->highNote != t.highNote) what.emplace_back("key range");
    if (!what.empty()) {
      std::string list;
      for (const auto& x : what) list += (list.empty() ? "" : ", ") + x;
      out.push_back(std::format("{}: {}", t.name, list));
    }
  }
  for (const auto& t : rig.tracks)
    if (!std::ranges::contains(w.tracks, t.id, &midi::Track::id)) out.push_back(std::format("{}: added since", t.name));
  if (auto* s = devices_.sessionOf(w.mixDevice)) {
    const auto& now = layouts_.forDevice(w.mixDevice).activeScene;
    if (now != w.scene)
      out.push_back(std::format("Mixer scene: \"{}\" then, \"{}\" now", w.scene.empty() ? "none" : w.scene, now.empty() ? "none" : now));
    int differ = 0;
    for (const auto& [id, v] : w.mix)
      if (const auto cur = s->getFloat(id); cur && std::abs(*cur - v) > 0.005f) ++differ;
    if (differ > 0) out.push_back(std::format("Mixer: {} setting{} (levels, pans, mutes, sends) differ", differ, differ == 1 ? "" : "s"));
  }
  return out;
}

void ReelLinks::applyRecorded(const std::filesystem::path& reelDir, const midi::RecordedWith& w) {
  // Slot sounds the rig has tidied away since: back from the reel's copy.
  std::error_code ec;
  for (const auto& t : w.tracks)
    for (const auto& slot : t.slots)
      if (slot.stored && !slot.state.empty()) {
        const auto to = midi_.settingsDir() / slot.state;
        const auto from = reelDir / midi::kRecordedSounds / std::filesystem::path(slot.state).filename();
        if (!std::filesystem::exists(to, ec) && std::filesystem::exists(from, ec)) {
          std::filesystem::create_directories(to.parent_path(), ec);
          std::filesystem::copy_file(from, to, ec);
        }
      }
  midi_.applyTracks(w.tracks);
  std::string problems;
  for (const auto& [id, file] : w.sounds)
    if (midi_.instrumentLoaded(id))
      if (auto r = midi_.loadInstrumentSound(id, reelDir / file); !r) problems += std::format(" {}: {}.", id, r.error());
  if (auto* s = devices_.sessionOf(w.mixDevice))
    for (const auto& [id, v] : w.mix)
      if (const auto cur = s->getFloat(id); cur && std::abs(*cur - v) > 0.005f) hooks_.setParam(*s, id, v);
  hooks_.status(problems.empty() ? std::string("As saved: the tracks, sounds and mix of the reel (the performance shows *)")
                                 : "As saved, but:" + problems);
}

void ReelLinks::draw() {
  // A sound or program changed (the rig saves itself then): the open reel keeps it.
  if (const auto n = midi_.rigSaves(); n != rigSaves_) {
    rigSaves_ = n;
    if (hooks_.currentReel) saved(hooks_.currentReel());
  }
  if (!opened_) return;
  auto& l = *opened_;
  if (!l.ask) {
    if (ImGui::GetTime() < l.checkAt || midi_.recallPending()) return;
    l.changes = changes(l.dir, l.with);
    if (l.changes.empty()) {
      hooks_.status(l.with.performance.empty() ? std::string("Reel: everything as it was saved")
                                               : std::format("Reel: \"{}\", as it was saved", l.with.performance));
      opened_.reset();
      return;
    }
    l.ask = true;
    ImGui::OpenPopup("Saved with the reel");
  }
  if (!ImGui::IsPopupOpen("Saved with the reel")) ImGui::OpenPopup("Saved with the reel");
  if (ImGui::BeginPopupModal("Saved with the reel", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(l.with.performance.empty() ? "Changed since this reel was last saved:"
                                                       : std::format("Changed since this reel was last saved with \"{}\":", l.with.performance).c_str());
    for (const auto& c : l.changes) ImGui::BulletText("%s", c.c_str());
    ImGui::Spacing();
    bool done = false;
    if (ImGui::Button("As saved")) {
      applyRecorded(l.dir, l.with);
      done = true;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The tracks, sounds and mixer as they were when the reel was last saved.\nThe performance shows as changed (*): update it, or load it again to go back.");
    ImGui::SameLine();
    if (ImGui::Button("As now") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      hooks_.status("As now: the tracks, sounds and mix stay as they are (the reel keeps them when it is saved)");
      done = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the rig and the mixer as they are now (the reel keeps them when it is saved)");
    if (done) {
      ImGui::CloseCurrentPopup();
      opened_.reset();
    }
    ImGui::EndPopup();
  }
}

}  // namespace tormix::desktop
