#pragma once
// Pictures for controllers with a colour screen (the MPC Studio Mk2): what is playing, drawn
// with the app's font and colours into a bitmap that libmidi turns into SysEx.

#include <string>

#include "tormix/midi/screen.hpp"

namespace tormix::desktop {

struct NowPlaying {
  std::string performance;  // "03 Piano night*", or "" for none
  std::string track;        // the selected track, or "" for none
  std::string sound;        // its sound; ">" in front while browsing (not loaded yet)
  bool hasSounds = true;
  std::string none = "No track";  // the middle line when there is no track
  bool operator==(const NowPlaying&) const = default;
};

// 160 x 80: the performance (small, orange), the track (large, white), its sound (blue;
// orange while browsing). Long names shrink, then end in "...". The mixer view fills the
// same lines with the mix, the selected channel and its level.
midi::screen::Bitmap drawNowPlaying(const NowPlaying& n, int width, int height);

}  // namespace tormix::desktop
