#pragma once
// The MIDI rig: input groups and DAW-style MIDI tracks. Plain data, edited by the UI
// and read by the router. Saved as rig.json.

#include <array>
#include <compare>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/midi/profiles.hpp"

namespace tormix::midi {

inline constexpr std::string_view kAllInputs = "all";  // id of the "All MIDI In" group
// The on-screen keyboard as an input: it plays every track that has an input (any port, any
// group), as if played on the track's own keyboard.
inline constexpr std::string_view kScreenKeyboard = "Tormix screen keyboard";

// A named set of input ports. "All MIDI In" is the group with id kAllInputs.
struct InputGroup {
  std::string id;
  std::string name;
  std::set<PortRef> members;
};

// Where a track takes its MIDI from: one port, a group of ports, or nothing (a track that
// only sends its setup, e.g. an effects unit's patch).
struct Source {
  enum class Kind : std::uint8_t { Port, Group, None } kind = Kind::Group;
  PortRef port;                             // Kind::Port
  std::string groupId{kAllInputs};          // Kind::Group
  bool operator==(const Source&) const = default;
};

// Where a track sends its MIDI: a port (a hardware device), or a software instrument of the
// rig (VST3, played by the audio side). An empty port name = no output (e.g. a
// controller-only track).
struct Sink {
  PortRef port;  // Kind::Port
  enum class Kind : std::uint8_t { Port, Instrument } kind = Kind::Port;
  std::string instrument;  // Kind::Instrument: the SoftInstrument's id

  static Sink toInstrument(std::string id) { return {{}, Kind::Instrument, std::move(id)}; }
  [[nodiscard]] bool none() const { return kind == Kind::Port ? port.name.empty() : instrument.empty(); }
  [[nodiscard]] bool isPort() const { return kind == Kind::Port; }
  auto operator<=>(const Sink&) const = default;
};

// A software instrument in the rig: a VST3 plug-in, loaded once, that tracks send to (several
// tracks can play one, on different channels). It plays into a stereo pair of the audio
// interface's outputs.
struct SoftInstrument {
  std::string id;          // unique in the rig: "the-grand-3", "the-grand-3-2"
  std::string name;        // shown: "The Grand 3" (the user's name for it)
  std::string pluginId;    // the plug-in's class ID (32 hex digits)
  std::string pluginName;  // the plug-in's own name and maker, for when it's missing
  std::string vendor;
  std::string file;        // the .vst3 file it was found in
  int outputPair = 2;      // its pair's first output, 0-based: 2 = outputs 3/4
  // Its sound and settings, saved by Tormix: a .vstpreset relative to the rig's folder
  // ("Plugins/the-grand-3.vstpreset"); "" = none yet. `preset` is what loads when there
  // is none (a preset file the plug-in came with).
  std::string state;
  std::string preset;
  bool operator==(const SoftInstrument&) const = default;
};
// A new instrument's id: from its name, not one of `taken`.
std::string instrumentId(std::string_view name, const std::vector<SoftInstrument>& taken);
// The pair it plays on, on an output with `outputs` channels: its own, else 1/2 when the
// device hasn't that pair (USB 3/4 on a box with two outputs). The app and the CLI agree.
int playPair(const SoftInstrument& si, int outputs);
// Its saved state's file (in the rig's folder); "" when it has none yet.
std::filesystem::path statePath(const SoftInstrument& si, const std::filesystem::path& rigFolder);

// The audio output software instruments play through (docs/PLUGINS.md, "Audio output").
struct AudioSettings {
  std::string device;      // the audio device's name; "" = the interface Tormix shows (the Quantum)
  int bufferFrames = 128;  // frames a block (16..4096; the app offers 32-512): smaller plays sooner, larger is safer
  // The software instruments' level into the interface (dB, -24..0): plug-ins are made to
  // peak near 0 dBFS, hardware calibrated to the rig peaks lower; this brings them together.
  // Recordings and the master export hear it too.
  double levelDb = 0.0;
  // Above this latency (key to sound, ms) software instruments are switched off, and a
  // software mixer's inputs aren't heard (docs/INTERFACES.md, "Latency"); 0 = no limit.
  double latencyLimitMs = 20.0;
  std::vector<std::string> playAnyway;  // devices that play whatever their latency
  bool operator==(const AudioSettings&) const = default;
};

// Which kinds of message a track lets through.
struct PassFilter {
  bool notes = true;
  bool cc = true;
  bool pitchBend = true;
  bool aftertouch = true;  // channel and poly
  bool program = true;
  bool sysex = false;
  bool realtime = false;   // clock, start/stop, song position and other system messages
  bool operator==(const PassFilter&) const = default;
};

// One of a track's 8 sound slots (a KeyLab's select buttons in slot mode, in the MIDI view and
// the recorder): a sound stored to bring back on that track while playing. A performance
// stores them with its tracks. A hardware sound is its program, bank and scene; a software
// instrument's is a snapshot of its whole sound (`state`, a .vstpreset in the rig's folder).
struct SoundSlot {
  bool stored = false;
  int bankMsb = -1, bankLsb = -1, program = -1, scene = -1;
  std::string state;  // rig-relative ("Plugins/Slots/....vstpreset"); "" = a hardware sound
  bool operator==(const SoundSlot&) const = default;
};
inline constexpr std::string_view kSlotStateFolder = "Plugins/Slots";

struct Track {
  std::string id;
  std::string name;
  std::string color;  // "#RRGGBB" or empty
  std::string kind;   // what it plays, for its symbol: "keys", "guitar", "drums"... ("" = none chosen)

