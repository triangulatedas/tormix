#pragma once
// Settings > General: the whole rig in one file, exported and imported (docs/RIG_TRANSFER.md).

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "tormix/midi/rig_transfer.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "app_page.hpp"
#include "app_parts.hpp"
#include "file_dialog.hpp"

namespace tormix::desktop {

class MidiView;

class RigTransferPage : AppPage {
 public:
  // `showPage` opens the settings page this is drawn in.
  RigTransferPage(PageShare share, MidiView& midi, std::function<void()> showPage)
      : AppPage(std::move(share)), midi_(midi), showPage_(std::move(showPage)) {}
  void draw();
  void update();     // every frame, the window hidden too: importRigLater's file
  void takeFiles();  // every frame: the files chosen in its dialogs
  // Opens the file's import window: its ports matched to the ones here.
  void importRig(const std::filesystem::path& file);
  void importRigLater(std::filesystem::path file) { pendingRigImport_ = std::move(file); }  // once MIDI has started

 private:
  FileDialog exportRig_, importRig_;
  struct RigImport {
    std::string file;
    midi::RigTransfer transfer;
    std::vector<midi::PortMatch> matches;  // the user may change where each goes
    bool listOpen = false;                 // the list of ports to choose from, as last drawn
    struct Device {
      DeviceSettings settings;
      bool write = true;
    };
    std::vector<Device> devices;
  };
  std::optional<RigImport> rigImport_;
  bool askRigImport_ = false;
  std::filesystem::path pendingRigImport_;
  void exportRigTo(const std::string& path);
  // The import's ports and audio interfaces (those to write to, by session), and the import done.
  void drawRigPorts(RigImport& imp);
  std::vector<std::pair<std::size_t, ImportPlan>> drawRigDevices(RigImport& imp);
  void finishRigImport(const RigImport& imp, const std::vector<std::pair<std::size_t, ImportPlan>>& writes);
  MidiView& midi_;
  std::function<void()> showPage_;
};

}  // namespace tormix::desktop
