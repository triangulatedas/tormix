#pragma once
// Port labels to and from Cubase (Studio > MIDI Port Setup, "Show As"), in Settings > MIDI:
// take Cubase's names into the rig (fill in or replace, with undo), or write the rig's names
// into Cubase's file (only while Cubase is closed; the old file is kept as a backup).

#include <optional>
#include <string>
#include <vector>

#include "tormix/midi/cubase.hpp"
#include "tormix/midi/engine.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::desktop {

class CubaseNames {
 public:
  // `rig`: the copy the UI edits; `engine`: the connected ports.
  CubaseNames(midi::Rig& rig, const midi::Engine& engine) : rig_(rig), engine_(engine) {}
  CubaseNames(const CubaseNames&) = delete;
  CubaseNames& operator=(const CubaseNames&) = delete;

  struct Result {
    std::optional<std::string> status;  // a line for the status bar
    bool changed = false;               // the rig's port names changed
  };
  // The PORT LABELS section: its caption, Import and Export, and their menus.
  Result draw();

 private:
  void drawFrom(Result& r);  // popup: take the port names from Cubase (with undo)
  void drawTo(Result& r);    // popup: write the rig's port names into Cubase

  midi::Rig& rig_;
  const midi::Engine& engine_;
  std::vector<midi::CubaseSetup> setups_;  // found when a menu opens
  std::optional<std::vector<midi::PortName>> namesBeforeImport_;  // to undo the last import
};

}  // namespace tormix::desktop