  Source in;
  int inChannel = 0;   // 0 = any, 1..16
  Sink out;
  int outChannel = 0;  // 0 = same as in, 1..16
  std::string profile; // instrument profile id; empty = generic (sends whatever is set)

  int volume = 100;    // CC7, 0..127; -1 = don't send
  int pan = 64;        // CC10, 0..127; -1 = don't send
  int program = -1;    // 0..127 (shown as 1..128); -1 = don't send
  int bankMsb = -1;    // CC0; -1 = don't send
  int bankLsb = -1;    // CC32; -1 = don't send
  // A whole-module setup to load (the profile's scenes, e.g. an INTEGRA-7 Studio Set),
  // 0-based; -1 = none. When set, it replaces program/bank: the module's own parts play.
  int scene = -1;

  int transpose = 0;   // semitones, -48..48
  // Velocity: played 1..127 -> velMin..velMax along a curve. velCurve > 0 is softer (quiet
  // playing comes out louder), < 0 harder, 0 straight. See velocityOut().
  int velCurve = 0;    // -100..100
  int velMin = 1;      // 1..127
  int velMax = 127;    // 1..127, >= velMin
  int lowNote = 0;     // key range on the input side, for splits
  int highNote = 127;

  PassFilter pass;
  bool enabled = true;
  bool mute = false;
  bool solo = false;
  bool pinned = false;  // plays even when not selected (play mode "Selected")
  std::array<SoundSlot, 8> slots{};  // the KeyLab's select buttons (docs/SCENES.md, "Sound slots")

  // The track's hardware sound now, as a slot would store it (stored: it has one: a program
  // or scene). A software instrument's sound is not here (see SoundSlot::state).
  [[nodiscard]] SoundSlot sound() const { return {program >= 0 || scene >= 0, bankMsb, bankLsb, program, scene, {}}; }
  [[nodiscard]] bool plays(const SoundSlot& s) const { return s.stored && s.state.empty() && s == sound(); }

