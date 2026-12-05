#pragma once
// The Roland INTEGRA-7 over MIDI, in the background: finds it among the ports (an output its
// profile is meant for, with an input of the same name), asks which expansions are loaded,
// reads the Studio Set names, the loaded Studio Set's parts and the System Master Level, and
// sets that level. Main thread; times are ImGui's clock.

#include <array>
#include <cstddef>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/engine.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::desktop {

class IntegraLink {
 public:
  explicit IntegraLink(midi::Engine& engine) : engine_(engine) {}
  IntegraLink(const IntegraLink&) = delete;
  IntegraLink& operator=(const IntegraLink&) = delete;

  enum class State { NotConnected, Waiting, Checking, Done };

  // Every frame, with this frame's incoming SysEx. Returns a status line when the check of
  // the expansions has ended.
  std::optional<std::string> update(const midi::Rig& rig, std::span<const midi::Engine::Received> sysex);
  // An answer to one of its own requests (the SysEx utility leaves those out).
  [[nodiscard]] bool isOwnReply(const midi::Engine::Received& r) const;

  [[nodiscard]] State state() const { return s_.state; }
  [[nodiscard]] bool done() const { return s_.state == State::Done; }
  [[nodiscard]] const midi::PortRef& output() const { return s_.out; }

  // Expansions: ask again (after loading others on the device), and what it said.
  void checkExpansions();
  [[nodiscard]] bool expansionLoaded(std::string_view id) const { return s_.loaded.contains(std::string(id)); }
  [[nodiscard]] std::string loadedList() const;  // "SRX-01, EXSN-02"; "" for none
  // A patch whose expansion isn't loaded won't play (false when not known yet, or not an INTEGRA-7 list).
  [[nodiscard]] bool patchUnavailable(const midi::InstrumentProfile* profile, const midi::Patch& p) const;

  // Studio Sets: the names (empty until read), the loaded one's name and parts.
  [[nodiscard]] const std::vector<std::string>& studioSets() const { return s_.studioSets; }
  [[nodiscard]] const std::string& currentSet() const { return s_.currentSet; }
  [[nodiscard]] const std::array<std::optional<midi::integra::Part>, 16>& parts() const { return s_.parts; }
  // Reading the parts: now, in `seconds` (a Studio Set was sent: give it time to load), and
  // after an edit to the tracks (no sooner than a wait already asked for).
  void readParts();
  void readPartsIn(double seconds);
  void readPartsAfterEdit();
  // One part, ahead of other requests (a sound turned on the device: what does it play now?),
  // and when each part (1..16) last answered (-1 = not since it was connected).
  void readPart(int number);
  [[nodiscard]] double partReadAt(int number) const {
    return number >= 1 && number <= 16 ? s_.partReadAt[static_cast<std::size_t>(number - 1)] : -1.0;
  }

  // System Master Level: once read; set (the newest value only waits to go out); read again.
  [[nodiscard]] std::optional<int> masterLevel() const { return s_.masterLevel; }
  void setMasterLevel(int value);
  void readMasterLevel();

 private:
  midi::Engine& engine_;
  // What it knows of the connected unit; starts over when it is (re)connected.
  struct Session {
    State state = State::NotConnected;
    midi::PortRef in, out;
    std::size_t next = 0;  // expansion being asked about
    double askedAt = 0;
    std::set<std::string> loaded;  // expansion ids
    std::set<std::string> found;   // while checking
    std::vector<std::string> studioSets;  // 64 once read; empty until then
    std::string currentSet;               // name of the loaded Studio Set
    std::array<std::optional<midi::integra::Part>, 16> parts{};
    std::array<double, 16> partReadAt{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    double partsDueAt = -1;            // when to read the parts; -1 = not due
    std::vector<midi::Message> outbox;  // requests, sent a few ms apart (it drops bursts)
    double levelSetAt = -10.0;          // when the Master Level was last set
    std::optional<int> masterLevel;     // System Master Level, once read
    bool masterAsked = false;
    double sentAt = 0;
  } s_;
};

}  // namespace tormix::desktop
