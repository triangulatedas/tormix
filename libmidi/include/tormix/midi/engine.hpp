#pragma once
// Runs a rig on real ports: opens every MIDI input and output, routes incoming messages
// on the MIDI thread (never the UI frame loop), and follows ports being plugged in and out.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <string>
#include <vector>

#include "tormix/midi/controllers.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/midi/rig.hpp"
#include "tormix/midi/router.hpp"

namespace tormix::midi {

class Engine {
 public:
  Engine();
  // Releases held notes, pedal and bend, then closes the ports.
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // Call regularly on the thread that created the engine (the main thread on macOS):
  // opens ports that appeared, closes ports that went away. When an output comes back,
  // its tracks' program/bank/volume/pan are sent again. Appends what happened to `log`.
  // Returns true when the rig's port references were updated (see resolvePorts), so a
  // UI holding a copy of the rig should take rig() again.
  bool poll(std::vector<std::string>& log);
  // Disabled: poll() opens no ports at all (e.g. a screenshot run next to the real app).
  void setEnabled(bool on) { enabled_ = on; }

  // Replaces the rig (call on the same thread as poll). Points its ports at the connected
  // ones, releases what no longer plays and sends changed program/volume/pan.
  void setRig(Rig rig);
  [[nodiscard]] Rig rig() const;

  // Program/bank/volume/pan of every enabled track, e.g. right after loading a rig.
  void sendSetup();

  // Paused (e.g. while a DAW uses the same devices): nothing is routed and edits send no
  // setup. Pausing releases held notes and the pedal; resuming sends every track's setup
  // again (the DAW may have changed the sounds). Panic and sysex requests still work.
  void setPaused(bool paused);
  [[nodiscard]] bool paused() const;

  // All Notes Off, All Sound Off, pedal up and pitch bend centred on all channels of the
  // outputs the rig's tracks use (not every port: a control surface such as the X-Touch
  // would move its faders on pitch bend).
  void panic();

  // Software instruments: where messages for them go (the audio side's queue). Called on
  // the MIDI thread with the engine's lock held: it must be quick and must not call back.
  using InstrumentSend = std::function<void(const std::string& instrument, const Message& m)>;
  void setInstrumentSend(InstrumentSend send);
  // An instrument (re)loaded: sends its tracks' setup (program, volume, pan) to it.
  void instrumentReady(const std::string& instrument);

  // The recorder: every message a track sends while routing (after its splits, transpose,
  // velocity), with the track's id. Called on the MIDI thread, the engine's lock let go: quick,
  // and must not call setTrackTap(), which waits for it to return.
  using TrackTap = std::function<void(const std::string& track, const Message& m)>;
  void setTrackTap(TrackTap tap);
  // Plays a message on a track: to its output as it is now, on its output channel (when it
  // sets one). Not tapped, so playback isn't recorded again. Nothing while paused, and pausing
  // lets go of the notes and pedals played this way too.
  void playOnTrack(const std::string& track, Message m);

  // Sends one message straight to an output (e.g. a sysex request). False if it isn't open.
  bool sendTo(const PortRef& output, const Message& m);
  // Sysex that arrived on any input since the last call (oldest first, at most 256 kept).
  struct Received {
    PortRef from;
    Message msg;
  };
  std::vector<Received> takeSysex();
  // Note Ons that arrived on any input since the last call (at most 64 kept), e.g. for
  // setting a key range by playing it.
  std::vector<Received> takeNoteOns();
  // Program changes from the performance switch (see Rig::performanceSwitch) since the
  // last call: the program numbers, 0-based. The UI recalls the performance.
  std::vector<int> takePerformanceRequests();
  // A note played on the on-screen keyboard: routed like any input (see kScreenKeyboard).
  void playFromScreen(const Message& m);
  // A controller's own controls (buttons, knobs, its touch strip, but not its pads): their
  // messages never reach the tracks, so an input with pads plays only the pads. Learning and
  // learned triggers still see them.
  void setControls(std::vector<MidiTrigger> controls);
  // Those controls' messages since the last call (at most 64 kept), for what the app does
  // with them itself (a controller's sound knob).
  std::vector<Received> takeControls();
  // Controllers with pad banks (the MPC): their bank buttons choose what notes the pads play.
  void setPadBanks(std::vector<PadBankInput> inputs);
  [[nodiscard]] int padBank(const PortRef& port) const;  // 0 = A .. 7 = H
  // The controller help (docs/CONTROLLERS.md, "What does a button do?"): while inspecting, every channel
  // message from every input is kept for takeInspected() and does nothing else: not played,
  // no command, no bank change. Buttons triggers are held with ("Shift") are still followed.
  // Switching it on lets go of what is held.
  struct Inspected {
    PortRef from;
    Message msg;
    Message played;     // what it would play: a pad's note in its bank (else msg)
    bool held = false;  // a button triggers are held with is held on that port
  };
  void setInspecting(bool on);
  std::vector<Inspected> takeInspected();
  // MIDI learn: while learning, the next message from any input that can be a trigger (see
  // triggerFrom) is kept for takeLearned() instead of being played. Learned triggers
  // (Rig::triggers) run commands: takeCommandRequests() gives their ids; their messages,
  // press and release, never reach the tracks.
  void setLearning(bool on);
  [[nodiscard]] bool learning() const;
  std::optional<MidiTrigger> takeLearned();
  std::vector<std::string> takeCommandRequests();

