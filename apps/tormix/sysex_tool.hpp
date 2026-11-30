#pragma once
// SysEx utility (Tools > SysEx), a wizard:
//   1 What: get data from a device, send data to one, or open a .syx file.
//   2 Port: the MIDI port the device is on (its in and out, by name).
//   3 Device: which device it is (known ones: how to start their dump, and the requests
//     Tormix can send to ask for it), or Unlisted.
//   4 Get: ask the device or start a dump on it; what arrives is kept while the window is
//     open; then import it as an instrument and/or save it as a .syx file.
//     Send: choose the file (or what was received), paced so slow devices keep up.
//   Advanced (folded): the messages, a request typed in hex, the pace.
// The groundwork for sound import: get a device's data in, keep it, send it back.

#include <array>
#include <cstdint>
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
  enum class Mode : std::uint8_t { Get, Send, Open };
  void drawSteps(bool busy);
  void drawWhat();
  void drawPort(const std::vector<Device>& list);
  void drawType();
  void drawGet(midi::Engine& engine, const Device& dev);
  void drawSend(midi::Engine& engine, const Device& dev);
  void drawOpen();
  void chooseFile();
  [[nodiscard]] std::string typeName() const;
  void stopAsking(std::string why);
  // "Roland U-110: 64 patches  [Import as instrument...]" when a reader knows these messages.
  void drawImport(const char* id, std::span<const midi::Message> msgs, const std::string& devicePort);

  Mode mode_ = Mode::Get;
  int step_ = 0;         // 0 What, 1 Port (Open: File), 2 Device, 3 Get/Send
  int type_ = -1;        // index into soundimport::deviceTypes(); -1 = unlisted
  std::string device_;   // the chosen device's port name (PortRef::name)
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

  // Asking a device (DeviceType::ask): its requests, one at a time.
  std::vector<midi::Message> asking_;  // requests still to send; empty = not asking
  std::size_t askCount_ = 0;           // how many requests in all
  std::size_t askReceivedAt_ = 0;      // received_.size() when the last request went out
  double askSentAt_ = 0;
  double askQuiet_ = 1.5, askTimeout_ = 5.0;  // from the Ask
  bool askSkip_ = false;
  int askSkipped_ = 0;
  double lastIn_ = 0;                  // when the device last sent something

  // Sending a list, paced.
  std::vector<midi::Message> queue_;
  std::size_t sent_ = 0;
  double nextAt_ = 0;

  // File dialogs answer on another thread; their result is picked up in draw().
  std::mutex dialogMutex_;
  std::optional<std::string> pendingOpen_, pendingSave_;
};

}  // namespace tormix::desktop
