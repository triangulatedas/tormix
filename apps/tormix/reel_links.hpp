#pragma once
// Links (docs/SCENES_PLAN.md): a reel notes what it is recorded with (the performance, its
// tracks, the software instruments' sounds, the mixer's scene and mix); opening it loads the
// performance and, when something changed since, asks: as recorded, or as now.

#include <filesystem>
#include <functional>
#include <optional>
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
  };
  ReelLinks(MidiView& midi, DeviceSet& devices, surface::LayoutStore& layouts, Hooks hooks)
      : midi_(midi), devices_(devices), layouts_(layouts), hooks_(std::move(hooks)) {}

  void recordingStarted(const std::filesystem::path& reelDir);  // notes what it is recorded with
  void opened(const std::filesystem::path& reelDir);            // loads its performance; compares in draw()
  // Each frame: once the performance and its scene have loaded, compares, and asks when they differ.
  void draw();

 private:
  [[nodiscard]] std::vector<std::string> changes(const midi::RecordedWith& w);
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
};

}  // namespace tormix::desktop