  bool operator==(const Track&) const = default;
};

// A name the user gives a port, e.g. "U-110" for "MIDISPORT 1 A". Inputs and outputs are
// named separately: one MIDI interface socket pair often has different gear on In and Out.
struct PortName {
  Direction direction = Direction::Out;
  PortRef port;
  std::string name;
};

// The sound lists (instrument profiles) that are valid for a device on an output port, e.g.
// the INTEGRA-7: Roland INTEGRA-7 and General MIDI. The first is the default for new tracks.
struct PortInstruments {
  PortRef port;
  std::vector<std::string> profiles;  // profile ids, in order
};

// The channel the device on an output port listens on, as the user set it (GX-700: 14).
struct PortChannel {
  PortRef port;
  int channel = 0;  // 1..16
};

// Where a hardware device's sound comes back into the audio interface (docs/EXPORT.md,
// "Master": the master records it there in real time). By the MIDI output's port name.
struct DeviceReturn {
  std::string port;     // the MIDI output's name ("INTEGRA-7")
  std::string channel;  // the mixer channel's id ("in:<device>:<n>", as the recorder's audio tracks)
  std::string input;    // its hardware label, what is recorded ("In 5/6", "ADAT 3")
  bool operator==(const DeviceReturn&) const = default;
};

// A saved MIDI setup ("song"): the tracks with everything about them, and the play mode.
// Recalling one replaces the rig's tracks.
struct Performance {
  std::string name;
  std::vector<Track> tracks;
  int playMode = 0;                   // Rig::PlayMode
  std::vector<std::string> selected;  // track ids
  // The mixer scene loading it recalls too ("" = the mixer stays as it is). A scene on the
  // audio interface, by its name (docs/SCENES.md, "Performances").
  std::string scene;
  bool operator==(const Performance&) const = default;
};

// Program change N from this source and channel recalls performance N (0-based), e.g. a
// foot controller. Those program changes are not passed on to the tracks.
struct PerformanceSwitch {
  bool enabled = false;
  Source source;
  int channel = 0;  // 0 = any
  bool operator==(const PerformanceSwitch&) const = default;
};

// MIDI learn: a message that triggers a command (a pedal, a pad, a free controller button),
// from that port and on that channel only. Its messages never reach the tracks.
struct MidiTrigger {
  std::string command;  // the command's id ("performance.next")
  PortRef port;
  enum class Kind : std::uint8_t { Note, Control, Program } kind = Kind::Note;
  int channel = 1;  // 1..16
  int number = 0;   // note, controller or program number
  // Held with another button on the same port ("Shift + Stop"): the trigger fires only while
  // that button is held, and before one without it. The held button's messages never play.
  struct Held {
    Kind kind = Kind::Note;
    int channel = 1;
    int number = 0;
    bool operator==(const Held&) const = default;
  };
  std::optional<Held> with;
  bool operator==(const MidiTrigger&) const = default;
};
// The message as a trigger when it can be one: a note pressed (Note On), a controller going
// up (value 64 or more), a program change. Not: note off, a controller going down, clock,
// sysex, bend, aftertouch. (command is left empty.)
std::optional<MidiTrigger> triggerFrom(const PortRef& port, const Message& m);
// What the message does to a trigger: presses it, lets go of it (Note Off, the controller
// below 64), or nothing.
enum class TriggerHit : std::uint8_t { None, Press, Release };
TriggerHit hit(const MidiTrigger& t, const PortRef& from, const Message& m);
// The same for the button a trigger is held with (None when it has none).
TriggerHit heldHit(const MidiTrigger& t, const PortRef& from, const Message& m);
// "MIDISPORT 1 A · ch 1 · CC 64"; without a port name (""): "CC 64 · ch 1".
std::string triggerText(const MidiTrigger& t, std::string_view portName);

struct Rig {
  std::vector<InputGroup> groups;
  std::vector<Track> tracks;
  // All: every track that hears a note plays it (splits and layers as set up).
  // Selected: only the selected tracks (and pinned ones) play, like a DAW's selected track.
  enum class PlayMode : std::uint8_t { All, Selected } playMode = PlayMode::All;
  std::vector<std::string> selected;  // track ids
  std::vector<PortName> portNames;
  std::vector<Performance> performances;  // in setlist order
  int currentPerformance = -1;            // index of the last recalled or saved one; -1 = none
  PerformanceSwitch performanceSwitch;
  // MIDI clock out: the recorder's tempo goes to these outputs while the tape runs
  // (midi_clock.hpp). Saved.
  std::vector<PortRef> clockOutputs;
  // Imported instrument profiles (sound import). Not saved in rig.json (they are files of
  // their own, Instruments/); the built-ins are always there.
  std::vector<InstrumentProfile> profiles;
  // Which sound lists each output device offers, as set by the user. Saved.
  std::vector<PortInstruments> portInstruments;
  std::vector<PortChannel> portChannels;
  std::vector<SoftInstrument> instruments;  // software instruments, in the order added
  std::vector<MidiTrigger> triggers;        // MIDI learn: messages that run commands
  std::vector<DeviceReturn> deviceReturns;  // where hardware comes back (the master export)
  AudioSettings audio;

  [[nodiscard]] const SoftInstrument* instrument(std::string_view id) const;
  // What to show for a track's output: the port's name (as displayName), the instrument's
  // name, or "No output".
  [[nodiscard]] std::string sinkName(const Sink& s) const;

