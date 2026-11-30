#pragma once
// A loaded VST3 instrument (docs/VST3_PLAN.md, step 3).
//
// Load, unload and everything but process() and send() on the main thread (plug-ins expect
// it). send() on one MIDI thread; process() on the audio thread. MIDI reaches the plug-in at
// the start of the next audio block: notes and pressure as VST3 events, controllers, pitch
// bend and channel pressure as the parameters the plug-in maps them to (IMidiMapping).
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
  // `rate` and `maxFrames`: the audio output's.
  static std::expected<std::unique_ptr<Instrument>, std::string> load(const std::filesystem::path& file,
                                                                      std::string_view classId, double rate,
                                                                      int maxFrames);
  ~Instrument();
  Instrument(const Instrument&) = delete;
  Instrument& operator=(const Instrument&) = delete;

  [[nodiscard]] const std::string& name() const;
  [[nodiscard]] const std::string& vendor() const;

  // Loads a .vstpreset (a sound, with the plug-in's settings). Main thread. Many instruments
  // start empty until one is loaded (Cubase loads a default one when it adds them).
  std::expected<void, std::string> loadPreset(const std::filesystem::path& file);
  // Saves its current sound and settings as a .vstpreset (the folder is made). Main thread.
  std::expected<void, std::string> savePreset(const std::filesystem::path& file) const;
  // The instrument's presets in the usual folders (macOS: /Library/Audio/Presets/<vendor>/
  // <name>/ and the same in ~/Library), sorted.
  [[nodiscard]] std::vector<std::filesystem::path> presets() const;
  [[nodiscard]] int outputChannels() const;  // of its main output

  // A channel message (note, pressure, controller, program, pitch bend). False when it
  // isn't one, or the queue is full.
  bool send(std::span<const std::uint8_t> bytes);
  // Releases every held note and the pedal (at the next block).
  void panic();

  // The plug-in's own window (its editor), drawn into a native view the caller made: an
  // NSView* on macOS, an HWND on Windows. `resize` is called when the plug-in wants another
  // size (points). Main thread. One editor at a time per instrument.
  [[nodiscard]] bool hasEditor() const;
  struct Size {
    int width = 0, height = 0;
  };
  std::expected<Size, std::string> openEditor(void* parent, std::function<void(Size)> resize);
  // The window was resized by the user: tells the plug-in (which may adjust it); returns the size to use.
  Size resizeEditor(Size wanted);
  [[nodiscard]] bool editorResizable() const;
  void closeEditor();

  // The audio thread: renders `frames` frames and adds them to the pair at `first` of
  // `out` (`channels` interleaved floats). A mono output plays on both.
  void process(float* out, int channels, int frames, int first);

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

// Lets the main thread's run loop work for `ms` milliseconds (plug-ins use its timers and
// messages); for programs without a UI loop of their own (tormix-cli).
void runLoop(int ms);

}  // namespace tormix::audio
