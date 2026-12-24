#pragma once
// "Add a sound list" (Instruments page): a sound list for a device Tormix doesn't know, from a
// file (CSV, Cubase script, Cakewalk .ins, MIDNAM), or, only when Cubase is installed, from Cubase's own library
// of patch name scripts (read from its folders; Tormix ships none of them). Shows what
// it holds, asks which port the device is on, and hands the list back to be saved.

#include <array>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "file_dialog.hpp"
#include "tormix/midi/profiles.hpp"
#include "tormix/midi/sound_files.hpp"

namespace tormix::desktop {

class AddDeviceWindow {
 public:
  struct Result {
    midi::InstrumentProfile profile;
    std::string port;  // the output port's name as the user sees it; empty = none yet
  };
  // `ports`: the output ports' names. Returns a list to add when the user presses Add.
  std::optional<Result> draw(bool* open, const std::vector<std::string>& ports);

 private:
  void load(const std::filesystem::path& file);

  std::vector<midi::soundfiles::Script> library_;
  bool libraryRead_ = false;
  std::array<char, 64> search_{};
  std::string chosen_;  // the library entry or file shown in the preview
  std::vector<midi::InstrumentProfile> found_;  // what the file holds
  int which_ = 0;                                // the one shown
  std::optional<midi::InstrumentProfile> profile_;
  void show(int index);
  std::string error_;
  std::array<char, 64> name_{};
  std::string port_;  // by name (the list follows devices coming and going); empty = none yet

  FileDialog dialog_;  // picked up in draw()
};

}  // namespace tormix::desktop
