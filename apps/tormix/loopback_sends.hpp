#pragma once
// The recorder's USB tracks of other apps: each is sent to a free loopback of its interface
// (pre-fader, 0 dB), which is recorded like an input. Sends Tormix turned on that no track
// needs any more are turned off again.

#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/mixer/session.hpp"
#include "recorder_audio.hpp"
#include "recorder_view.hpp"

namespace tormix::desktop {

class DeviceSet;

class LoopbackSends {
 public:
  using Sends = std::set<std::pair<std::string, std::string>>;  // {device id, send param}
  using SetParam = std::function<bool(MixerSession&, std::string_view, ParamValue)>;
  // Once a frame: the sends for `tracks` (the recorder's, as the surfaces see them), except the
  // USB pair the software instruments play on (`instrumentsPair`: its first output, 0-based).
  // By track id: the loopback input each records from, or why there is none.
  std::map<std::string, RecorderAudio::Stream::Loopback> connect(const std::vector<RecorderView::SurfaceTrack>& tracks,
                                                                 int instrumentsPair, DeviceSet& devices, const SetParam& setParam);

  // Those Tormix turned on: kept in the layout, as the interface keeps its sends when Tormix quits.
  [[nodiscard]] const Sends& sent() const { return sent_; }
  void remember(Sends sent) { sent_ = std::move(sent); }

 private:
  Sends sent_;
};

}  // namespace tormix::desktop
