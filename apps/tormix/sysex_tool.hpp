#pragma once
// SysEx utility (Tools > SysEx), a wizard:
//   1 What: back up a device, restore a backup to it, read its sound names, update its
//     firmware, or open a .syx file.
//   Back up: port, device (known ones: how to start their dump, or Tormix asks), get it;
//     then "Save backup" (Backups/<device>/<date>.syx next to the rig).
//   Sound names: the same, for the devices Tormix can read; then import them.
//   Restore: port, device; one of its backups (or any .syx file), after a confirmation.
//   Firmware: the update file (known ones say how to start the device's update mode, the
//     port it then shows and the pace), then the update, guarded: confirmed first, sent on
//     a thread of its own at an exact pace (minimizing the window doesn't pause it), and
//     stopping asks first.
//   Advanced (folded): the messages, a request typed in hex, the pace.
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <string>
#include <vector>

#include "file_dialog.hpp"
#include "tormix/midi/backups.hpp"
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
  // Where backups go (a folder per device); empty: no backups.
  std::filesystem::path backupsDir;
  // Whether a firmware update is being sent (the app leaves that device alone meanwhile).
  [[nodiscard]] bool updatingFirmware() const { return sender_ && sender_->running && sender_->firmware; }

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
  // Backup and Sounds both get data from a device; they end differently (keep it, or
  // import its sound names).
  enum class Mode : std::uint8_t { Backup, Sounds, Send, Firmware, Open };
  [[nodiscard]] bool getting() const { return mode_ == Mode::Backup || mode_ == Mode::Sounds; }
  void drawFirmwareFile();
  void drawFirmware(midi::Engine& engine, const std::vector<Device>& list);
  // The name backups are kept under: the device type's, else the port's.
  [[nodiscard]] std::string backupName(const Device& dev) const;
  // Sends a list on a thread of its own, `gapMs` between messages.
  void startSend(midi::Engine& engine, const midi::PortRef& out, std::vector<midi::Message> msgs, int gapMs,
                 std::string what, bool firmware);
  [[nodiscard]] bool sending() const { return sender_ && sender_->running; }
  void drawProgress(const char* stopId);
  void drawJobs();                 // the first page: a tile per job
  void drawHeader(bool busy);      // back, the job's icon and name
  void drawTarget(const std::vector<Device>& list);  // port and device dropdowns
  void drawGet(midi::Engine& engine, const Device& dev);
  void drawSend(midi::Engine& engine, const Device& dev);
  void drawOpen();
  void chooseFile(bool firmware = false);
  [[nodiscard]] std::string typeName() const;
  void stopAsking(std::string why);
  // "Roland U-110: 64 patches  [Import as instrument...]" when a reader knows these messages.
  void drawImport(const char* id, std::span<const midi::Message> msgs, const std::string& devicePort);

  Mode mode_ = Mode::Backup;
  int step_ = 0;         // 0 the jobs, 1 the chosen job's page
  int type_ = -1;        // index into soundimport::deviceTypes(); -1 = unlisted
  std::string device_;   // the chosen device's port name (PortRef::name)
  std::optional<midi::PortRef> in_, out_;  // its ports, as of the last frame

  std::vector<midi::Message> received_;  // from the device while the window was open
  std::string identity_;                 // its answer to "Who is it?"
  std::vector<midi::Message> file_;      // opened from a .syx file
  std::string fileName_;
  int selected_ = -1;                    // in the details list (received)
  std::array<char, 4096> request_{"F0 7E 7F 06 01 F7"};
  static constexpr int kMinPaceMs = 5;  // nothing takes SysEx back to back without dropping some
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

  // Sending a list, paced, on its own thread.
  struct Sender {
    std::atomic<std::size_t> sent{0};
    std::size_t total = 0;
    std::atomic<bool> running{true};
    std::atomic<bool> lost{false};  // the device went away
    std::atomic<bool> stopped{false};
    bool firmware = false;
    bool reported = false;  // its end is in the status line
    std::string what;
    double startedAt = 0;
    std::jthread thread;  // last: joined first when the Sender goes
  };
  std::unique_ptr<Sender> sender_;

  // Restore: the device's backups (read again when the device changes or a backup is saved).
  std::vector<midi::backups::Backup> backupList_;
  std::string backupListFor_;
  std::string chosenBackup_;  // the file shown (a backup or a .syx file)

  // Firmware.
  std::vector<midi::Message> fw_;
  std::string fwName_;
  std::optional<midi::backups::Firmware> fwKind_;
  std::string fwPort_;   // unknown firmware: the port the user chose
  int fwGapMs_ = 100;    // unknown firmware: the pace the user chose
  bool fwReady_ = false; // "I've followed the steps"
  bool fileForFirmware_ = false;  // the open dialog is for a firmware file

  FileDialog openDialog_, saveDialog_;  // picked up in draw()
};

}  // namespace tormix::desktop