  // An imported profile, else a built-in one; nullptr for "" or an unknown id.
  [[nodiscard]] const InstrumentProfile* profile(std::string_view id) const;

  // The sound lists a track on this output can choose from: as set up for the port, else the
  // device's own (a profile meant for the port, by its name), else the general ones (GM, GS,
  // XG, notes only). The first is the default.
  [[nodiscard]] std::vector<const InstrumentProfile*> instrumentsFor(const PortRef& out) const;
  // Whether the user set the port's lists (else they are the defaults above).
  [[nodiscard]] bool instrumentsSetUp(const PortRef& out) const;
  // Sets the port's lists (empty: back to the defaults).
  void setInstruments(const PortRef& out, std::vector<std::string> profileIds);
  // The channel the device on this output listens on: the user's setting for the port, else
  // its default sound list's channel; 0 = not known (new tracks then use "same as input").
  [[nodiscard]] int channelFor(const PortRef& out) const;
  [[nodiscard]] int portChannel(const PortRef& out) const;  // the user's setting only; 0 = none
  void setPortChannel(const PortRef& out, int channel);     // 0 = back to the list's default
  // Where the device on an output port comes back (null: not set); setting an empty channel
  // forgets it.
  [[nodiscard]] const DeviceReturn* deviceReturn(std::string_view port) const;
  void setDeviceReturn(DeviceReturn r);
  // All profiles: imported, then built in.
  [[nodiscard]] std::vector<const InstrumentProfile*> allInstruments() const;

  // The user's name for a port, or "" when it has none.
  [[nodiscard]] std::string portName(Direction d, const PortRef& port) const;
  // Sets (or with "" removes) the user's name for a port.
  void setPortName(Direction d, const PortRef& port, std::string name);
  // What to show: the user's name, else the system's ("MIDISPORT 1 A #2").
  [[nodiscard]] std::string displayName(Direction d, const PortRef& port) const;

  [[nodiscard]] const InputGroup* group(std::string_view id) const;
  [[nodiscard]] const Track* track(std::string_view id) const;
  // True when the track's source includes the port.
  [[nodiscard]] bool sourceContains(const Source& s, const PortRef& port) const;
  // Enabled, not muted, and allowed by solo (when any enabled track is soloed, only soloed ones play).
  // With play mode Selected, also only selected or pinned tracks.
  [[nodiscard]] bool plays(const Track& t) const;
  // The same, leaving out the selection: switching the selected track lets held notes
  // ring until their keys are released instead of cutting them.
  [[nodiscard]] bool playsIgnoringSelection(const Track& t) const;

  // Performances.
  [[nodiscard]] Performance capture(std::string name) const;  // the current setup
  // The slot snapshots (rig-relative paths) that tracks or performances still use.
  [[nodiscard]] std::set<std::string> slotStates() const;
  void recall(std::size_t index);                            // replaces tracks, mode, selection
  // The current setup differs from the current performance (the selection doesn't count:
  // in play mode Selected, clicking strips would mark it changed all the time).
  [[nodiscard]] bool performanceModified() const;
  // Saves the current setup into the current performance.
  void updatePerformance();
  // True when program change `m` from `from` is meant to switch performances.
  [[nodiscard]] bool isPerformanceSwitch(const PortRef& from, const Message& m) const;
};

// Ports that drive a DAW or a mixer rather than play notes: the KeyLab "DAW" port
// (Mackie Control), X-Touch, the Quantum "Control" port. Left out of All MIDI In by default.
bool isControlSurfacePort(std::string_view name);

// All MIDI In with every input except control-surface ports.
InputGroup defaultAllGroup(const std::vector<PortInfo>& inputs);

// Points the rig's port references at the ports that are connected now: a saved port
// whose device moved to another USB socket, or a file written without USB locations.
// Two identical devices are never swapped: when the saved socket is empty and the rig
// refers to more than one port of that name, the reference stays "not connected".
// Returns true if anything changed.
bool resolvePorts(Rig& rig, const std::vector<PortInfo>& inputs, const std::vector<PortInfo>& outputs);

// The velocity a track sends for a played velocity (1..127). Never 0, so a Note On stays one.
int velocityOut(const Track& t, int played);

// The channel a track's program/volume/pan go out on: its out channel, else its in
// channel, else 1.
int setupChannel(const Track& t);

}  // namespace tormix::midi
