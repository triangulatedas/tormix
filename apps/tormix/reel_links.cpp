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
  std::error_code ec;
  if (!reelDir.empty() && std::filesystem::is_directory(reelDir, ec)) store(reelDir);
}

void ReelLinks::store(const std::filesystem::path& reelDir) {
  if (reelDir.empty()) return;
  // A reel whose question is still open keeps what it has: it is what the question is about.
  if (opened_ && opened_->dir == reelDir) return;
  midi::RecordedWith w;
  const auto& rig = midi_.rig();
  if (rig.currentPerformance >= 0 && rig.currentPerformance < static_cast<int>(rig.performances.size()))
    w.performance = rig.performances[static_cast<std::size_t>(rig.currentPerformance)].name;
  w.tracks = rig.tracks;
  // Tracks holding a recording on this reel that the rig no longer has keep their settings
  // here (opening the reel adds them back).
  const auto before = midi::loadRecordedWith(reelDir);
  if (hooks_.currentReel && hooks_.recordedTracks && hooks_.currentReel() == reelDir)
    if (before)
      for (const auto& [id, name] : hooks_.recordedTracks())
        if (!rig.track(id))
          if (const auto it = std::ranges::find(before->tracks, id, &midi::Track::id); it != before->tracks.end()) w.tracks.push_back(*it);
  if (auto* s = devices_.sceneSession()) {
    const auto& m = *s->model();
    w.scene = layouts_.forDevice(m.info.id).activeScene;
    w.mixDevice = m.info.id;
    for (const auto& [id, p] : m.params)
      if (id.starts_with("mix."))
        if (const auto v = s->getFloat(id)) w.mix[id] = *v;
  } else if (before) {  // no mixer to read now: what the reel has stays
    w.scene = before->scene;
    w.mixDevice = before->mixDevice;
    w.mix = before->mix;
  }
  // The software instruments' sounds, as they are now (only those a track plays).
  std::error_code ec;
  std::filesystem::create_directories(reelDir / midi::kRecordedSounds, ec);
  std::set<std::string> played;
  for (const auto& t : w.tracks)
    if (!t.out.isPort() && !t.out.instrument.empty()) played.insert(t.out.instrument);
  for (const auto& id : played) {
    const std::string file = std::format("{}/{}.vstpreset", midi::kRecordedSounds, id);
    if (midi_.saveInstrumentSound(id, reelDir / file)) w.sounds[id] = file;
    else if (before)  // not loaded now (missing, still loading, paused for a DAW): the sound the reel has stays
      if (const auto it = before->sounds.find(id); it != before->sounds.end()) w.sounds.insert(*it);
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
  Opened l{.dir = reelDir, .openedAt = ImGui::GetTime()};
  if (auto w = midi::loadRecordedWith(reelDir)) l.with = std::move(*w), l.links = true;
  const bool found = !l.with.performance.empty() && midi_.recallByName(l.with.performance);
  l.checkAt = ImGui::GetTime() + (found ? 1.5 : 0.2);  // its scene answers first
  opened_ = std::move(l);
}

void ReelLinks::restoreTracks(const midi::RecordedWith& w) {
  // Its tracks: as recorded when the reel knows them, else a new track by that id and name,
  // with no output yet (the user sets it up). Never another track's recording on a track.
  const auto& rig = midi_.rig();
  std::vector<midi::Track> add;
  std::string bare;
  auto missing = [&](const std::string& id) { return !rig.track(id) && !std::ranges::contains(add, id, &midi::Track::id); };
  const auto recorded = hooks_.recordedTracks ? hooks_.recordedTracks() : std::vector<std::pair<std::string, std::string>>{};
  for (const auto& t : w.tracks)
    if (missing(t.id)) add.push_back(t);
  for (const auto& [id, name] : recorded)
    if (missing(id)) {
      midi::Track t;
      t.id = id;
      t.name = name;
      t.volume = t.pan = -1;  // don't touch a module's levels until asked
      add.push_back(std::move(t));
      bare += (bare.empty() ? "" : ", ") + name;
    }
  if (!add.empty()) {
    std::string names;
    for (const auto& t : add) names += (names.empty() ? "" : ", ") + t.name;
    midi_.addTracks(std::move(add));
    hooks_.status(bare.empty()     ? std::format("Reel: added its tracks {}", names)
                  : bare == names ? std::format("Reel: added its tracks {} (no output yet: set it up in MIDI)", names)
                                  : std::format("Reel: added its tracks {} ({}: no output yet, set it up in MIDI)", names, bare));
  }
}

bool ReelLinks::restoreScene(const midi::RecordedWith& w) {
  // Its mixer scene, when the mixer has it and another is loaded now.
  if (w.scene.empty() || !devices_.sessionOf(w.mixDevice) || layouts_.forDevice(w.mixDevice).activeScene == w.scene) return false;
  const auto scenes = midi_.mixerScenes.names ? midi_.mixerScenes.names() : std::vector<std::string>{};
  if (!std::ranges::contains(scenes, w.scene) || !midi_.mixerScenes.recall) return false;
  midi_.mixerScenes.recall(w.scene);
  return true;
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
  // Added since (As saved takes them away), except a track holding a recording on this reel.
  const auto recorded = hooks_.recordedTracks ? hooks_.recordedTracks() : std::vector<std::pair<std::string, std::string>>{};
  for (const auto& t : rig.tracks)
    if (!std::ranges::contains(w.tracks, t.id, &midi::Track::id) &&
        std::ranges::none_of(recorded, [&](const auto& r) { return r.first == t.id; }))
      out.push_back(std::format("{}: in the rig now, not on the reel", t.name));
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
  // The tracks as saved; a track holding a recording on this reel stays whichever way (as it
  // is now when the reel's copy doesn't have it).
  auto tracks = w.tracks;
  if (hooks_.recordedTracks)
    for (const auto& [id, name] : hooks_.recordedTracks())
      if (!std::ranges::contains(tracks, id, &midi::Track::id))
        if (const auto* t = midi_.rig().track(id)) tracks.push_back(*t);
  midi_.applyTracks(std::move(tracks));
  std::string problems;
  for (const auto& [id, file] : w.sounds)
    if (midi_.instrumentLoaded(id))
      if (auto r = midi_.loadInstrumentSound(id, reelDir / file); !r) problems += std::format(" {}: {}.", id, r.error());
  if (auto* s = devices_.sessionOf(w.mixDevice))
    for (const auto& [id, v] : w.mix)
      if (const auto cur = s->getFloat(id); cur && std::abs(*cur - v) > 0.005f) hooks_.setParam(*s, id, v);
  hooks_.status(problems.empty() ? std::string("As saved: the tracks' settings, sounds and mix of the reel (the performance shows *)")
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
    if (!l.tracksBack) {  // its tracks first: they don't wait for the mixer
      l.tracksBack = true;
      restoreTracks(l.with);
    }
    if (!l.restored) {
      // Its mixer still connecting (Tormix just started): its scene list first, for up to 10 s.
      const bool mixerUp = devices_.sessionOf(l.with.mixDevice) && midi_.mixerScenes.names && !midi_.mixerScenes.names().empty();
      if (!l.with.scene.empty() && !mixerUp && ImGui::GetTime() - l.openedAt < 10.0) {
        l.checkAt = ImGui::GetTime() + 0.5;
        return;
      }
      l.restored = true;
      const bool scene = restoreScene(l.with);
      if (!l.links) {  // an older reel: its tracks are back, nothing to compare with
        opened_.reset();
        return;
      }
      if (scene) {
        l.checkAt = ImGui::GetTime() + 1.5;  // the scene's values arrive first
        return;
      }
    }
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
    ImGui::TextDisabled("The reel's tracks and recordings are here either way; this is about their settings.");
    ImGui::Spacing();
    bool done = false;
    if (ImGui::Button("As saved")) {
      applyRecorded(l.dir, l.with);
      done = true;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The tracks' settings, the sounds and the mixer as they were when the reel was last saved.\nThe performance shows as changed (*): update it, or load it again to go back.");
    ImGui::SameLine();
    if (ImGui::Button("As now") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      hooks_.status("As now: the tracks' settings, sounds and mix stay as they are (the reel keeps them when it is saved)");
      done = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the tracks' settings, the sounds and the mixer as they are now\n(the reel keeps them when it is saved)");
    if (done) {
      ImGui::CloseCurrentPopup();
      opened_.reset();
    }
    ImGui::EndPopup();
  }
}

}  // namespace tormix::desktop
