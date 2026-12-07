#pragma once
// Links (docs/SCENES.md, "Reels"): a reel notes what it is recorded with (the performance, its
// tracks, the software instruments' sounds, the mixer's scene and mix); opening it loads the
// performance and, when something changed since, asks: as recorded, or as now.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/midi/rig_file.hpp"
#include "tormix/mixer/session.hpp"
#include "tormix/surface/layout.hpp"

namespace tormix::desktop {

class DeviceSet;
class MidiView;

class ReelLinks {
 public:
  struct Hooks {
    std::function<void(std::string)> status;  // a line for the status bar
    // A parameter change on a device (the mix as recorded).
    std::function<bool(MixerSession&, std::string_view, ParamValue)> setParam;
    // The reel open in the recorder (its folder; empty: none).
    std::function<std::filesystem::path()> currentReel;
    // That reel's MIDI tracks holding a recording: id and name.
    std::function<std::vector<std::pair<std::string, std::string>>()> recordedTracks;
  };
  ReelLinks(MidiView& midi, DeviceSet& devices, surface::LayoutStore& layouts, Hooks hooks)
      : midi_(midi), devices_(devices), layouts_(layouts), hooks_(std::move(hooks)) {}

  // A reel keeps its tracks' sounds as they were when it was last saved (a song: two sounds
  // are two tracks): noted when recording starts, when the reel is saved (switching reels,
  // quitting) and when the rig is saved while it is open (a sound or program changed). Not
  // while the question about a reel just opened is still open.
  void store(const std::filesystem::path& reelDir);
  void saved(const std::filesystem::path& reelDir);  // the recorder saved it (also before another opens)
  // Loads its performance; then (in draw()) adds the tracks it was recorded with that the rig
  // doesn't have, recalls its mixer scene, compares, and asks when something else differs.
  void opened(const std::filesystem::path& reelDir);
  // Each frame: notes rig saves in the open reel, and takes an opened reel through those steps.
  void draw();

 private:
  [[nodiscard]] std::vector<std::string> changes(const std::filesystem::path& reelDir, const midi::RecordedWith& w);
  // The software instruments whose sound now differs from the reel's copy (saved and compared).
  [[nodiscard]] std::set<std::string> changedSounds(const std::filesystem::path& reelDir, const midi::RecordedWith& w);
  void applyRecorded(const std::filesystem::path& reelDir, const midi::RecordedWith& w);
  // The reel's tracks the rig doesn't have now, added.
  void restoreTracks(const midi::RecordedWith& w);
  // Its scene recalled; true when it was (its values take a moment to arrive).
  bool restoreScene(const midi::RecordedWith& w);

  MidiView& midi_;
  DeviceSet& devices_;
  surface::LayoutStore& layouts_;
  Hooks hooks_;
  struct Opened {
    std::filesystem::path dir;
    midi::RecordedWith with;
    bool links = false;  // it has a recorded.json (older reels: only their tracks come back)
    double checkAt = 0;  // ImGui time of the next step (the performance, then the scene, have loaded)
    double openedAt = 0;  // ImGui time it opened (at start the mixer may still be connecting)
    bool tracksBack = false;  // its tracks added (right after its performance loaded)
    bool restored = false;    // its scene recalled
    std::vector<std::string> changes;
    bool ask = false;
  };
  std::optional<Opened> opened_;
  std::uint32_t rigSaves_ = 0;  // the MIDI view's rig saves, as last seen
};

}  // namespace tormix::desktop
