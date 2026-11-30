#pragma once
// SysEx utility (Tools > SysEx): get data from a MIDI device and send data to it.
//   Pick a device (its MIDI in and out, by name). "Who is it?" asks it (Identity Request).
//   Get: while the window is open, everything the device sends as SysEx is kept; save it
//   as a .syx file. Send: a .syx file, or what was received, to the device, paced so slow
//   devices keep up. Details: the messages, a request typed in hex, the pace.
// The groundwork for sound import: get a device's data in, keep it, send it back.

#include <array>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "tormix/midi/engine.hpp"
#include "tormix/midi/profiles.hpp"

namespace tormix::desktop {

class SysexTool {
 public:
  // The name a user sees for a port (their own name for it, else the system's).
  using PortName = std::function<std::string(midi::Direction, const midi::PortRef&)>;

  // This frame's incoming SysEx (from every input); kept while the window is open.
  void capture(std::span<const midi::Engine::Received> incoming, bool windowOpen);
  // Sends what is due of a list being sent. Every frame, window open or not.
  void pump(midi::Engine& engine);
  // The window; `open` closes it.
  void draw(bool* open, midi::Engine& engine, const PortName& portName);

  // Imports sounds as an instrument (saves it, adds it to the rig); returns what happened.
  // `devicePort`: the port the dump came from (the profile becomes its default), or empty.
  std::function<std::string(midi::InstrumentProfile profile, const std::string& devicePort)> onImport;
  // The instrument profile with this id as it is now (imported or built in), or null: an
  // import builds on it (e.g. one D-05 user bank, keeping the rest).
  std::function<const midi::InstrumentProfile*(std::string_view id)> profileById;

 private:
  // A MIDI device: an input and/or output port with the same name.
  struct Device {
    std::string name;  // as the user sees it
    std::optional<midi::PortRef> in, out;
    bool hardware = false;
  };
  [[nodiscard]] std::vector<Device> devices(const midi::Engine& engine, const PortName& portName) const;
  void openFile(const std::string& path);
  void saveFile(const std::string& path);
  void send(midi::Engine& engine, std::vector<midi::Message> msgs, std::string what);
  void setRequest(const std::string& text);
  void drawDetails(midi::Engine& engine);
  // "Roland U-110: 64 patches  [Import as instrument...]" when a reader knows these messages.
  void drawImport(const char* id, std::span<const midi::Message> msgs, const std::string& devicePort);

  std::string device_;  // the chosen device's port name (PortRef::name)
  std::optional<midi::PortRef> in_, out_;  // its ports, as of the last frame

  std::vector<midi::Message> received_;  // from the device while the window was open
  std::string identity_;                 // its answer to "Who is it?"
  std::vector<midi::Message> file_;      // opened from a .syx file
  std::string fileName_;
  int selected_ = -1;                    // in the details list (received)
  std::array<char, 4096> request_{"F0 7E 7F 06 01 F7"};
  int delayMs_ = 40;
  int importBank_ = -1;  // the bank chosen in the import popup
  float width_ = 640.0f;
  std::string status_;

  // Answers to a device's handshake (Roland WSD/DAT/EOD): sent by pump(), right away.
  std::vector<midi::Message> replies_;
  int handshakeBlocks_ = -1;  // data blocks in a handshake dump going on; -1 = none

  // Sending a list, paced.
  std::vector<midi::Message> queue_;
  std::size_t sent_ = 0;
  double nextAt_ = 0;

  // File dialogs answer on another thread; their result is picked up in draw().
  std::mutex dialogMutex_;
  std::optional<std::string> pendingOpen_, pendingSave_;
};

}  // namespace tormix::desktop