  // Ports as of the last poll().
  [[nodiscard]] const std::vector<PortInfo>& inputs() const { return inputList_; }
  [[nodiscard]] const std::vector<PortInfo>& outputs() const { return outputList_; }

  struct Stats {
    std::uint64_t received = 0;  // messages from all inputs
    std::uint64_t sent = 0;      // messages to all outputs
    std::size_t heldNotes = 0;
  };
  [[nodiscard]] Stats stats() const;

  // Activity counters for the lights: they go up by one per message. Compare with the
  // value from the last frame. Main thread.
  [[nodiscard]] std::uint32_t inputActivity(const PortRef& port) const;
  [[nodiscard]] std::uint32_t trackActivity(const std::string& trackId) const;  // messages the track sent

 private:
  void onMessage(const PortRef& from, const Message& m);
  void onMessageLocked(const PortRef& from, const Message& m, std::vector<Routed>& tapped);  // under mutex_
  // onMessageLocked's stages, in order; each true when it took the message (no stage after it runs).
  void inspect(const PortRef& from, const Message& m);       // the controller help: kept, explained
  bool learn(const PortRef& from, const Message& m);         // MIDI learn
  bool holdButton(const PortRef& from, const Message& m);    // a button triggers are held with ("Shift")
  bool runTrigger(const PortRef& from, const Message& m);    // a learned trigger: its command
  bool keepControl(const PortRef& from, const Message& m);   // a controller's own button, knob or wheel
  void play(const PortRef& from, const Message& m, std::vector<Routed>& tapped);  // to the tracks
  // poll()'s steps.
  bool portListPartial(std::chrono::steady_clock::time_point now);  // early on: an input the rig uses missing
  void reconnectIfNeeded(bool partial, std::chrono::steady_clock::time_point now, std::vector<std::string>& log);
  void openPorts(const std::vector<PortEvent>& events, std::vector<PortRef>& newOutputs, std::vector<std::string>& log);
  bool resolveRig(const std::vector<PortRef>& newOutputs, std::vector<std::string>& log);  // under mutex_
  void tap(const std::vector<Routed>& routed);  // trackTap_, outside mutex_
  void sendLocked(const std::vector<Routed>& out);  // mutex_ held

  // Main thread only. Replaced when no port at all is seen for a while: if macOS's MIDI
  // server stopped (it quits when idle) as we connected, the old client sees nothing ever again.
  std::unique_ptr<Ports> ports_ = std::make_unique<Ports>();
  bool enabled_ = true;
  std::chrono::steady_clock::time_point reconnectAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  // Early on, a rig input missing from the list means macOS gave an incomplete list: reconnect.
  std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
  int startupChecks_ = 0;
  std::map<PortRef, std::unique_ptr<Input>> inputs_;  // main thread only
  // Per-input message counters; the MIDI callback holds its own reference.
  std::map<PortRef, std::shared_ptr<std::atomic<std::uint32_t>>> inputCounts_;  // map: main thread only
  std::vector<PortInfo> inputList_, outputList_;      // main thread only

  mutable std::mutex mutex_;  // guards everything below; held only while routing/sending
  Rig rig_;
  std::shared_ptr<const Rig> shared_ = std::make_shared<const Rig>();  // rig_ as rig() hands it out
  Router router_;
  std::map<PortRef, std::unique_ptr<Output>> outputs_;
  InstrumentSend instrumentSend_;
  std::shared_mutex tapMutex_;  // guards trackTap_ (called outside mutex_)
  TrackTap trackTap_;
  std::vector<Routed> scratch_;
  std::map<std::string, std::uint32_t, std::less<>> trackCounts_;
  std::vector<Received> sysex_;
  std::vector<Received> noteOns_;
  std::vector<int> performanceRequests_;
  bool inspecting_ = false;
  std::vector<Inspected> inspected_;
  bool learning_ = false;
  std::optional<MidiTrigger> learned_;
  std::vector<std::string> commandRequests_;
  std::set<std::string> triggersDown_;  // commands whose trigger is held (a press fires once)
  std::vector<MidiTrigger> controls_;  // see setControls
  std::vector<Received> controlMsgs_;
  PadBanker padBanks_;
  std::set<std::string> held_;          // buttons triggers are held with ("Shift"), held now
  bool paused_ = false;
  // Notes and pedals (note -1) playOnTrack started and hasn't ended.
  struct Played {
    Sink sink;
    int channel, note;
    bool operator==(const Played&) const = default;
  };
  std::vector<Played> played_;

  std::atomic<std::uint64_t> received_{0};
  std::atomic<std::uint64_t> sent_{0};
};

}  // namespace tormix::midi
