#pragma once
// A loaded VST3 instrument (docs/PLUGINS.md, "MIDI to the plug-in").
//
// Load, unload and everything but process() and send() on the main thread (plug-ins expect
// it). send() on one MIDI thread; process() on the audio thread. MIDI reaches the plug-in at
// the start of the next audio block: notes and pressure as VST3 events, controllers, pitch
// bend and channel pressure as the parameters the plug-in maps them to (IMidiMapping).
// Program change (with bank select: program = bank MSB * 128 + program) switches the
// plug-in's own program list for that channel (docs/PLUGINS.md, "Sounds").
// Volume (CC 7) and pan (CC 10) are Tormix's, like a DAW's channel fader: applied to the
// instrument's output and not passed on. 100 = as the plug-in plays, 127 = +4 dB, 0 = silent.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio {

class Instrument {
 public:
  // `classId`: the plug-in's class ID (32 hex digits); "" = the file's first instrument.
  // `rate` and `maxFrames`: the audio output's. `offline`: for rendering faster (or slower)
  // than real time, an export's (the plug-in may then take its time, e.g. load every sample).
  static std::expected<std::unique_ptr<Instrument>, std::string> load(const std::filesystem::path& file,
                                                                      std::string_view classId, double rate,
                                                                      int maxFrames, bool offline = false);
  ~Instrument();
  Instrument(const Instrument&) = delete;
  Instrument& operator=(const Instrument&) = delete;

  [[nodiscard]] const std::string& name() const;
  [[nodiscard]] const std::string& vendor() const;
  [[nodiscard]] std::string classId() const;  // 32 hex digits, as the scan lists it

  // Its parameters as its editor shows them (main thread): name, value as text, steps (0 =
  // continuous), and flags (VST3 ParameterInfo flags: list, read-only, hidden, program change).
  struct Parameter {
    std::uint32_t id = 0;
    std::string name, value;
    int steps = 0;
    std::int32_t flags = 0;
  };
  [[nodiscard]] std::vector<Parameter> parameters() const;

  // Loads a .vstpreset (a sound, with the plug-in's settings). Main thread. Many instruments
  // start empty until one is loaded (Cubase loads a default one when it adds them).
  std::expected<void, std::string> loadPreset(const std::filesystem::path& file);
  // Saves its current sound and settings as a .vstpreset (the folder is made). Main thread.
  std::expected<void, std::string> savePreset(const std::filesystem::path& file) const;
  // The instrument's presets in the usual folders (macOS: /Library/Audio/Presets/<vendor>/
  // <name>/ and the same in ~/Library), sorted.
  [[nodiscard]] std::vector<std::filesystem::path> presets() const;
  // The same for a plug-in by its maker and name, without loading it.
  [[nodiscard]] static std::vector<std::filesystem::path> presetsOf(const std::string& vendor, const std::string& name);
  [[nodiscard]] int outputChannels() const;  // of its main output

  // The sounds the plug-in names itself (a VST3 program list), for the part that plays
  // `channel` (0-15): its own list, else its main one. Empty when it publishes none that
  // a program change can switch to. Main thread.
  struct Program {
    std::string name;
    std::string category;  // as the plug-in tags it ("Piano"), or ""
  };
  struct Programs {
    std::string list;  // the list's name ("Factory")
    std::vector<Program> programs;
    [[nodiscard]] bool empty() const { return programs.empty(); }
  };
  [[nodiscard]] const Programs& programs(int channel) const;
  // How many differently named program lists it has (0 = none Tormix can use).
  [[nodiscard]] int programListCount() const;
  // For finding out what a plug-in tells a host (tormix-cli plugins units): its units (parts)
  // with their program lists and every entry, and its program-change parameters with their
  // values as text. Main thread.
  [[nodiscard]] std::vector<std::string> unitReport() const;
  // The program the part on `channel` plays now (as the plug-in says), -1 = not known.
  [[nodiscard]] int currentProgram(int channel) const;
  // Counts up when the plug-in changes its lists (programs() then has new names).
  [[nodiscard]] std::uint64_t programsVersion() const;
  // Main thread, often (each frame): tells the plug-in's editor side what the audio side
  // changed (program changes), and reads its lists again when it says they changed.
  void idle();

  // A channel message (note, pressure, controller, program, pitch bend). False when it
  // isn't one, or the queue is full.
  bool send(std::span<const std::uint8_t> bytes);
  // Releases every held note and the pedal (at the next block).
  void panic();

  // The plug-in's own window (its editor), drawn into a native view the caller made: an
  // NSView* on macOS, an HWND on Windows. `resize` is called when the plug-in wants another
  // size (points). Main thread. One editor at a time per instrument.
  struct Size {
    int width = 0, height = 0;
  };
  // `scale`: what the editor should draw at (VST3's content scale), told before its size is
  // asked; 0: the system's own (Windows: the window's DPI; macOS: the plug-in scales itself).
  std::expected<Size, std::string> openEditor(void* parent, std::function<void(Size)> resize, double scale = 0);
  // The window was resized by the user: tells the plug-in (which may adjust it); returns the size to use.
  Size resizeEditor(Size wanted);
  [[nodiscard]] bool editorResizable() const;
  // The editor's window moved to a screen of another scale (Windows: DPI / 96; macOS scales by
  // itself): tells the plug-in, which may ask for another size through `resize`.
  void setEditorScale(double scale);
  void closeEditor();

  // The audio thread: renders `frames` frames and adds them to the pair at `first` of
  // `out` (`channels` interleaved floats). A mono output plays on both.
  void process(float* out, int channels, int frames, int first);
  // The audio thread, for a block it isn't processed in: its MIDI is dropped (not left to
  // fill the queue and play late), and what it holds is released when it plays again.
  void skip();

  // Messages dropped because the queue was full; process() calls that rendered nothing
  // because the plug-in failed.
  [[nodiscard]] std::uint64_t dropped() const;
  [[nodiscard]] std::uint64_t failed() const;
  // For meters and checks: notes received since loading, and the loudest sample it played
  // since the last call (0..1+).
  [[nodiscard]] std::uint64_t notesIn() const;
  float takePeak();

 private:
  Instrument();
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Whether a program list's names tell sounds apart: at least two different ones with letters.
// Plug-ins publish placeholder lists ("Empty" 128 times, "ProgramChan", "1" to "128").
bool namesTellApart(const std::vector<Instrument::Program>& programs);

// Lets the main thread's run loop work for `ms` milliseconds (plug-ins use its timers and
// messages); for programs without a UI loop of their own (tormix-cli). Linux: there is no
// system loop for plug-ins, Tormix's is theirs: the app calls this every frame (0 ms).
void runLoop(int ms);

}  // namespace tormix::audio
