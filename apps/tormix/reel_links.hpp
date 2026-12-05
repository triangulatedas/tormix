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
  };
  ReelLinks(MidiView& midi, DeviceSet& devices, surface::LayoutStore& layouts, Hooks hooks)
      : midi_(midi), devices_(devices), layouts_(layouts), hooks_(std::move(hooks)) {}

  // A reel keeps its tracks' sounds as they were when it was last saved (a song: two sounds
  // are two tracks): noted when recording starts, when the reel is saved (switching reels,
  // quitting) and when the rig is saved while it is open (a sound or program changed). Not
  // while the question about a reel just opened is still open.
  void store(const std::filesystem::path& reelDir);
  void saved(const std::filesystem::path& reelDir);  // the recorder saved it (also before another opens)
  void opened(const std::filesystem::path& reelDir);  // loads its performance; compares in draw()
  // Each frame: notes rig saves in the open reel; once a reel's performance and its scene have
  // loaded, compares, and asks when they differ.
  void draw();

 private:
  [[nodiscard]] std::vector<std::string> changes(const std::filesystem::path& reelDir, const midi::RecordedWith& w);
  // The software instruments whose sound now differs from the reel's copy (saved and compared).
  [[nodiscard]] std::set<std::string> changedSounds(const std::filesystem::path& reelDir, const midi::RecordedWith& w);
  void applyRecorded(const std::filesystem::path& reelDir, const midi::RecordedWith& w);

  MidiView& midi_;
  DeviceSet& devices_;
  surface::LayoutStore& layouts_;
  Hooks hooks_;
  struct Opened {
    std::filesystem::path dir;
    midi::RecordedWith with;
    double checkAt = 0;  // ImGui time: compare then (the performance and its scene have loaded)
    std::vector<std::string> changes;
    bool ask = false;
  };
  std::optional<Opened> opened_;
  std::uint32_t rigSaves_ = 0;  // the MIDI view's rig saves, as last seen
};

}  // namespace tormix::desktop
