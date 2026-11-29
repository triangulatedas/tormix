#pragma once
// The MIDI view: an inputs panel ("All MIDI In") and DAW-style MIDI track strips that
// route keyboards to sound modules. Routing runs in midi::Engine on the MIDI thread;
// this view edits a copy of the rig and hands every change to the engine.

#include <array>
#include <chrono>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>

#include "oqm/midi/engine.hpp"
#include "oqm/midi/rig.hpp"
#include "ui_common.hpp"

namespace oqm::desktop {

class MidiView {
 public:
  explicit MidiView(std::filesystem::path rigFile);
  ~MidiView();
  MidiView(const MidiView&) = delete;
  MidiView& operator=(const MidiView&) = delete;

  void update();  // ports appearing/disappearing, autosave; every frame
  void drawToolbar(Toolbar& tb);
  void drawBody(float height);
  void panic();
  [[nodiscard]] const std::string& status() const { return status_; }

 private:
  void drawPorts(float height);  // the left panel: inputs (All MIDI In ticks) and outputs
  // The port's name, right-click to rename; greyed when not connected.
  void portLabel(midi::Direction d, const midi::PortRef& ref, bool isConnected, const std::string& extraTip);
  void drawCubaseMenu();
  void drawTrack(midi::Track& t, std::size_t index, std::size_t count, float height);
  void drawAddStrip(float height);
  void drawSoundSection(midi::Track& t, float width);
  void drawPatchPopup(midi::Track& t);
  void drawFilterPopup(midi::Track& t);
  void drawHeaderMenu(midi::Track& t, std::size_t index, std::size_t count);
  void addTrack();
  // INTEGRA-7: find out which expansions are loaded (a few seconds, in the background).
  void runIntegraCheck();
  void startIntegraCheck();
  [[nodiscard]] bool patchUnavailable(const midi::InstrumentProfile* profile, const midi::Patch& p) const;
  // Lit for a moment after `counter` changes; `key` names the light.
  bool lit(const std::string& key, std::uint32_t counter);
  void changed() { changed_ = true; }
  void commit();  // after drawing: hand the edited rig to the engine, schedule a save
  void save();

  midi::Engine engine_;
  midi::Rig rig_;  // the UI's copy; the engine has its own
  std::filesystem::path rigFile_;
  std::optional<midi::Rig> loaded_;  // read at start, applied once the ports are open
  bool started_ = false;
  bool changed_ = false;
  bool dirty_ = false;
  std::chrono::steady_clock::time_point changedAt_{};
  std::string status_;

  // Structural edits are applied after the strips are drawn (they invalidate references).
  enum class Op { None, Duplicate, Delete, MoveLeft, MoveRight };
  Op pendingOp_ = Op::None;
  std::size_t pendingIndex_ = 0;

  struct Light {
    std::uint32_t count = 0;
    double changedAt = -10.0;
  };
  std::map<std::string, Light> lights_;
  std::array<char, 64> search_{};
  std::array<char, 32> nameEdit_{};
  std::array<char, 40> portNameEdit_{};
  bool loadedOnly_ = true;  // patch browser: hide patches of expansions that aren't loaded

  struct IntegraCheck {
    enum class State { NotConnected, Waiting, Checking, Done } state = State::NotConnected;
    midi::PortRef in, out;
    std::size_t next = 0;           // expansion being asked about
    double askedAt = 0;
    std::set<std::string> loaded;   // expansion ids
    std::set<std::string> found;    // while checking
  } integra_;
};

}  // namespace oqm::desktop
