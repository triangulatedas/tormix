#pragma once
// What tormix-cli's files share: the options, the commands (a file per group: mixer.cpp,
// midi.cpp, audio.cpp, interfaces.cpp) and a few helpers.

#include <cerrno>
#include <charconv>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "tormix/audio/plugins.hpp"
#include "tormix/backends/registry.hpp"

namespace tormix::cli {

struct Options {
  std::string command;
  std::vector<std::string> args;
  std::string backend = "quantum";
  BackendOptions backendOptions;
  bool params = false;
  std::string filter;
  int seconds = 0;
  std::string midiIn;  // midi monitor --in
  bool clock = false;  // midi monitor --clock
  bool meters = false; // scarlett probe --meters
  bool run = false;     // quantum pairs --run
  bool write = false;   // import --write
  std::string midiOut;  // midi route/panic --out
  int outChannel = 0;   // midi route --ch
  int transpose = 0;    // midi route --transpose
  std::string patch;    // midi route --patch
  std::string profile;  // midi route/patches --profile
  std::string saveFile; // midi route --save
  std::string rigFile;  // midi run --rig
  std::string device;   // audio --device
  std::string pair;          // audio tone / plugins play / midi route --pair ("3/4"); "" = the command's default
  double level = -20.0;      // audio tone --level (dBFS)
  unsigned buffer = 128;     // audio tone --buffer (frames)
  bool all = false;          // plugins list --all
  bool rescan = false;       // plugins list --rescan
  std::string preset;        // plugins play/test --preset
};

void usage();

// A whole option value as a number within [lo, hi], or nothing ("12x", "", out of range).
template <class T>
std::optional<T> number(const std::string& text, T lo, T hi) {
  T v{};
  if constexpr (std::is_floating_point_v<T>) {
    char* end = nullptr;
    errno = 0;
    v = static_cast<T>(std::strtod(text.c_str(), &end));
    if (text.empty() || end != text.c_str() + text.size() || errno == ERANGE || !std::isfinite(v)) return std::nullopt;
  } else {
    const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size()) return std::nullopt;
  }
  if (v < lo || v > hi) return std::nullopt;
  return v;
}

// The commands; each returns the exit code.
int cmdCheck();
int cmdList(const Options& o);
int cmdGet(const Options& o);
int cmdSet(const Options& o);
int cmdExport(const Options& o);
int cmdImport(const Options& o);
int cmdWatch(const Options& o);
int cmdScenes(const Options& o);
int cmdMeters(const Options& o);
int cmdMidi(const Options& o);
int cmdScarlett(const Options& o);
int cmdQuantum(const Options& o);
int cmdSysex(const Options& o);
int cmdAudio(const Options& o);
int cmdPlugins(const Options& o);

// Ctrl-C was pressed, in a command that runs until then.
extern volatile std::sig_atomic_t gStop;

// --pair 3/4 (or 3): the pair's first output, 0-based; `fallback` when not given; -1 = not a
// pair (a second number must be the first's neighbour: 3/4, not 3/7).
int pairOption(const Options& o, std::string_view fallback);
std::optional<audio::plugins::Plugin> findInstrument(const std::string& name);

}  // namespace tormix::cli
