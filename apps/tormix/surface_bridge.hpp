#pragma once
// The control surfaces (Mackie Control units: an X-Touch, a KeyLab ...), one per entry in the
// controller settings, each with its own ports, bank, page and modes: connecting them, sending
// them what they show, and handing on what is pressed or moved on them. They bank together.
// What their strips show and what their actions do is the caller's (App).

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tormix/surface/layout.hpp"
#include "tormix/surface/xtouch.hpp"

namespace tormix::desktop {

class XTouchLink;

class SurfaceBridge {
 public:
  explicit SurfaceBridge(bool midiAllowed);  // false: no MIDI at all, nothing ever opens
  ~SurfaceBridge();
  SurfaceBridge(const SurfaceBridge&) = delete;
  SurfaceBridge& operator=(const SurfaceBridge&) = delete;

  // One surface per setting (a removed one is blanked and let go); ports and models follow the
  // settings. `dawHolds`: a DAW runs and has the devices (settings.releaseForDaw lets go then).
  void sync(const surface::ControllerSettings& settings, bool dawHolds);

  // A frame on every surface: connect, read, answer, bank together.
  struct Frame {
    double now = 0;  // steady seconds
    surface::SurfacePage appPage = surface::SurfacePage::Inputs;
    std::function<void(std::string)> status;  // "X-Touch connected"
    // True: messages are only explained (`explain`), not acted on; Shift and Option still count as held.
    std::function<bool()> explaining;
    std::function<void(const std::string& port, const surface::XTouch& unit, const midi::Message& msg)> explain;
    std::function<void(const surface::SurfaceAction&)> apply;
    std::function<surface::SurfaceSnapshot(const surface::XTouch&)> snapshot;  // what a surface shows now
  };
  void update(const Frame& f);

  // The strips on the connected surfaces at the last update: {first, count} each, of the mixer's
  // inputs and of the tracks.
  [[nodiscard]] const std::vector<std::pair<int, int>>& inputRanges() const { return inputRanges_; }
  [[nodiscard]] const std::vector<std::pair<int, int>>& trackRanges() const { return trackRanges_; }

  [[nodiscard]] bool anyConnected() const;
  [[nodiscard]] bool connected(std::size_t setting) const;  // the surface of the setting at this index
  [[nodiscard]] std::vector<std::string> connectedUnits() const;  // their model ids
  [[nodiscard]] bool usesPort(const std::string& port) const;    // a surface in use opens this port
  [[nodiscard]] std::vector<std::string> portChoices() const;    // the ports a surface can use

 private:
  struct Surface {
    std::unique_ptr<XTouchLink> link;
    surface::XTouch unit;
  };
  bool midiAllowed_;
  std::unique_ptr<XTouchLink> portProbe_;  // never opened: lists the ports a surface can use
  std::vector<std::unique_ptr<Surface>> surfaces_;
  std::vector<std::pair<int, int>> inputRanges_, trackRanges_;
};

}  // namespace tormix::desktop
