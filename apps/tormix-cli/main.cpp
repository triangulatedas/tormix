// tormix-cli: command-line front end for Tormix: the mixers' backends, MIDI, audio, plug-ins
// and the Scarlett. `tormix-cli --help` lists the commands and options (usage() below is the
// one list, so it can't drift from a copy here).

#ifdef __linux__
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "tormix/audio/preset_info.hpp"
#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/devices.hpp"
#include "tormix/audio/instrument.hpp"
#include "tormix/audio/offline.hpp"
#include "tormix/audio/output.hpp"
#include "tormix/audio/plugins.hpp"
#include "tormix/audio/rack.hpp"
#include "tormix/audio/tone.hpp"
#include "tormix/backends/registry.hpp"
#include "tormix/midi/backups.hpp"
#include "tormix/midi/cubase.hpp"
#include "tormix/midi/engine.hpp"
#include "tormix/midi/rig_transfer.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/screen.hpp"
#include "tormix/midi/sound_files.hpp"
#include "tormix/midi/sound_import.hpp"
#include "tormix/midi/sysex.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/processes.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/quantum/pipewire_pairs.hpp"
#include "tormix/quantum/usb.hpp"
#include "tormix/scarlett2/client.hpp"
#include "tormix/version.hpp"

namespace {

using namespace std::chrono_literals;
using tormix::BackendEvent;
using tormix::DeviceModel;

struct Options {
  std::string command;
  std::vector<std::string> args;
  std::string backend = "quantum";
  tormix::BackendOptions backendOptions;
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

void usage() {
  std::println(stderr,
               "usage: tormix-cli [--version] <check|list|get|set|export|import|watch|meters|scenes|scene|midi|audio|plugins|scarlett|quantum|sysex> [args] [--backend quantum|scarlett2|mock|system:DEVICE] [--host H] [--port P]\n"
               "       list  [--params] [--filter text]\n"
               "       get   <param>...\n"
               "       set   <param> <value>     value: 0..1, on/off, or dB (e.g. 30dB, -6dB)\n"
               "       export FILE                the device's settings (names, mix, preamps, ...) into a file\n"
               "       import FILE [--filter text] [--write]\n"
               "                                  what the file would change on the device; --write writes it\n"
               "       watch [--seconds N]\n"
               "       meters [--seconds N]       live peak levels in dBFS\n"
               "       scenes                     list scenes on the device\n"
               "       scene store|recall|delete NAME\n"
               "       midi ports [--seconds N]     MIDI inputs and outputs; keeps watching for plugged/unplugged\n"
               "       midi monitor [--in NAME] [--clock] [--seconds N]\n"
               "                                  print incoming MIDI from every input (or those whose name\n"
               "                                  contains NAME); --clock also shows clock and active sensing\n"
               "       midi route --in NAME|all --out NAME [--ch N] [--transpose N] [--seconds N]\n"
               "                  [--profile ID] [--patch TEXT] [--save FILE]\n"
               "                                  play an input (or All MIDI In) through an output;\n"
               "                                  --patch selects a patch from the instrument's list,\n"
               "                                  --save writes the setup as a rig file\n"
               "       midi run [--rig FILE]        play a saved rig (default: rig.json in the settings folder)\n"
               "       midi patches [--profile ID | --out NAME] [TEXT]\n"
               "                                  list instrument profiles, or search one's patches\n"
               "       midi cubase                  port names from Cubase's MIDI Port Setup, matched to connected ports\n"
               "       midi library                 sound lists for other devices: Cubase's patch name scripts\n"
               "       midi soundfile FILE          what a sound list file holds (Cubase script, .ins, MIDNAM, CSV)\n"
               "       midi cubase export [--rig FILE]\n"
               "                                  what writing the rig's port names into Cubase would change\n"
               "                                  (dry run; the app writes them: MIDI page > Port names)\n"
               "       midi rig export FILE [--rig FILE]\n"
               "                                  the rig, its files and the connected ports in one file (the app's\n"
               "                                  Settings > General > Export rig adds the audio interfaces' settings)\n"
               "       midi rig import FILE         how a rig file's ports match the connected ones (dry run; the app\n"
               "                                  imports it: Settings > General > Import rig)\n"
               "       midi integra                 which expansions are loaded in the INTEGRA-7 (asks it; read-only)\n"
               "       midi integra sets            its Studio Set names and the loaded one's parts (read-only)\n"
               "       midi send --out NAME BYTES   one message (hex bytes, e.g. B0 52 02) to one output\n"
               "       midi mpc-screen --out NAME [clear]  a test picture (or black) on an MPC Studio Mk2\n"
               "       midi panic [--out NAME]      all notes/sound off on the output (default: every output\n"
               "                                  except control surfaces)\n"
               "       audio devices                audio outputs: channels and the rate each runs at\n"
               "       audio tone [--device NAME] [--pair 1/2] [--level -20] [--seconds 3] [--buffer 128]\n"
               "                                  a 440 Hz test tone into an output pair (default: the system output)\n"
               "       plugins list [--all] [--rescan]\n"
               "                                  VST3 instruments on this computer (--all: effects too); new or\n"
               "                                  changed files are read, each in a process of its own\n"
               "       plugins play NAME [--in KEYBOARD] [--device NAME] [--pair 5/6] [--buffer 128] [--seconds N]\n"
               "                                  load a VST3 instrument and play it from a MIDI input (the one\n"
               "                                  whose name contains KEYBOARD) into an output pair; Ctrl-C stops\n"
               "       plugins render NAME FILE.wav [--preset TEXT]\n"
               "                                  play a C major arpeggio offline, as an export does, into a file\n"
               "       plugins test NAME [--preset TEXT] [--seconds N]\n"
               "                                  load an instrument without an audio device and check it: its\n"
               "                                  outputs, presets, a note's level, and whether program change\n"
               "                                  switches its sounds\n"
               "       plugins params NAME [TEXT]   its parameters and their values (those whose name contains TEXT)\n"
               "       plugins units NAME [STATE.vstpreset]  its parts, program lists and program parameters\n"
               "       plugins sounds STATE.vstpreset        the sounds a saved state names (D16, HALion Sonic slots)\n"
               "       scarlett probe [--meters]    the Focusrite Scarlett's settings, routing and mixes, read over\n"
               "                                  USB (read-only: sends no command that changes the device);\n"
               "                                  --meters also shows levels for 5 s (or --seconds N)\n"
               "       quantum probe [--meters]     the Quantum's settings and names, read over USB on Linux (read-only:\n"
               "                                  sends no message that changes the device); --meters as above\n"
               "       quantum pairs [--device /sys/...] [--save FILE | --run]\n"
               "                                  a PipeWire config splitting the Quantum's channels into stereo pairs\n"
               "                                  named from the device (needs its Pro Audio profile); --run writes it\n"
               "                                  under $XDG_RUNTIME_DIR/tormix and runs `pipewire -c` on it");
}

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

std::optional<Options> parseArgs(std::span<char*> argv) {
  Options o;
  for (std::size_t i = 1; i < argv.size(); ++i) {
    std::string a = argv[i];
    auto value = [&]() -> std::optional<std::string> {
      if (i + 1 >= argv.size()) {
        std::println(stderr, "{} needs a value", a);
        return std::nullopt;
      }
      return std::string(argv[++i]);
    };
    // A number option within [lo, hi]; says what was wrong when it isn't one.
    auto numberValue = [&]<class T>(T& out, std::type_identity_t<T> lo, std::type_identity_t<T> hi) {
      const auto v = value();
      if (!v) return false;
      const auto n = number<T>(*v, lo, hi);
      if (!n) {
        std::println(stderr, "{}: \"{}\" is not a number from {} to {}", a, *v, lo, hi);
        return false;
      }
      out = *n;
      return true;
    };
    if (a == "--backend") {
      auto v = value();
      if (!v) return std::nullopt;
      o.backend = *v;
    } else if (a == "--host") {
      auto v = value();
      if (!v) return std::nullopt;
      o.backendOptions.host = *v;
    } else if (a == "--port") {
      if (!numberValue(o.backendOptions.port, 1, 65535)) return std::nullopt;
    } else if (a == "--params") {
      o.params = true;
    } else if (a == "--filter") {
      auto v = value();
      if (!v) return std::nullopt;
      o.filter = *v;
    } else if (a == "--seconds") {
      if (!numberValue(o.seconds, 0, 24 * 3600)) return std::nullopt;
    } else if (a == "--in") {
      auto v = value();
      if (!v) return std::nullopt;
      o.midiIn = *v;
    } else if (a == "--out") {
      auto v = value();
      if (!v) return std::nullopt;
      o.midiOut = *v;
    } else if (a == "--ch") {
      if (!numberValue(o.outChannel, 0, 16)) return std::nullopt;
    } else if (a == "--transpose") {
      if (!numberValue(o.transpose, -127, 127)) return std::nullopt;
    } else if (a == "--patch" || a == "--profile" || a == "--save" || a == "--rig") {
      auto v = value();
      if (!v) return std::nullopt;
      (a == "--patch" ? o.patch : a == "--profile" ? o.profile : a == "--save" ? o.saveFile : o.rigFile) = *v;
    } else if (a == "--device" || a == "--pair") {
      auto v = value();
      if (!v) return std::nullopt;
      (a == "--device" ? o.device : o.pair) = *v;
    } else if (a == "--level") {
      if (!numberValue(o.level, -200.0, 0.0)) return std::nullopt;
    } else if (a == "--buffer") {
      if (!numberValue(o.buffer, 16u, 4096u)) return std::nullopt;
    } else if (a == "--preset") {
      auto v = value();
      if (!v) return std::nullopt;
      o.preset = *v;
    } else if (a == "--all") {
      o.all = true;
    } else if (a == "--rescan") {
      o.rescan = true;
    } else if (a == "--clock") {
      o.clock = true;
    } else if (a == "--meters") {
      o.meters = true;
    } else if (a == "--run") {
      o.run = true;
    } else if (a == "--write") {
      o.write = true;
    } else if (a == "-h" || a == "--help") {
      return std::nullopt;
    } else if (a == "--version") {
      std::println("tormix-cli {}", tormix::versionText());
      std::exit(0);
    } else if (a.starts_with("--")) {
      std::println(stderr, "unknown option {}", a);
      return std::nullopt;
    } else if (o.command.empty()) {
      o.command = a;
    } else {
      o.args.push_back(a);
    }
  }
  if (o.command.empty()) return std::nullopt;
  return o;
}

// ---------- check ----------
int cmdCheck() {
  const auto processes = tormix::platform::listProcesses();
  bool allOk = true;
  for (const auto& backend : tormix::backends::builtinBackends()) {
    if (backend.processRules.empty()) continue;
    std::println("{}{}", backend.displayName, backend.create ? "" : "  [not implemented yet]");
    for (const auto& r : tormix::platform::checkRules(backend.processRules, processes)) {
      using enum tormix::platform::RuleKind;
      const bool running = !r.matches.empty();
      std::string_view mark = r.rule->kind == Info ? "i" : (r.ok ? "ok" : "!!");
      std::string state = running ? std::format("running (pid {})", r.matches.front().pid) : "not running";
      std::string_view role = r.rule->kind == Required ? "required" : r.rule->kind == Conflicting ? "must be closed" : "info";
      std::println("  [{:>2}] {:<40} {:<22} {} - {}", mark, r.rule->displayName, state, role, r.rule->reason);
      if (!r.ok && backend.create) allOk = false;
    }
  }
  return allOk ? 0 : 1;
}

// ---------- backend helpers ----------
struct Session {
  std::unique_ptr<tormix::IMixerBackend> backend;
  std::optional<DeviceModel> model;
};

void printLog(const BackendEvent& e) {
  if (const auto* l = std::get_if<tormix::LogEvent>(&e); l && l->level >= tormix::LogEvent::Level::Warn)
    std::println(stderr, "{}", l->message);
}

std::optional<Session> connect(const Options& o) {
  const auto* desc = tormix::backends::findBackend(o.backend);
  if (!desc) {
    std::println(stderr, "unknown backend '{}'", o.backend);
    return std::nullopt;
  }
  if (!desc->create) {
    std::println(stderr, "backend '{}' is not implemented yet", o.backend);
    return std::nullopt;
  }
  // Fail fast with a helpful message if a required process is missing.
  const auto processes = tormix::platform::listProcesses();
  for (const auto& r : tormix::platform::checkRules(desc->processRules, processes)) {
    if (!r.ok) {
      std::println(stderr, "{} {}: {}", r.rule->displayName,
                   r.rule->kind == tormix::platform::RuleKind::Required ? "is not running" : "is running", r.rule->reason);
      return std::nullopt;
    }
  }

  // What a backend keeps of a device (what the device can't tell) is shared with the desktop
  // app: its settings folder's Devices.
  auto options = o.backendOptions;
  if (options.stateDir.empty())
    if (const auto dir = tormix::platform::prefDir(); !dir.empty()) options.stateDir = dir / "Devices";
  Session s{desc->create(tormix::backends::optionsFor(o.backend, options)), std::nullopt};
  if (auto r = s.backend->start(); !r) {
    std::println(stderr, "start failed: {}", r.error().message);
    return std::nullopt;
  }
  std::vector<BackendEvent> events;
  const auto deadline = std::chrono::steady_clock::now() + 6s;
  while (!s.model && std::chrono::steady_clock::now() < deadline) {
    s.backend->poll(events);
    for (auto& e : events) {
      printLog(e);
      if (auto* c = std::get_if<tormix::ConnectedEvent>(&e)) s.model = std::move(c->model);
    }
    events.clear();
    std::this_thread::sleep_for(20ms);
  }
  if (!s.model) {
    std::println(stderr, "no device reported within 6 s");
    return std::nullopt;
  }
  return s;
}

std::string_view kindName(tormix::ChannelKind k) {
  switch (k) {
    case tormix::ChannelKind::Analog: return "analog";
    case tormix::ChannelKind::Digital: return "digital";
    case tormix::ChannelKind::Playback: return "playback";
    case tormix::ChannelKind::Other: break;
  }
  return "other";
}

std::string valueOf(const DeviceModel& m, const std::string& id) {
  const auto* p = m.find(id);
  return p ? tormix::formatValue(*p) : "-";
}

// ---------- list ----------
int cmdList(const Options& o) {
  auto s = connect(o);
  if (!s) return 1;
  const auto& m = *s->model;
  std::println("{}  id={}  serial={}  firmware={}", m.info.name, m.info.id, m.info.serial, m.info.firmware);
  std::println("{} inputs, {} mixes, {} parameters\n", m.inputs.size(), m.mixes.size(), m.params.size());

  if (o.params) {
    for (const auto& [id, p] : m.params) {
      if (!o.filter.empty() && id.find(o.filter) == std::string::npos && p.info.nativeId.find(o.filter) == std::string::npos)
        continue;
      std::println("{:<34} {:<14} {:<28}{}", id, tormix::formatValue(p), p.info.nativeId, p.info.readOnly ? " (ro)" : "");
    }
    return 0;
  }

  std::println("{:>3}  {:<10} {:<9} {:<18} {:>5}  {:>9} {:>4} {:>4} {:>8} {:>5}", "#", "hw", "kind", "label", "link",
               "gain", "48V", "pad", "main lvl", "mute");
  for (const auto& ch : m.inputs) {
    const auto base = std::format("input.{}", ch.number);
    const auto send = std::format("mix.main.input.{}", ch.number);
    std::println("{:>3}  {:<10} {:<9} {:<18} {:>5}  {:>9} {:>4} {:>4} {:>8} {:>5}", ch.number, ch.hardwareLabel,
                 kindName(ch.kind), ch.userLabel, ch.stereoPartner ? std::format("+{}", *ch.stereoPartner) : "",
                 valueOf(m, base + ".gain"), valueOf(m, base + ".phantom"), valueOf(m, base + ".pad"),
                 valueOf(m, send + ".level"), valueOf(m, send + ".mute"));
  }
  std::println("\nmixes:");
  for (const auto& mix : m.mixes)
    std::println("  {:<6} {:<16} level={} mute={}", mix.id, mix.label, valueOf(m, "mix." + mix.id + ".level"),
                 valueOf(m, "mix." + mix.id + ".mute"));
  return 0;
}

// ---------- get ----------
int cmdGet(const Options& o) {
  if (o.args.empty()) return usage(), 2;
  auto s = connect(o);
  if (!s) return 1;
  int rc = 0;
  for (const auto& id : o.args) {
    const auto* p = s->model->find(id);
    if (!p) {
      std::println(stderr, "{}: not found", id);
      rc = 1;
      continue;
    }
    std::println("{} = {}  (normalized {})", id, tormix::formatValue(*p), tormix::toString(p->value));
  }
  return rc;
}

// ---------- set ----------
using tormix::platform::lower;
std::optional<float> parseValue(const tormix::Param& p, std::string text) {
  text = lower(text);
  // A choice by its name ("Analogue in 3").
  if (p.info.kind == tormix::ParamKind::Enum)
    for (std::size_t i = 0; i < p.info.enumLabels.size(); ++i)
      if (lower(p.info.enumLabels[i]) == text) return tormix::enumValue(i, p.info.enumLabels.size());
  if (text == "on" || text == "true") return 1.0f;
  if (text == "off" || text == "false") return 0.0f;
  const bool db = text.ends_with("db");
  if (db) text.resize(text.size() - 2);
  // strtof, not from_chars: floating-point from_chars needs macOS 26 (the CLI keeps the "C" locale).
  if (text.empty() || std::isspace(static_cast<unsigned char>(text[0]))) return std::nullopt;
  char* end = nullptr;
  const float v = std::strtof(text.c_str(), &end);
  if (end != text.c_str() + text.size()) return std::nullopt;
  if (!db) return v;
  if (p.info.curve == tormix::Curve::Fader) return static_cast<float>(tormix::dbToFader(v));
  if (p.info.curve == tormix::Curve::Volume) return static_cast<float>(tormix::dbToVolume(v));
  if (p.info.curve != tormix::Curve::Linear || p.info.max <= p.info.min) return std::nullopt;
  return static_cast<float>((v - p.info.min) / (p.info.max - p.info.min));
}

int cmdSet(const Options& o) {
  if (o.args.size() != 2) return usage(), 2;
  auto s = connect(o);
  if (!s) return 1;
  const auto& id = o.args[0];
  const auto* p = s->model->find(id);
  if (!p) {
    std::println(stderr, "{}: not found", id);
    return 1;
  }
  tormix::ParamValue value;
  if (p->info.kind == tormix::ParamKind::Text || p->info.kind == tormix::ParamKind::Color) {
    value = o.args[1];  // names as typed; colors as #RRGGBB ("" = none)
    std::println("{}: {} -> setting \"{}\"", id, tormix::formatValue(*p), o.args[1]);
  } else {
    auto v = parseValue(*p, o.args[1]);
    if (!v || *v < 0.0f || *v > 1.0f) {
      std::println(stderr, "invalid value '{}' (use {}0..1, on/off{})", o.args[1],
                   p->info.kind == tormix::ParamKind::Enum ? "a choice's name, " : "",
                   p->info.curve == tormix::Curve::Fader || p->info.curve == tormix::Curve::Volume ? ", or e.g. -6dB"
                   : p->info.curve == tormix::Curve::Linear                                         ? ", or e.g. 30dB"
                                                                                                    : "");
      return 2;
    }
    value = *v;
    std::println("{}: {} -> setting {:.4f}", id, tormix::formatValue(*p), *v);
  }
  if (auto r = s->backend->set(s->model->info.id, id, value); !r) {
    std::println(stderr, "set failed: {}", r.error().message);
    return 1;
  }
  // Wait for the device to confirm.
  std::vector<BackendEvent> events;
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (std::chrono::steady_clock::now() < deadline) {
    s->backend->poll(events);
    for (auto& e : events) {
      printLog(e);
      if (auto* c = std::get_if<tormix::ValueChangedEvent>(&e); c && c->paramId == id) {
        auto copy = *p;
        copy.value = c->value;
        std::println("confirmed: {} = {}", id, tormix::formatValue(copy));
        return 0;
      }
    }
    events.clear();
    std::this_thread::sleep_for(20ms);
  }
  std::println(stderr, "no confirmation within 2 s");
  return 1;
}

// ---------- export / import ----------
int cmdExport(const Options& o) {
  if (o.args.size() != 1) return usage(), 2;
  auto s = connect(o);
  if (!s) return 1;
  const auto settings = tormix::captureSettings(*s->model);
  if (auto r = tormix::platform::writeFileAtomic(o.args[0], tormix::settingsJson(settings)); !r) {
    std::println(stderr, "{}: {}", o.args[0], r.error());
    return 1;
  }
  std::println("{} settings of the {} ({}) in {}", settings.values.size(), s->model->info.name, s->model->info.serial,
               o.args[0]);
  return 0;
}

int cmdImport(const Options& o) {
  if (o.args.size() != 1) return usage(), 2;
  const auto text = tormix::platform::readFile(o.args[0]);
  if (!text) {
    std::println(stderr, "{}: {}", o.args[0], text.error());
    return 1;
  }
  const auto settings = tormix::parseSettings(*text);
  if (!settings) {
    std::println(stderr, "{}: {}", o.args[0], settings.error());
    return 1;
  }
  auto s = connect(o);
  if (!s) return 1;
  const auto& m = *s->model;
  const auto& from = settings->device;
  std::println("{} settings of the {} ({}){}", settings->values.size(), from.name.empty() ? "device" : from.name,
               from.serial, settings->exported.empty() ? "" : ", exported " + settings->exported);
  if (from.name != m.info.name) std::println("into a {}: what it has no such setting for is left out", m.info.name);
  else if (from.serial != m.info.serial) std::println("into another {} ({})", m.info.name, m.info.serial);
  const auto plan = tormix::planImport(m, *settings, o.filter);
  for (const auto& c : plan.changes) std::println("  {:<34} {:>14} -> {}", c.id, c.from, c.to);
  for (const auto& k : plan.skipped) std::println("  {:<34} left out: {}", k.id, k.why);
  std::println("{} to change, {} the same, {} left out", plan.changes.size(), plan.same, plan.skipped.size());
  if (plan.changes.empty()) return 0;
  if (!o.write) {
    std::println("Nothing written: add --write to write these {} to the {}.", plan.changes.size(), m.info.name);
    return 0;
  }
  std::set<std::string, std::less<>> waiting;
  int rc = 0;
  for (const auto& c : plan.changes) {
    if (auto r = s->backend->set(m.info.id, c.id, c.value); !r) {
      std::println(stderr, "{}: {}", c.id, r.error().message);
      rc = 1;
    } else {
      waiting.insert(c.id);
    }
  }
  const auto written = waiting.size();
  std::vector<BackendEvent> events;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!waiting.empty() && std::chrono::steady_clock::now() < deadline) {
    s->backend->poll(events);
    for (auto& e : events) {
      printLog(e);
      if (auto* c = std::get_if<tormix::ValueChangedEvent>(&e)) waiting.erase(c->paramId);
    }
    events.clear();
    std::this_thread::sleep_for(20ms);
  }
  std::println("{} written, {} confirmed", written, written - waiting.size());
  for (const auto& id : waiting) std::println(stderr, "  {}: no confirmation within 5 s", id);
  return waiting.empty() ? rc : 1;
}

// ---------- watch ----------
int cmdWatch(const Options& o) {
  auto s = connect(o);
  if (!s) return 1;
  auto& m = *s->model;
  std::println("watching {} ({}), Ctrl-C to stop", m.info.name, m.info.id);
  std::vector<BackendEvent> events;
  const auto start = std::chrono::steady_clock::now();
  while (o.seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::seconds(o.seconds)) {
    s->backend->poll(events);
    for (auto& e : events) {
      printLog(e);
      if (auto* c = std::get_if<tormix::ValueChangedEvent>(&e)) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (auto* p = m.find(c->paramId)) {
          p->value = c->value;
          std::println("{:8.3f}  {:<34} {:<14} {}", t, c->paramId, tormix::formatValue(*p), tormix::toString(c->value));
        } else {
          std::println("{:8.3f}  {:<34} {}", t, c->paramId, tormix::toString(c->value));
        }
        std::fflush(stdout);
      } else if (auto* d = std::get_if<tormix::DisconnectedEvent>(&e)) {
        std::println("disconnected: {}", d->reason);
      } else if (auto* cn = std::get_if<tormix::ConnectedEvent>(&e)) {
        m = std::move(cn->model);
        std::println("reconnected: {}", m.info.name);
      }
    }
    events.clear();
    std::this_thread::sleep_for(20ms);
  }
  return 0;
}

// ---------- scenes ----------
// scenes                 list
// scene store|recall|delete NAME
int cmdScenes(const Options& o) {
  auto s = connect(o);
  if (!s) return 1;
  auto& b = *s->backend;
  const std::string action = o.args.empty() ? "list" : o.args[0];
  std::expected<void, tormix::Error> r;
  if (action == "list") r = b.requestScenes();
  else if (o.args.size() == 2 && action == "store") r = b.storeScene(o.args[1]);
  else if (o.args.size() == 2 && action == "recall") r = b.recallScene(o.args[1]);
  else if (o.args.size() == 2 && action == "delete") r = b.deleteScene(o.args[1]);
  else return usage(), 2;
  if (!r) {
    std::println(stderr, "{}", r.error().message);
    return 1;
  }
  // Wait for the answer; a store/delete is followed by a fresh list.
  std::vector<BackendEvent> events;
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  bool done = false;
  int changes = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    b.poll(events);
    for (auto& e : events) {
      printLog(e);
      if (auto* sc = std::get_if<tormix::ScenesEvent>(&e); sc && (action == "list" || done)) {
        for (const auto& name : sc->scenes) std::println("  {}", name);
        if (action != "recall") return 0;
      } else if (auto* se = std::get_if<tormix::SceneEvent>(&e)) {
        std::println("{} {}", se->kind == tormix::SceneEvent::Kind::Stored ? "stored" : se->kind == tormix::SceneEvent::Kind::Deleted ? "deleted" : "recalled", se->scene);
        done = true;
      } else if (std::holds_alternative<tormix::ValueChangedEvent>(e) && action == "recall") {
        ++changes;  // the daemon sends these PVs just before RecalledPreset
      }
    }
    events.clear();
    std::this_thread::sleep_for(20ms);
  }
  if (action == "recall" && done) {
    std::println("{} parameters changed", changes);
    return 0;
  }
  std::println(stderr, "no answer within 3 s");
  return 1;
}

// ---------- meters ----------
// Prints, twice a second, every meter whose peak in that half second is above -80 dBFS.
int cmdMeters(const Options& o) {
  auto s = connect(o);
  if (!s) return 1;
  std::println("meters on {} (peak dBFS per 0.5 s, silent meters hidden), Ctrl-C to stop", s->model->info.name);
  std::vector<BackendEvent> events;
  std::map<std::string, float> peaks;
  std::vector<std::string> order;  // first-seen order = device order
  const auto start = std::chrono::steady_clock::now();
  auto lastPrint = start;
  while (o.seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::seconds(o.seconds)) {
    s->backend->poll(events);
    for (auto& e : events) {
      printLog(e);
      if (auto* mt = std::get_if<tormix::MetersEvent>(&e)) {
        for (const auto& lv : mt->levels) {
          auto [it, inserted] = peaks.try_emplace(lv.id, 0.0f);
          if (inserted) order.push_back(lv.id);
          it->second = std::max(it->second, lv.level);
        }
      }
    }
    events.clear();
    if (const auto now = std::chrono::steady_clock::now(); now - lastPrint >= 500ms) {
      lastPrint = now;
      std::string line = std::format("{:7.1f}", std::chrono::duration<double>(now - start).count());
      for (const auto& id : order) {
        const float lv = std::exchange(peaks[id], 0.0f);
        if (lv <= 0.0001f) continue;  // -80 dBFS
        line += std::format("  {} {:.1f}", id, tormix::platform::gainToDb(static_cast<double>(lv)));
      }
      std::println("{}", line);
      std::fflush(stdout);
    }
    std::this_thread::sleep_for(10ms);
  }
  return 0;
}

// ---------- midi ----------

double secondsSince(std::chrono::steady_clock::time_point start, std::int64_t ns) {
  const auto t = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(ns));
  return std::chrono::duration<double>(t - start).count();
}

void printPort(const tormix::midi::PortInfo& p, std::string_view prefix) {
  std::string extra;
  if (!p.manufacturer.empty()) extra += p.manufacturer;
  if (!p.device.empty() && p.device != p.ref.name) extra += (extra.empty() ? "" : " ") + p.device;
  std::println("{}{:<3} {:<40} {:<9} {}", prefix, p.direction == tormix::midi::Direction::In ? "in" : "out", p.ref.label(),
               p.hardware ? "hardware" : "virtual", extra);
}

// Lists the ports, then keeps printing ports that appear or disappear.
int cmdMidiPorts(const Options& o) {
  tormix::midi::Ports ports;
  std::vector<tormix::midi::PortEvent> events;
  ports.poll(events);
  std::println("{} inputs, {} outputs",
               std::ranges::count(events, tormix::midi::Direction::In, [](auto& e) { return e.port.direction; }),
               std::ranges::count(events, tormix::midi::Direction::Out, [](auto& e) { return e.port.direction; }));
  for (const auto& e : events) printPort(e.port, "  ");
  events.clear();
  std::println("watching for ports being plugged in or out, Ctrl-C to stop");
  std::fflush(stdout);
  const auto start = std::chrono::steady_clock::now();
  while (o.seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::seconds(o.seconds)) {
    std::this_thread::sleep_for(250ms);
    ports.poll(events);
    for (const auto& e : events)
      printPort(e.port, e.kind == tormix::midi::PortEvent::Kind::Added ? "+ " : "- ");
    if (!events.empty()) std::fflush(stdout);
    events.clear();
  }
  return 0;
}

// Opens every matching input (and inputs plugged in later) and prints what arrives.
int cmdMidiMonitor(const Options& o) {
  using namespace tormix::midi;
  Ports ports;
  const InputOptions inOpts{.sysex = true, .clock = o.clock, .activeSensing = o.clock};
  const std::string filter = lower(o.midiIn);

  struct Received {
    PortRef port;
    Message msg;
  };
  std::mutex mutex;
  std::vector<Received> queue;  // filled on the MIDI thread, printed here
  std::map<PortRef, std::unique_ptr<Input>> open;

  auto tryOpen = [&](const PortRef& ref) {
    if (!filter.empty() && !lower(ref.label()).contains(filter)) return;
    auto in = ports.openInput(ref, inOpts, [&mutex, &queue, ref](const Message& m) {
      std::lock_guard lock(mutex);
      queue.push_back({ref, m});
    });
    if (!in) {
      std::println(stderr, "cannot open {}", in.error());
      return;
    }
    std::println("listening to {}", ref.label());
    open[ref] = std::move(*in);
  };

  std::vector<PortEvent> events;
  const auto start = std::chrono::steady_clock::now();
  auto lastPoll = start - 1s;
  bool first = true;
  std::vector<Received> batch;
  while (o.seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::seconds(o.seconds)) {
    if (const auto now = std::chrono::steady_clock::now(); now - lastPoll >= 500ms) {
      lastPoll = now;
      ports.poll(events);
      for (const auto& e : events) {
        if (e.port.direction != Direction::In) continue;
        if (e.kind == PortEvent::Kind::Added) {
          if (!first) std::println("+ {} plugged in", e.port.ref.label());
          tryOpen(e.port.ref);
        } else if (open.erase(e.port.ref) > 0) {
          std::println("- {} unplugged", e.port.ref.label());
        }
      }
      events.clear();
      if (first) {
        first = false;
        if (open.empty() && filter.empty())
          std::println("no MIDI inputs; waiting for one to be plugged in");
        else if (open.empty())
          std::println("no MIDI input matches '{}'; waiting for one to be plugged in", o.midiIn);
        std::println("Ctrl-C to stop");
      }
      std::fflush(stdout);
    }
    {
      std::lock_guard lock(mutex);
      batch.swap(queue);
    }
    for (const auto& r : batch)
      std::println("{:9.3f}  {:<24} {}", secondsSince(start, r.msg.time), r.port.label(), r.msg.describe());
    if (!batch.empty()) std::fflush(stdout);
    batch.clear();
    std::this_thread::sleep_for(5ms);
  }
  open.clear();  // close the inputs before the queue they write to goes away
  return 0;
}

// The one port whose name matches: the exact name (any case) or, failing that, the only
// port whose name contains the text, leaving out control ports when there are others
// ("INTEGRA-7" on Linux: "INTEGRA-7 Synth", not "INTEGRA-7 Control").
std::optional<tormix::midi::PortRef> findPort(const std::vector<tormix::midi::PortInfo>& ports, const std::string& text,
                                           std::string_view what) {
  const auto want = lower(text);
  for (const auto& p : ports)
    if (lower(p.ref.label()) == want) return p.ref;
  std::vector<tormix::midi::PortRef> found;
  for (const auto& p : ports)
    if (lower(p.ref.label()).contains(want)) found.push_back(p.ref);
  if (found.size() > 1) {
    std::vector<tormix::midi::PortRef> playing;
    for (const auto& r : found)
      if (!tormix::midi::isControlSurfacePort(r.name)) playing.push_back(r);
    if (playing.size() == 1) return playing.front();
  }
  if (found.size() > 1) {
    std::vector<tormix::midi::PortRef> playing;
    for (const auto& r : found)
      if (!tormix::midi::isControlSurfacePort(r.name)) playing.push_back(r);
    if (playing.size() == 1) return playing.front();
  }
  if (found.size() == 1) return found.front();
  if (found.empty()) {
    std::println(stderr, "no MIDI {} matches '{}'", what, text);
  } else {
    std::println(stderr, "'{}' matches several MIDI {}s:", text, what);
    for (const auto& r : found) std::println(stderr, "  {}", r.label());
  }
  return std::nullopt;
}

volatile std::sig_atomic_t gStop = 0;

std::string patchAddress(const tormix::midi::Patch& p) {
  std::string s = std::format("program {}", p.program + 1);
  if (p.bankMsb >= 0) s += std::format(", bank MSB {}", p.bankMsb);
  if (p.bankLsb >= 0) s += std::format(", LSB {}", p.bankLsb);
  return s;
}

// The patch whose name is TEXT (any case), else the only one containing it.
const tormix::midi::Patch* findPatch(const tormix::midi::InstrumentProfile& profile, const std::string& text) {
  const auto want = lower(text);
  for (const auto& p : profile.patches)
    if (lower(p.name) == want) return &p;
  std::vector<const tormix::midi::Patch*> found;
  for (const auto& p : profile.patches)
    if (lower(p.name).contains(want)) found.push_back(&p);
  if (found.size() == 1) return found.front();
  if (found.empty()) {
    std::println(stderr, "no patch in {} matches '{}'", profile.name, text);
  } else {
    std::println(stderr, "'{}' matches {} patches in {}; be more exact (tormix-cli midi patches --profile {} \"{}\"):",
                 text, found.size(), profile.name, profile.id, text);
    for (std::size_t i = 0; i < std::min<std::size_t>(found.size(), 10); ++i) std::println(stderr, "  {}", found[i]->name);
  }
  return nullptr;
}

std::optional<tormix::audio::plugins::Plugin> findInstrument(const std::string& name);  // below

// --pair 3/4 (or 3): the pair's first output, 0-based; `fallback` when not given; -1 = not a
// pair (a second number must be the first's neighbour: 3/4, not 3/7).
int pairOption(const Options& o, std::string_view fallback) {
  const std::string_view p = o.pair.empty() ? fallback : std::string_view(o.pair);
  int a = 0, b = 0;
  const auto r = std::from_chars(p.data(), p.data() + p.size(), a);
  if (r.ec != std::errc{} || a < 1) return -1;
  if (r.ptr == p.data() + p.size()) return a - 1;
  if (*r.ptr != '/') return -1;
  const auto r2 = std::from_chars(r.ptr + 1, p.data() + p.size(), b);
  return r2.ec == std::errc{} && r2.ptr == p.data() + p.size() && b == a + 1 ? a - 1 : -1;
}

// The rig's software instruments: opens the audio output (--device, else the system's),
// loads each into the rack and connects the engine to it. False when audio can't start.
bool startInstruments(tormix::midi::Engine& engine, const tormix::midi::Rig& rig, const std::filesystem::path& rigFolder,
                      tormix::audio::Rack& rack, const Options& o) {
  if (rig.instruments.empty()) return true;
  if (auto r = rack.open({o.device, o.buffer}); !r) {
    std::println(stderr, "audio: {}", r.error());
    return false;
  }
  const auto& out = rack.output();
  std::println("audio: {}, {} Hz, buffer {} frames, latency {:.1f} ms", out.device(), out.rate(), out.bufferFrames(), out.latencyMs());
  for (const auto& i : rig.instruments) {
    const int pair = tormix::midi::playPair(i, out.channels());
    const tormix::audio::Rack::Spec spec{i.id, i.file, i.pluginId, pair, tormix::midi::statePath(i, rigFolder), i.preset};
    if (auto r = rack.add(spec); !r) std::println(stderr, "{}: {}", i.name, r.error());
    if (rack.has(i.id)) std::println("instrument: {} into outputs {}", i.name, tormix::audio::pairName(pair));
  }
  engine.setInstrumentSend([&rack](const std::string& id, const tormix::midi::Message& m) { rack.send(id, m.bytes); });
  for (const auto& i : rig.instruments) engine.instrumentReady(i.id);
  return true;
}

// Waits for Ctrl-C (or --seconds), following ports being plugged in and out.
void runUntilStopped(tormix::midi::Engine& engine, const Options& o) {
  std::signal(SIGINT, [](int) { gStop = 1; });
  std::println("playing, Ctrl-C to stop");
  std::fflush(stdout);
  std::vector<std::string> log;
  const auto start = std::chrono::steady_clock::now();
  while (!gStop && (o.seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::seconds(o.seconds))) {
    tormix::audio::runLoop(250);  // instruments may need the main thread's run loop
    log.clear();
    engine.poll(log);
    for (const auto& line : log) std::println("{}", line);
    if (!log.empty()) std::fflush(stdout);
  }
  std::signal(SIGINT, SIG_DFL);
  const auto st = engine.stats();
  std::println("\n{} messages in, {} out; {} notes still held (released now)", st.received, st.sent, st.heldNotes);
}

int cmdMidiRoute(const Options& o) {
  using namespace tormix::midi;
  if (o.midiIn.empty() || o.midiOut.empty() || o.outChannel < 0 || o.outChannel > 16) return usage(), 2;
  Engine engine;
  std::vector<std::string> log;
  engine.poll(log);  // opens every port

  Rig rig;
  rig.groups.push_back(defaultAllGroup(engine.inputs()));
  Track t;
  t.id = "cli";
  t.name = "CLI";
  if (lower(o.midiIn) == "all") {
    t.in = Source{};
    std::println("in:  All MIDI In");
    for (const auto& p : rig.groups.front().members) std::println("       {}", p.label());
  } else {
    auto in = findPort(engine.inputs(), o.midiIn, "input");
    if (!in) return 1;
    t.in = Source{Source::Kind::Port, *in, {}};
    std::println("in:  {}", in->label());
  }
  // A software instrument when no MIDI output has that name and an instrument does.
  tormix::audio::Rack rack;
  std::optional<PortRef> out;
  const bool portNamed = std::ranges::any_of(engine.outputs(), [&](const PortInfo& p) { return lower(p.ref.label()).contains(lower(o.midiOut)); });
  if (const auto plugin = portNamed ? std::nullopt : findInstrument(o.midiOut)) {
    const int first = pairOption(o, "3/4");
    if (first < 0) return usage(), 2;
    SoftInstrument si{instrumentId(plugin->name, rig.instruments), plugin->name, plugin->id, plugin->name, plugin->vendor,
                      plugin->file.string(), first, {}, {}};
    if (auto r = rack.open({o.device, o.buffer}); !r) {
      std::println(stderr, "audio: {}", r.error());
      return 1;
    }
    if (auto r = rack.add({si.id, si.file, si.pluginId, si.outputPair, {}, {}}); !r && !rack.has(si.id)) {
      std::println(stderr, "{}", r.error());
      return 1;
    }
    auto* inst = rack.instrument(si.id);
    for (const auto& p : inst->presets())
      if (!o.preset.empty() && lower(p.string()).contains(lower(o.preset))) {
        if (auto r = inst->loadPreset(p); r) si.preset = p.string();
        break;
      }
    if (!o.preset.empty() && si.preset.empty()) std::println(stderr, "no preset matches \"{}\"", o.preset);
    else if (si.preset.empty() && !inst->presets().empty()) si.preset = inst->presets().front().string();
    t.out = Sink::toInstrument(si.id);
    rig.instruments.push_back(si);
    std::println("out: {} (software instrument) into {} outputs {}{}", si.name, rack.output().device(), tormix::audio::pairName(first),
                 si.preset.empty() ? "" : std::format(", preset {}", std::filesystem::path(si.preset).stem().string()));
  } else {
    out = findPort(engine.outputs(), o.midiOut, "output");
    if (!out) return 1;
    t.out = Sink{*out, Sink::Kind::Port, {}};
  }
  t.outChannel = o.outChannel;
  t.transpose = o.transpose;
  t.volume = t.pan = -1;  // don't touch the module's volume or pan
  if (!o.profile.empty()) {
    if (!rig.profile(o.profile)) {
      std::println(stderr, "unknown instrument profile '{}' (see: tormix-cli midi patches)", o.profile);
      return 1;
    }
    t.profile = o.profile;
  } else if (const auto* p = out ? profileForPort(rig.profiles, out->name) : nullptr) {
    t.profile = p->id;
  }
  if (out) std::println("out: {}{}{}{}", out->label(), o.outChannel ? std::format(", channel {}", o.outChannel) : "",
               o.transpose ? std::format(", transpose {:+}", o.transpose) : "",
               t.profile.empty() ? "" : std::format("  [{}]", rig.profile(t.profile)->name));
  if (!o.patch.empty()) {
    const auto* profile = rig.profile(t.profile);
    const auto* patch = profile ? findPatch(*profile, o.patch) : nullptr;
    if (!patch) {
      if (!profile) std::println(stderr, "--patch needs an instrument profile for {} (--profile ID)", o.midiOut);
      return 1;
    }
    t.program = patch->program;
    t.bankMsb = patch->bankMsb;
    t.bankLsb = patch->bankLsb;
    std::println("patch: {}  ({})", patch->name, patchAddress(*patch));
  }
  rig.tracks.push_back(t);
  engine.setRig(rig);
  if (!rig.instruments.empty()) {
    engine.setInstrumentSend([&rack](const std::string& id, const tormix::midi::Message& m) { rack.send(id, m.bytes); });
    engine.instrumentReady(rig.instruments.front().id);
  }
  if (!o.saveFile.empty()) {
    if (auto r = saveRig(engine.rig(), o.saveFile); !r) {  // as resolved: with USB locations
      std::println(stderr, "{}", r.error());
      return 1;
    }
    std::println("saved {}", o.saveFile);
  }

  runUntilStopped(engine, o);
  engine.setInstrumentSend({});  // the rack goes before the engine
  return 0;
}

std::string sourceText(const tormix::midi::Rig& rig, const tormix::midi::Source& s) {
  if (s.kind == tormix::midi::Source::Kind::Port) return s.port.label();
  const auto* g = rig.group(s.groupId);
  return g ? g->name : std::format("group '{}' (missing)", s.groupId);
}

int cmdMidiRun(const Options& o) {
  using namespace tormix::midi;
  const auto file = o.rigFile.empty() ? tormix::platform::prefDir() / "rig.json" : std::filesystem::path(o.rigFile);
  auto loaded = loadRig(file);
  if (!loaded) {
    std::println(stderr, "{}", loaded.error());
    std::println(stderr, "make one with: tormix-cli midi route --in NAME --out NAME --save \"{}\"", file.string());
    return 1;
  }
  Engine engine;
  std::vector<std::string> log;
  engine.poll(log);
  engine.setRig(std::move(*loaded));  // a fresh engine sends every track's program, bank, volume and pan
  const Rig rig = engine.rig();
  tormix::audio::Rack rack;
  if (!startInstruments(engine, rig, file.parent_path(), rack, o)) return 1;
  auto connected = [&](const PortRef& p, const std::vector<PortInfo>& list) {
    return std::ranges::any_of(list, [&](const PortInfo& i) { return i.ref == p; });
  };
  std::println("{}: {} tracks", file.string(), rig.tracks.size());
  for (const auto& t : rig.tracks) {
    std::string state = !t.enabled ? "  (off)" : t.mute ? "  (muted)" : !rig.plays(t) ? "  (not soloed)" : "";
    if (t.out.isPort() && !t.out.none() && !connected(t.out.port, engine.outputs())) state += "  [output not connected]";
    if (!t.out.isPort() && !rack.has(t.out.instrument)) state += "  [instrument not loaded]";
    if (t.in.kind == Source::Kind::Port && !connected(t.in.port, engine.inputs())) state += "  [input not connected]";
    std::println("  {:<16} {} {} -> {} {}{}{}", t.name.empty() ? t.id : t.name, sourceText(rig, t.in),
                 t.inChannel ? std::format("ch {}", t.inChannel) : "any ch", rig.sinkName(t.out),
                 t.outChannel ? std::format("ch {}", t.outChannel) : "same ch",
                 t.profile.empty() ? "" : std::format("  [{}]", rig.profile(t.profile) ? rig.profile(t.profile)->name : t.profile),
                 state);
  }
  runUntilStopped(engine, o);
  engine.setInstrumentSend({});  // the rack goes before the engine
  return 0;
}

int cmdMidiPatches(const Options& o) {
  using namespace tormix::midi;
  const InstrumentProfile* profile = nullptr;
  if (!o.profile.empty()) {
    profile = Rig{}.profile(o.profile);
    if (!profile) std::println(stderr, "unknown instrument profile '{}'", o.profile);
  } else if (!o.midiOut.empty()) {
    profile = profileForPort({}, o.midiOut);
    if (!profile) std::println(stderr, "no instrument profile is set up for '{}'", o.midiOut);
  }
  if (!profile) {
    std::println("instrument profiles:");
    for (const auto& p : builtinProfiles())
      std::println("  {:<10} {:<22} {:>5} patches{}", p.id, p.name, p.patches.size(),
                   p.ports.empty() ? "" : std::format("   (default for {})", p.ports.front()));
    return o.profile.empty() && o.midiOut.empty() ? 0 : 1;
  }
  const auto want = lower(o.args.size() > 1 ? o.args[1] : "");
  std::string group;
  int shown = 0;
  for (const auto& p : profile->patches) {
    if (!want.empty() && !lower(p.name).contains(want) && !lower(p.category).contains(want)) continue;
    if (p.group != group) {
      group = p.group;
      std::println("{}{}", group, p.drums ? "  (drum kits)" : "");
    }
    std::println("  {:<20} {:<20} {}", p.name, p.category, patchAddress(p));
    ++shown;
  }
  std::println("{} of {} patches", shown, profile->patches.size());
  return 0;
}

// midi send --out NAME B0 52 02: one message, as given, to one output.
int cmdMidiSend(const Options& o) {
  using namespace tormix::midi;
  if (o.midiOut.empty() || o.args.size() < 2) return usage(), 2;
  Message m;
  for (std::size_t i = 1; i < o.args.size(); ++i) {
    unsigned v = 0;
    const auto& a = o.args[i];
    if (std::from_chars(a.data(), a.data() + a.size(), v, 16).ec != std::errc{} || v > 0xFF) {
      std::println(stderr, "not a byte: {}", a);
      return 2;
    }
    m.bytes.push_back(static_cast<std::uint8_t>(v));
  }
  Ports ports;
  auto ref = findPort(ports.outputs(), o.midiOut, "output");
  if (!ref) return 1;
  auto out = ports.openOutput(*ref);
  if (!out) {
    std::println(stderr, "cannot open {}", out.error());
    return 1;
  }
  (*out)->send(m);
  std::this_thread::sleep_for(50ms);  // let it leave before the port closes
  std::println("sent {} to {}", m.describe(), ref->label());
  return 0;
}

// midi mpc-screen --out NAME [clear]: a test picture on an MPC Studio Mk2's screen, one
// colour per tile (red, green / blue, yellow / white, magenta, top / bottom), or black.
int cmdMidiMpcScreen(const Options& o) {
  using namespace tormix::midi;
  using namespace tormix::midi::screen;
  if (o.midiOut.empty()) return usage(), 2;
  const bool clear = o.args.size() > 1 && o.args[1] == "clear";
  Bitmap frame(mpc::kWidth, mpc::kHeight, 0);
  if (!clear) {
    constexpr std::array<std::uint32_t, 6> colours{0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFFFFFF, 0xFF00FF};
    for (std::size_t i = 0; i < mpc::kTiles.size(); ++i) {
      const auto& t = mpc::kTiles[i];
      frame.fillRect(t.x + 2, t.y + 2, t.w - 4, t.h - 4, colours[i]);
    }
  }
  Ports ports;
  auto ref = findPort(ports.outputs(), o.midiOut, "output");
  if (!ref) return 1;
  auto out = ports.openOutput(*ref);
  if (!out) {
    std::println(stderr, "cannot open {}", out.error());
    return 1;
  }
  std::size_t bytes = 0;
  for (const auto& m : mpc::frameMessages(frame)) {
    (*out)->send(m);
    bytes += m.bytes.size();
    std::this_thread::sleep_for(20ms);
  }
  std::this_thread::sleep_for(100ms);  // let it leave before the port closes
  std::println("sent {} picture to {} ({} bytes)", clear ? "a black" : "the test", ref->label(), bytes);
  return 0;
}

int cmdMidiPanic(const Options& o) {
  using namespace tormix::midi;
  Ports ports;
  std::vector<PortRef> targets;
  if (!o.midiOut.empty()) {
    auto ref = findPort(ports.outputs(), o.midiOut, "output");
    if (!ref) return 1;
    targets.push_back(*ref);
  } else {
    for (const auto& p : ports.outputs())
      if (!isControlSurfacePort(p.ref.name)) targets.push_back(p.ref);
  }
  int rc = 0;
  for (const auto& ref : targets) {
    auto out = ports.openOutput(ref);
    if (!out) {
      std::println(stderr, "cannot open {}", out.error());
      rc = 1;
      continue;
    }
    Router router;
    std::vector<Routed> msgs;
    router.panic({Sink{ref, Sink::Kind::Port, {}}}, msgs);
    for (const auto& r : msgs) (*out)->send(r.msg);
    std::println("panic sent to {}", ref.label());
  }
  return rc;
}

int cmdMidiCubase() {
  using namespace tormix::midi;
  const auto setups = findCubaseSetups();
  if (setups.empty()) {
    std::println("no Cubase or Nuendo port setup found");
    return 1;
  }
  Ports ports;
  const auto ins = ports.inputs(), outs = ports.outputs();
  for (const auto& s : setups) {
    auto names = loadCubasePortSetup(s.file);
    if (!names) {
      std::println(stderr, "{}", names.error());
      continue;
    }
    std::println("{}  ({})", s.app, s.file.string());
    int shown = 0;
    for (const auto& n : *names) {
      if (n.userName.empty()) continue;
      // What an import would do: run it on an empty rig for this one name.
      Rig rig;
      std::string where = "(not connected)";
      if (importCubaseNames(rig, {n}, ins, outs, true) == 1) where = rig.portNames.front().port.label();
      else if (const auto& list = n.direction == Direction::In ? ins : outs;
               n.byName  // Windows: no ids; the port is connected under the name Cubase gives it
                   ? n.userName == n.systemName &&
                         std::ranges::any_of(list, [&](const PortInfo& p) {
                           return (p.systemName.empty() ? p.ref.name : p.systemName) == n.systemName;
                         })
                   : std::ranges::contains(list, n.uniqueId, &PortInfo::uniqueId))
        where = "(same as its own name)";
      std::println("  {:<3} {:<22} {:<26} {}", n.direction == Direction::In ? "in" : "out", n.userName, where,
                   n.hidden ? "  hidden in Cubase" : "");
      ++shown;
    }
    if (shown == 0) std::println("  no renamed MIDI ports");
  }
  return 0;
}

// Sound list files: Cubase's library, and what one file holds.
int cmdMidiLibrary() {
  const auto list = tormix::midi::soundfiles::cubaseLibrary();
  for (const auto& s : list) std::println("{:<12} {:<28} {}", s.maker, s.device, s.app);
  std::println("{} scripts", list.size());
  return 0;
}

int cmdMidiSoundFile(const Options& o) {
  if (o.args.size() < 2) return usage(), 2;
  auto all = tormix::midi::soundfiles::readFile(o.args[1]);
  if (!all) {
    std::println(stderr, "{}", all.error());
    return 1;
  }
  if (all->size() > 1) std::println("{} instruments", all->size());
  for (const auto& p : *all) {
    std::set<std::string> groups;
    for (const auto& x : p.patches) groups.insert(x.group);
    std::println("{} (id {}): {} sounds in {} groups, {} drum key names", p.name, p.id, p.patches.size(), groups.size(),
                 p.drumNotes.size());
    if (all->size() > 1) continue;
    for (std::size_t i = 0; i < p.patches.size() && i < 8; ++i) {
      const auto& x = p.patches[i];
      std::println("  {:>3} {:>3} {:>3}  {:<20} {}", x.bankMsb, x.bankLsb, x.program, x.name, x.group);
    }
  }
  return 0;
}

// Dry run of writing the rig's port names into each Cubase's Port Setup.xml.
int cmdMidiCubaseExport(const Options& o) {
  using namespace tormix::midi;
  const auto file = o.rigFile.empty() ? tormix::platform::prefDir() / "rig.json" : std::filesystem::path(o.rigFile);
  auto rig = loadRig(file);
  if (!rig) {
    std::println(stderr, "{}", rig.error());
    return 1;
  }
  Ports ports;
  const auto ins = ports.inputs(), outs = ports.outputs();
  for (const auto& s : findCubaseSetups()) {
    const auto text = tormix::platform::readFile(s.file).value_or("");
    const auto before = parseCubasePortSetup(text);
    const auto ex = exportCubaseNames(text, *rig, ins, outs);
    const auto after = parseCubasePortSetup(ex.xml);
    std::println("{}: {} name{} would change", s.app, ex.changed, ex.changed == 1 ? "" : "s");
    for (std::size_t i = 0; i < before.size() && i < after.size(); ++i)
      if (before[i].userName != after[i].userName)
        std::println("  {:<3} {:<18} {:>14} -> {}", before[i].direction == Direction::In ? "in" : "out",
                     before[i].systemName, before[i].userName.empty() ? "(none)" : before[i].userName,
                     after[i].userName);
    for (const auto& u : ex.unknown) std::println("  not in Cubase yet: {}", u);
  }
  return 0;
}

// Asks the INTEGRA-7 which expansions are loaded (see tormix/midi/integra.hpp). Read-only.
int cmdMidiIntegra(const Options& o) {
  using namespace tormix::midi;
  Ports ports;
  const std::string name = o.midiOut.empty() ? "INTEGRA-7" : o.midiOut;
  auto inRef = findPort(ports.inputs(), name, "input");
  auto outRef = findPort(ports.outputs(), name, "output");
  if (!inRef || !outRef) return 1;
  std::mutex mutex;
  std::vector<Message> replies;
  auto in = ports.openInput(*inRef, {.sysex = true}, [&](const Message& m) {
    if (m.type() != Type::SysEx) return;
    std::lock_guard lock(mutex);
    replies.push_back(m);
  });
  auto out = ports.openOutput(*outRef);
  if (!in || !out) {
    std::println(stderr, "cannot open {}", !in ? in.error() : out.error());
    return 1;
  }
  std::println("asking {} which expansions are loaded (read-only)...", outRef->label());
  int loaded = 0;
  for (const auto& e : integra::expansions()) {
    {
      std::lock_guard lock(mutex);
      replies.clear();
    }
    (*out)->send(integra::probeRequest(e));
    std::optional<std::string> patch;
    const auto deadline = std::chrono::steady_clock::now() + 400ms;
    while (!patch && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(10ms);
      std::lock_guard lock(mutex);
      for (const auto& r : replies)
        if (auto p = integra::probeReply(r, e)) patch = p;
    }
    if (patch) ++loaded;
    std::println("  {:<40} {}", e.name, patch ? std::format("LOADED   (first patch: {})", *patch) : "-");
    std::fflush(stdout);
  }
  std::println("{} loaded (the INTEGRA-7 holds up to 4 at a time)", loaded);
  return 0;
}

// The INTEGRA-7's Studio Set names, and the loaded Studio Set's parts. Read-only.
int cmdMidiIntegraSets(const Options& o) {
  using namespace tormix::midi;
  Ports ports;
  const std::string name = o.midiOut.empty() ? "INTEGRA-7" : o.midiOut;
  auto inRef = findPort(ports.inputs(), name, "input");
  auto outRef = findPort(ports.outputs(), name, "output");
  if (!inRef || !outRef) return 1;
  std::mutex mutex;
  std::vector<Message> replies;
  auto in = ports.openInput(*inRef, {.sysex = true}, [&](const Message& m) {
    if (m.type() != Type::SysEx) return;
    std::lock_guard lock(mutex);
    replies.push_back(m);
  });
  auto out = ports.openOutput(*outRef);
  if (!in || !out) {
    std::println(stderr, "cannot open {}", !in ? in.error() : out.error());
    return 1;
  }
  auto hex = [](const Message& m) { return tormix::midi::sysex::hex(m.bytes); };
  auto ask = [&](const std::vector<Message>& requests, std::chrono::milliseconds wait) {
    {
      std::lock_guard lock(mutex);
      replies.clear();
    }
    for (const auto& r : requests) {
      std::println("  -> {}", hex(r));
      (*out)->send(r);
      std::this_thread::sleep_for(20ms);
    }
    std::this_thread::sleep_for(wait);
    std::lock_guard lock(mutex);
    return replies;
  };

  std::println("Studio Set names (read-only):");
  int names = 0;
  for (const auto& r : ask({integra::studioSetNamesRequest()}, 1500ms)) {
    if (auto n = integra::studioSetNameReply(r)) {
      std::println("  {:2}  {}", n->index + 1, n->name);
      ++names;
    } else {
      std::println("  ?   {}", hex(r));
    }
  }
  std::println("  {} names", names);

  std::println("Loaded Studio Set:");
  std::vector<Message> reqs{integra::studioSetCurrentNameRequest()};
  for (int n = 1; n <= 16; ++n) reqs.push_back(integra::partRequest(n));
  int parts = 0;
  for (const auto& r : ask(reqs, 800ms)) {
    if (auto c = integra::studioSetCurrentNameReply(r)) {
      std::println("  name: {}", *c);
    } else if (auto p = integra::partReply(r)) {
      std::println("  part {:2}: ch {:2} {}  bank {}/{} program {}  level {}", p->number, p->channel,
                   p->receive ? "on " : "off", p->bankMsb, p->bankLsb, p->program + 1, p->level);
      ++parts;
    } else {
      std::println("  ?   {}", hex(r));
    }
  }
  std::println("  {} parts", parts);
  return 0;
}

// The rig (with its files and the connected ports) into a file, as the app's Export rig makes
// it, without the audio interfaces' settings (the app adds them; `export` makes one device's).
int cmdMidiRigExport(const Options& o) {
  using namespace tormix::midi;
  if (o.args.size() < 3) return usage(), 2;
  const auto file = o.rigFile.empty() ? tormix::platform::prefDir() / "rig.json" : std::filesystem::path(o.rigFile);
  auto rig = loadRig(file);
  if (!rig) {
    std::println(stderr, "{}", rig.error());
    return 1;
  }
  Ports ports;
  RigTransfer t;
  t.exported = std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  t.system = systemName();
  t.rig = std::move(*rig);
  t.files = rigFiles(t.rig, file.parent_path());
  t.ports = ports.inputs();
  for (auto& p : ports.outputs()) t.ports.push_back(std::move(p));
  if (auto w = tormix::platform::writeFileAtomic(o.args[2], rigTransferJson(t)); !w) {
    std::println(stderr, "{}: {}", o.args[2], w.error());
    return 1;
  }
  std::println("{}: {} tracks, {} performances, {} files, {} ports", o.args[2], t.rig.tracks.size(), t.rig.performances.size(),
               t.files.size(), t.ports.size());
  return 0;
}

// What importing a rig file would do: its ports matched to the connected ones (dry run; the
// app imports: Settings > General > Import rig).
int cmdMidiRigImport(const Options& o) {
  using namespace tormix::midi;
  if (o.args.size() < 3) return usage(), 2;
  auto t = tormix::platform::readFile(o.args[2]).and_then(parseRigTransfer);
  if (!t) {
    std::println(stderr, "{}: {}", o.args[2], t.error());
    return 1;
  }
  std::println("{}{}: {} tracks, {} performances, {} files, {} audio interface{}", o.args[2],
               t->system.empty() ? "" : std::format(" (from {})", t->system), t->rig.tracks.size(),
               t->rig.performances.size(), t->files.size(), t->devices.size(), t->devices.size() == 1 ? "" : "s");
  Ports ports;
  const auto matches = matchPorts(*t, ports.inputs(), ports.outputs());
  for (const auto& m : matches) {
    const auto named = t->rig.portName(m.direction, m.from);
    std::println("  {:<3} {:<34} -> {}{}", m.direction == Direction::In ? "in" : "out",
                 named.empty() ? m.from.label() : std::format("{} ({})", m.from.label(), named),
                 m.to ? m.to->label() : "not mapped",
                 m.how == PortMatch::How::Similar ? "   (similar: check)" : "");
  }
  for (const auto& d : t->devices)
    if (auto s = tormix::parseSettings(d))
      std::println("  audio interface {}{}: {} settings", s->device.name, s->device.serial.empty() ? "" : " " + s->device.serial,
                   s->values.size());
  return 0;
}

int cmdMidi(const Options& o) {
  const std::string sub = o.args.empty() ? "" : o.args[0];
  if (sub == "ports") return cmdMidiPorts(o);
  if (sub == "monitor") return cmdMidiMonitor(o);
  if (sub == "route") return cmdMidiRoute(o);
  if (sub == "run") return cmdMidiRun(o);
  if (sub == "patches") return cmdMidiPatches(o);
  if (sub == "panic") return cmdMidiPanic(o);
  if (sub == "send") return cmdMidiSend(o);
  if (sub == "mpc-screen") return cmdMidiMpcScreen(o);
  if (sub == "library") return cmdMidiLibrary();
  if (sub == "soundfile") return cmdMidiSoundFile(o);
  if (sub == "cubase") return o.args.size() > 1 && o.args[1] == "export" ? cmdMidiCubaseExport(o) : cmdMidiCubase();
  if (sub == "rig" && o.args.size() > 1 && o.args[1] == "export") return cmdMidiRigExport(o);
  if (sub == "rig" && o.args.size() > 1 && o.args[1] == "import") return cmdMidiRigImport(o);
  if (sub == "integra") return o.args.size() > 1 && o.args[1] == "sets" ? cmdMidiIntegraSets(o) : cmdMidiIntegra(o);
  return usage(), 2;
}

// ---------- scarlett ----------

std::string dbText(double db) {
  if (std::isinf(db)) return "off";
  return std::format("{:+.1f} dB", db);
}

int cmdScarlettProbe(const Options& o) {
  namespace s2 = tormix::scarlett2;
  // Focusrite Control holds the interface while it runs; say so instead of failing oddly.
  if (const auto* desc = tormix::backends::findBackend("scarlett2")) {
    const auto processes = tormix::platform::listProcesses();
    for (const auto& r : tormix::platform::checkRules(desc->processRules, processes)) {
      if (!r.ok) {
        std::println(stderr, "{} is running - it {}.", r.rule->displayName, r.rule->reason);
        return 1;
      }
    }
  }

  auto dev = s2::openUsb();
  if (!dev) {
    std::println(stderr, "{}", dev.error());
    return 1;
  }
  const s2::Model& m = *dev->model;
  s2::Client client(*dev->transport, m);  // writes stay off
  if (auto r = client.init(); !r) {
    std::println(stderr, "{}: {}", m.name, r.error());
    return 1;
  }
  std::println("{}  (control interface {}, firmware {})", m.name, dev->interfaceNumber, client.firmware());

  auto fail = [&](std::string_view what, const std::string& err) {
    std::println(stderr, "{}: {}", what, err);
    return 1;
  };

  if (auto sync = client.getSync()) std::println("Clock: {}", *sync ? "locked" : "NOT locked");
  else return fail("clock", sync.error());

  // Monitor section and line outputs
  const int outs = s2::lineOutCount(m);
  const auto& c = m.config;
  auto dimMute = client.getData(c.dimMute, 2);
  auto master = client.getData(c.masterVolume, 2);
  auto vols = client.getData(c.lineOutVolume, static_cast<std::uint32_t>(outs * 2));
  auto mutes = client.getData(c.muteSwitch, static_cast<std::uint32_t>(outs));
  auto knob = client.getData(c.swHwSwitch, static_cast<std::uint32_t>(outs));
  auto standalone = client.getData(c.standalone, 1);
  if (!dimMute) return fail("dim/mute", dimMute.error());
  if (!master) return fail("monitor knob", master.error());
  if (!vols) return fail("line out volumes", vols.error());
  if (!mutes) return fail("line out mutes", mutes.error());
  if (!knob) return fail("line out knob switches", knob.error());
  if (!standalone) return fail("standalone", standalone.error());
  auto s16 = [](const std::vector<std::uint8_t>& b, std::size_t at) {
    return static_cast<std::int16_t>(s2::readLe16(b, at));
  };
  std::println("Monitor knob: {} dB   Mute: {}   Dim: {}   Standalone: {}", s16(*master, 0),
               (*dimMute)[0] ? "on" : "off", (*dimMute)[1] ? "on" : "off", (*standalone)[0] ? "on" : "off");
  std::println("\nLine outputs");
  for (int i = 0; i < outs; ++i) {
    const auto idx = static_cast<std::size_t>(i);
    std::println("  {:<32} {:>5} dB  {:<5} {}", s2::destinationName(m, {s2::PortType::Analogue, i}),
                 s16(*vols, idx * 2), (*mutes)[idx] ? "MUTED" : "", (*knob)[idx] ? "follows the monitor knob" : "");
  }

  // Routing
  auto routing = client.getRouting();
  if (!routing) return fail("routing", routing.error());
  auto srcName = [&](int flat) {
    if (flat < 0) return std::string("?");
    auto p = s2::sourceAt(m, flat);
    return p ? s2::sourceName(m, *p) : std::string("?");
  };
  std::println("\nRouting (44.1/48 kHz), destination <- source");
  for (int d = 0; d < s2::destinationCount(m); ++d) {
    auto p = s2::destinationAt(m, d);
    if (!p || p->type == s2::PortType::Mix) continue;  // mixer inputs listed with the mixes
    const int src = static_cast<std::size_t>(d) < routing->size() ? (*routing)[static_cast<std::size_t>(d)] : -1;
    std::println("  {:<32} <- {}", s2::destinationName(m, *p), srcName(src));
  }

  // Mixes: what feeds each mixer input, then every mix's gains for them
  std::println("\nMixer inputs");
  std::vector<std::string> mixIn;
  for (int i = 0; i < s2::mixInputCount(m); ++i) {
    const int d = s2::destinationIndex(m, {s2::PortType::Mix, i});
    mixIn.push_back(d >= 0 && static_cast<std::size_t>(d) < routing->size() ? srcName((*routing)[static_cast<std::size_t>(d)]) : "?");
    std::println("  {:>2}: {}", i + 1, mixIn.back());
  }
  std::println("\nMixes (inputs that are not off)");
  for (int mix = 0; mix < s2::mixCount(m); ++mix) {
    auto gains = client.getMix(mix);
    if (!gains) return fail(std::format("mix {}", mix), gains.error());
    std::string line;
    for (std::size_t i = 0; i < gains->size(); ++i) {
      if ((*gains)[i] == 0) continue;
      line += std::format("{}{} {}", line.empty() ? "" : ", ", i < mixIn.size() ? mixIn[i] : "?", dbText(s2::mixValueToDb((*gains)[i])));
    }
    std::println("  {:<6} {}", s2::sourceName(m, {s2::PortType::Mix, mix}), line.empty() ? "(all off)" : line);
  }

  if (o.meters) {
    // The device reports each source once, at the first destination it feeds (the others
    // aren't valid), so the levels are shown per source.
    std::println("\nLevels (peak dBFS, sources with signal)");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds > 0 ? o.seconds : 5);
    while (std::chrono::steady_clock::now() < until) {
      auto levels = client.getMeters();
      if (!levels) return fail("meters", levels.error());
      std::string line;
      const auto bySource = routing ? s2::levelsBySource(m, *routing, *levels) : std::vector<std::uint32_t>{};
      for (std::size_t i = 0; i < bySource.size(); ++i) {
        if (bySource[i] == 0) continue;
        auto p = s2::sourceAt(m, static_cast<int>(i));
        if (!p) continue;
        line += std::format("  {} {:.0f}", s2::sourceName(m, *p), s2::meterToDbfs(bySource[i]));
      }
      std::println("{}", line.empty() ? "  (silence)" : line);
      std::this_thread::sleep_for(500ms);
    }
  }
  if (client.seenNotifications())
    std::println("\n(device notifications seen: {:#010x})", client.seenNotifications());
  return 0;
}

int cmdScarlett(const Options& o) {
  const std::string sub = o.args.empty() ? "" : o.args[0];
  if (sub == "probe") return cmdScarlettProbe(o);
  return usage(), 2;
}


// tormix-cli quantum probe: what the Quantum tells about itself over its USB control
// interface, read-only. Names come from the device; only the status layout is per model.
int cmdQuantumProbe(const Options& o) {
  namespace qu = tormix::quantum::usb;
  auto dev = qu::openUsb();
  if (!dev) {
    std::println(stderr, "{}", dev.error());
    return 1;
  }
  qu::Client client(*dev->link);  // writes stay off
  if (auto r = client.open(); !r) {
    std::println(stderr, "{}: {}", dev->product, r.error());
    return 1;
  }
  std::println("{}  (USB {:04x}:{:04x}, serial {}, {})", dev->product, dev->vendorId, dev->productId, dev->serial, dev->path);
  std::println("Control interface {} altsetting {}, bulk out {:#04x} in {:#04x}; protocol {}, messages up to {} bytes",
               dev->control.number, dev->control.altSetting, dev->control.bulkOut, dev->control.bulkIn, client.version(),
               client.maxMessage());

  std::println("\nClock sources");
  for (const auto& c : dev->clocks)
    std::println("  {:<12} (clock {}, selector {}){}", c.name, c.id, c.selectorValue, c.internal ? "  internal" : "");
  if (!dev->audio) {
    std::println("  (the system's audio side wasn't found: no clock or rate)");
  } else if (auto a = dev->audio->read(); !a) {
    std::println("  (the system's audio side: {})", a.error());
  } else {
    for (std::size_t i = 0; i < a->clocks.size(); ++i) {
      const auto valid = i < a->clockValid.size() ? a->clockValid[i] : std::nullopt;
      std::println("  {} {:<12} {}", static_cast<int>(i) == a->clock ? '*' : ' ', a->clocks[i],
                   !valid ? "" : *valid ? "signal" : "no signal");
    }
    std::println("Sample rate: {}", a->rate ? std::format("{} Hz", a->rate) : std::string("not known (no audio running)"));
  }
  auto list = [](std::string_view title, const std::vector<std::string>& names) {
    std::println("\n{} ({})", title, names.size());
    for (std::size_t i = 0; i < names.size(); ++i) std::println("  {:>2}  {}", i + 1, names[i]);
  };
  list("To the computer", dev->captureChannels);
  list("From the computer", dev->playbackChannels);

  const auto* layout = qu::findLayout(dev->productId);
  if (!layout) {
    std::println("\nNo status layout known for this model ({:04x}) yet: its settings aren't read.", dev->productId);
    return 0;
  }
  const auto mixes = qu::mixNames(*layout, dev->captureChannels, dev->playbackChannels);
  std::println("\nMixes");
  for (std::size_t i = 0; i < mixes.size(); ++i) std::println("  {:>2}  {}", i, mixes[i]);

  auto status = client.readStatus(*layout);
  if (!status) {
    std::println(stderr, "status: {}", status.error());
    return 1;
  }
  std::println("\nFirmware {}", status->firmware);
  std::println("\nSettings");
  for (const auto& g : status->globals)
    std::println("  {:<18} {}", qu::globalName(g.id), qu::globalValueText(g, mixes));

  std::println("\nInputs");
  for (std::size_t i = 0; i < status->inputs.size(); ++i) {
    const auto& in = status->inputs[i];
    const auto name = i < dev->captureChannels.size() ? dev->captureChannels[i] : std::format("In {}", i + 1);
    std::string flags;
    for (auto [on, label] : {std::pair{in.phantom, "48V"}, {in.pad, "pad"}, {in.hpf, "HPF"}, {in.link, "linked"},
                             {in.autoGain, "auto gain"}})
      if (on) flags += std::format("  {}", label);
    std::println("  {:<26} gain {:>5.1f} dB  trim {:>5.1f} dB{}", name, in.gain, in.trim, flags);
  }

  if (o.meters) {
    std::println("\nLevels (peak dBFS, inputs with signal)");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(o.seconds > 0 ? o.seconds : 5);
    while (std::chrono::steady_clock::now() < until) {
      auto s = client.readStatus(*layout);
      if (!s) {
        std::println(stderr, "meters: {}", s.error());
        return 1;
      }
      std::string line;
      for (std::size_t i = 0; i < s->inputMeters.size(); ++i) {
        const float v = s->inputMeters[i];
        if (!(v > 0.0f)) continue;
        line += std::format("  {} {:.0f}", i + 1, 20.0 * std::log10(static_cast<double>(v)));
      }
      std::println("{}", line.empty() ? "  (silence)" : line);
      std::this_thread::sleep_for(500ms);
    }
  }
  return 0;
}

// tormix-cli quantum pairs: the Quantum's channels as stereo pairs in PipeWire. Reads the device's
// descriptors only (its control interface stays with a running Tormix). Run by
// tormix-quantum-pairs@.service while the device is plugged in.
int cmdQuantumPairs(const Options& o) {
  namespace qu = tormix::quantum::usb;
  auto dev = qu::describeUsb(o.device);
  if (!dev) {
    std::println(stderr, "{}", dev.error());
    return 1;
  }
  if (dev->control.number < 0) {  // a PreSonus interface of another series: PipeWire's own profiles fit it
    std::println(stderr, "{} isn't a Quantum: nothing to split", dev->product.empty() ? dev->path : dev->product);
    return 0;
  }
  auto config = tormix::quantum::pipewirePairsConfig(*dev);
  if (!config) {
    std::println(stderr, "{}", config.error());
    return 1;
  }
  if (!o.run && o.saveFile.empty()) {
    std::print("{}", *config);
    return 0;
  }
  std::filesystem::path file = o.saveFile;
  if (o.run) {
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime) {
      std::println(stderr, "XDG_RUNTIME_DIR isn't set: run it as the logged-in user");
      return 1;
    }
    file = std::filesystem::path(runtime) / "tormix" / std::format("quantum-pairs-{}.conf", dev->serial.empty() ? "0" : dev->serial);
  }
  std::error_code ec;
  if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
  if (auto w = tormix::platform::writeFileAtomic(file, *config); !w) {
    std::println(stderr, "{}", w.error());
    return 1;
  }
  if (!o.run) return 0;
#ifdef __linux__
  std::println("{}: {} pairs out, {} in, from {}", dev->product, tormix::quantum::channelGroups(dev->playbackChannels).size(),
               tormix::quantum::channelGroups(dev->captureChannels).size(), file.string());
  std::fflush(stdout);
  const std::string path = file.string();
  ::execlp("pipewire", "pipewire", "-c", path.c_str(), static_cast<char*>(nullptr));
  std::println(stderr, "can't run pipewire: {}", std::strerror(errno));
#endif
  return 1;
}

int cmdQuantum(const Options& o) {
  const std::string sub = o.args.empty() ? "" : o.args[0];
  if (sub == "probe") return cmdQuantumProbe(o);
  if (sub == "pairs") return cmdQuantumPairs(o);
  return usage(), 2;
}


// tormix-cli sysex <file.syx>: what a SysEx file holds, and the sounds Tormix can import from it.
int cmdSysex(const Options& o) {
  if (o.args.size() != 1) {
    std::println(stderr, "usage: tormix-cli sysex <file.syx>");
    return 2;
  }
  auto msgs = tormix::midi::backups::load(o.args[0]);
  if (!msgs) {
    std::println(stderr, "{}", msgs.error());
    return 1;
  }
  std::size_t bytes = 0;
  for (const auto& m : *msgs) bytes += m.bytes.size();
  std::println("{} messages, {} bytes", msgs->size(), bytes);
  for (std::size_t i = 0; i < msgs->size() && i < 8; ++i) {
    const auto info = tormix::midi::sysex::describe((*msgs)[i]);
    std::println("  {:>3}  {}: {}", i + 1, info.manufacturer, info.what);
  }
  if (msgs->size() > 8) std::println("  ...");
  if (auto found = tormix::midi::soundimport::recognise(*msgs)) {
    std::println("\nSounds: {}, {}", found->device, found->what);
    const tormix::midi::InstrumentProfile* builtin = nullptr;
    for (const auto& p : tormix::midi::builtinProfiles())
      if (p.id == found->profileId) builtin = &p;
    if (!found->banks.empty()) std::println("  {} (listed here as {})", found->bankQuestion, found->banks.front());
    auto prof = tormix::midi::soundimport::read(*msgs, builtin, {.bank = found->banks.empty() ? -1 : 0});
    if (!prof) {
      std::println("  can't import: {}", prof.error());
      return 1;
    }
    for (const auto& p : prof->patches)
      if (found->banks.empty() || (p.bankLsb == 0 && p.bankMsb >= 0)) std::println("  {:>3}  {}", p.program + 1, p.name);
    for (std::size_t i = 0; i < prof->scenes.names.size(); ++i)
      std::println("  {} {:>2}  {}  (program change {} on channel {})", prof->scenes.name, i + 1, prof->scenes.names[i],
                   i + 1, prof->scenes.channel);
  } else {
    std::println("\nNo sounds Tormix can import from this.");
  }
  return 0;
}

// ---------- audio ----------
int cmdAudio(const Options& o) {
  namespace audio = tormix::audio;
  const std::string sub = o.args.empty() ? "" : o.args[0];
  if (sub == "devices") {
    // Every device with its channels, latency and the driver's controls (docs/INTERFACES.md).
    for (const auto& d : audio::systemDevices()) {
      const auto lat = audio::latencyOf(d.name, o.buffer);
      std::println("{}{}{}  {} in, {} out, {} Hz", d.name, d.isDefaultOutput ? " (system output)" : "",
                   tormix::backends::nativeAudioDevice(d.name) ? " (native mixer)" : "", d.inputs(), d.outputs(), d.rate);
      std::println("    latency at {} samples: key to sound {:.1f} ms, input to output {:.1f} ms", o.buffer, lat.outputMs, lat.throughMs());
      for (std::size_t i = 0; i < d.inputNames.size(); ++i)
        if (!d.inputNames[i].empty()) std::println("    in {}: {}", i + 1, d.inputNames[i]);
      for (const auto& c : audio::volumeControls(d.name))
        std::println("    {} {}: {}{}", c.input ? "input" : "output", c.channel == 0 ? std::string("all") : std::to_string(c.channel),
                     c.hasVolume ? std::format("volume {:.0f}..{:.0f} dB ", c.minDb, c.maxDb) : std::string{}, c.hasMute ? "mute" : "");
    }
    return 0;
  }
  if (sub != "tone") return usage(), 2;
  const int first = pairOption(o, "1/2");
  if (first < 0) {
    std::println(stderr, "--pair: e.g. 1/2 or 3/4");
    return 2;
  }
  if (o.level > -6.0) {
    std::println(stderr, "--level: at most -6 dBFS (it's a test tone)");
    return 2;
  }
  const int seconds = o.seconds > 0 ? o.seconds : 3;
  std::atomic<audio::Tone*> tone{nullptr};  // before `out`: the stream stops before this goes
  audio::Output out;
  auto opened = out.open({o.device, o.buffer}, [&](const float*, int, float* buf, int channels, int frames) {
    if (auto* t = tone.load(std::memory_order_acquire)) t->render(buf, channels, frames, first);
  });
  if (!opened) {
    std::println(stderr, "{}", opened.error());
    return 1;
  }
  if (first + 1 >= out.channels()) {
    std::println(stderr, "{} has {} outputs: no pair {}", out.device(), out.channels(), audio::pairName(first));
    return 2;
  }
  std::println("{}: {} Hz, {} outputs, buffer {} frames, latency {:.1f} ms", out.device(), out.rate(), out.channels(),
               out.bufferFrames(), out.latencyMs());
  std::println("440 Hz at {} dBFS into outputs {} for {} s", o.level, audio::pairName(first), seconds);
  audio::Tone t(out.rate(), 440.0, o.level, seconds);
  tone.store(&t, std::memory_order_release);
  while (!t.done()) std::this_thread::sleep_for(50ms);
  std::this_thread::sleep_for(100ms);  // the last block leaves the interface
  tone.store(nullptr, std::memory_order_release);
  out.close();
  std::println("done; {} late blocks", out.underruns());
  return 0;
}

// ---------- plugins ----------

std::optional<tormix::audio::plugins::Plugin> findInstrument(const std::string& name) {
  namespace plugins = tormix::audio::plugins;
  return plugins::findInstrument(plugins::loadCache(), name);
}

// --preset TEXT: the instrument's first preset whose path contains TEXT; without it, its first
// preset (many instruments are silent until a sound is loaded).
bool loadPresetFor(tormix::audio::Instrument& inst, const std::string& text) {
  // A .vstpreset file by its path (a reel's or a slot's sound): that one.
  if (std::error_code ec; text.ends_with(".vstpreset") && std::filesystem::is_regular_file(text, ec)) {
    if (auto r = inst.loadPreset(text); !r) {
      std::println(stderr, "{}", r.error());
      return false;
    }
    std::println("preset: {}", text);
    return true;
  }
  const auto all = inst.presets();
  for (const auto& p : all) {
    if (!text.empty() && !lower(p.string()).contains(lower(text))) continue;
    if (auto r = inst.loadPreset(p); !r) {
      std::println(stderr, "{}", r.error());
      return false;
    }
    std::println("preset: {}", p.stem().string());
    return true;
  }
  if (!text.empty()) std::println(stderr, "no preset matches \"{}\" ({} presets)", text, all.size());
  return all.empty() && text.empty();
}

// Silent self-test: no audio device. Renders at the real pace on a thread of its own, plays
// middle C after the plug-in had time to load, and reports the level.
int cmdPluginTest(const Options& o) {
  namespace audio = tormix::audio;
  if (o.args.size() != 2) return usage(), 2;
  const auto plugin = findInstrument(o.args[1]);
  if (!plugin) {
    std::println(stderr, "no instrument \"{}\"", o.args[1]);
    return 1;
  }
  constexpr int kFrames = 128, kCh = 2;
  auto inst = audio::Instrument::load(plugin->file, plugin->id, 48000.0, kFrames);
  if (!inst) {
    std::println(stderr, "{}", inst.error());
    return 1;
  }
  const int wait = o.seconds > 0 ? o.seconds : 3;
  // A jthread: every return below stops it (and joins) before `inst` goes.
  std::jthread renderer([&](std::stop_token st) {
    std::vector<float> buf(kFrames * kCh);
    auto next = std::chrono::steady_clock::now();
    while (!st.stop_requested()) {
      std::fill(buf.begin(), buf.end(), 0.0f);
      (*inst)->process(buf.data(), kCh, kFrames, 0);
      next += std::chrono::microseconds(kFrames * 1000000 / 48000);
      std::this_thread::sleep_until(next);
    }
  });
  auto pump = [&](double seconds, const char* what) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end) {
      audio::runLoop(50);
      (*inst)->idle();
    }
    const float p = (*inst)->takePeak();
    std::println("  {:<22} {}", what, p > 0.0f ? std::format("{:.1f} dBFS", tormix::platform::gainToDb(static_cast<double>(p))) : std::string("silent"));
  };
  std::println("{} ({} outputs on its main bus, {} presets)", (*inst)->name(), (*inst)->outputChannels(), (*inst)->presets().size());
  if (!loadPresetFor(**inst, o.preset)) return 1;
  pump(wait, "while loading:");
  const std::uint8_t on[] = {0x90, 60, 100}, off[] = {0x80, 60, 0};
  (*inst)->send(on);
  pump(1.0, "middle C, held 1 s:");
  (*inst)->send(off);
  pump(1.0, "after release:");
  // The track's volume fader (CC 7): applied by Tormix.
  const std::uint8_t quiet[] = {0xB0, 7, 30}, normal[] = {0xB0, 7, 100}, left[] = {0xB0, 10, 0}, centre[] = {0xB0, 10, 64};
  (*inst)->send(quiet);
  (*inst)->send(on);
  pump(1.0, "at volume 30:");
  (*inst)->send(off);
  pump(1.0, "after release:");
  (*inst)->send(normal);
  (*inst)->send(left);
  (*inst)->send(on);
  pump(1.0, "volume 100, pan left:");
  (*inst)->send(off);
  (*inst)->send(centre);
  pump(1.0, "after release:");
  // Its own sound names (program lists), then the second program picked by program change.
  const auto& progs = (*inst)->programs(0);
  const int before = (*inst)->currentProgram(0);
  if (!progs.empty()) {
    std::println("  program list \"{}\": {} sounds ({} list{}), playing #{} now", progs.list, progs.programs.size(),
                 (*inst)->programListCount(), (*inst)->programListCount() == 1 ? "" : "s", before + 1);
    for (std::size_t i = 0; i < std::min<std::size_t>(progs.programs.size(), 5); ++i)
      std::println("    {:>3} {}{}", i + 1, progs.programs[i].name,
                   progs.programs[i].category.empty() ? "" : "  (" + progs.programs[i].category + ")");
  } else if (before >= 0) {
    std::println("  no sound names, but program change switches its programs (playing #{} now)", before + 1);
  } else {
    std::println("  no program change: its sounds are its presets");
  }
  if (before >= 0) {
    const int pick = before == 1 ? 0 : 1;
    const std::uint8_t bank[] = {0xB0, 0, static_cast<std::uint8_t>(pick / 128)},
                       prog[] = {0xC0, static_cast<std::uint8_t>(pick % 128)};
    (*inst)->send(bank);
    (*inst)->send(prog);
    pump(o.seconds > 0 ? o.seconds : 2.0, "program change:");
    const int now = (*inst)->currentProgram(0);
    std::println("  {} #{}{}", now == pick ? "now playing" : "DIDN'T SWITCH: playing", now + 1,
                 static_cast<std::size_t>(pick) < progs.programs.size() ? " " + progs.programs[static_cast<std::size_t>(pick)].name : "");
    (*inst)->send(on);
    pump(1.0, "middle C, held 1 s:");
    (*inst)->send(off);
    pump(1.0, "after release:");
  }
  renderer.request_stop();
  renderer.join();
  std::println("  {} failed blocks", (*inst)->failed());
  return 0;
}

int cmdPluginPlay(const Options& o) {
  namespace audio = tormix::audio;
  namespace plugins = tormix::audio::plugins;
  if (o.args.size() != 2) return usage(), 2;
  // The instrument, by name, from the scan's cache (run "plugins list" first).
  const auto plugin = plugins::findInstrument(plugins::loadCache(), o.args[1]);
  if (!plugin) {
    std::println(stderr, "no instrument \"{}\" (tormix-cli plugins list shows them)", o.args[1]);
    return 1;
  }
  const int first = pairOption(o, "1/2");
  if (first < 0) return usage(), 2;

  // Audio first (the plug-in runs at its rate), then the plug-in, then MIDI.
  std::atomic<audio::Instrument*> playing{nullptr};  // before `out`: the stream stops before this goes
  audio::Output out;
  auto opened = out.open({o.device, o.buffer},  // "" = the system's output
                         [&](const float*, int, float* buf, int channels, int frames) {
                           if (auto* i = playing.load(std::memory_order_acquire)) i->process(buf, channels, frames, first);
                         });
  if (!opened) {
    std::println(stderr, "{}", opened.error());
    return 1;
  }
  if (first + 1 >= out.channels()) {
    std::println(stderr, "{} has {} outputs: no pair {}", out.device(), out.channels(), audio::pairName(first));
    return 2;
  }
  std::println("loading {} ...", plugin->name);
  const auto t0 = std::chrono::steady_clock::now();
  auto inst = audio::Instrument::load(plugin->file, plugin->id, out.rate(), static_cast<int>(out.bufferFrames()));
  if (!inst) {
    std::println(stderr, "{}", inst.error());
    return 1;
  }
  const auto loadMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  if (!loadPresetFor(**inst, o.preset)) return 1;
  // Every way out (an early return too) stops the stream before the instrument goes.
  struct Silence {
    std::atomic<audio::Instrument*>& playing;
    audio::Output& out;
    ~Silence() {
      playing.store(nullptr, std::memory_order_release);
      out.close();
    }
  } silence{playing, out};
  playing.store(inst->get(), std::memory_order_release);
  std::println("{} loaded in {} ms; {} Hz, buffer {} frames, latency {:.1f} ms, into {} outputs {}", (*inst)->name(), loadMs,
               out.rate(), out.bufferFrames(), out.latencyMs(), out.device(), audio::pairName(first));

  using namespace tormix::midi;
  Ports ports;
  std::vector<PortEvent> events;
  // --in, else the first hardware input (a keyboard, most likely).
  const std::string want = lower(o.midiIn);
  const auto matches = [&](const PortEvent& e) {
    return e.port.direction == Direction::In && e.kind == PortEvent::Kind::Added &&
           (want.empty() ? e.port.hardware : lower(e.port.ref.label()).contains(want));
  };
  // Right after another program let go of MIDI (Tormix quit), the ports can take a moment
  // to be listed: look again for up to 2 s.
  ports.poll(events);
  for (int tries = 0; tries < 20 && std::ranges::none_of(events, matches); ++tries) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ports.poll(events);
  }
  std::unique_ptr<Input> input;
  for (const auto& e : events)
    if (matches(e) && !input) {
      auto* target = inst->get();
      auto in = ports.openInput(e.port.ref, {.sysex = false}, [target](const Message& m) { target->send(m.bytes); });
      if (!in) {
        std::println(stderr, "{}", in.error());
        return 1;
      }
      input = std::move(*in);
      std::println("playing from {}; Ctrl-C to stop", e.port.ref.label());
    }
  if (!input) {
    if (want.empty()) std::println(stderr, "no MIDI input connected");
    else std::println(stderr, "no MIDI input matches \"{}\"", want);
    return 1;
  }
  std::signal(SIGINT, [](int) { gStop = 1; });
  const auto start = std::chrono::steady_clock::now();
  auto lastReport = start;
  std::uint64_t lastNotes = 0;
  while (!gStop && (o.seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::seconds(o.seconds))) {
    tormix::audio::runLoop(100);  // plug-ins may need the main thread's run loop (timers)
    if (const auto now = std::chrono::steady_clock::now(); now - lastReport >= 2s) {
      lastReport = now;
      const auto notes = (*inst)->notesIn();
      const float peak = (*inst)->takePeak();
      if (notes != lastNotes || peak > 0.0f)
        std::println("{:5.0f} s  notes in: {}  level out: {}", std::chrono::duration<double>(now - start).count(), notes,
                     peak > 0.0f ? std::format("{:.1f} dBFS", tormix::platform::gainToDb(static_cast<double>(peak))) : std::string("silent"));
      lastNotes = notes;
      std::fflush(stdout);
    }
  }
  input.reset();
  (*inst)->panic();
  std::this_thread::sleep_for(50ms);
  playing.store(nullptr, std::memory_order_release);
  out.close();  // (Silence does it again, harmlessly)
  std::println("stopped; {} late blocks, {} failed blocks, {} dropped messages", out.underruns(), (*inst)->failed(),
               (*inst)->dropped());
  return 0;
}

// An offline render (as the master export does it): loads with offline = true, lets the
// plug-in settle, plays C E G C (half a second each, then the chord) and writes the file.
int cmdPluginRender(const Options& o) {
  namespace audio = tormix::audio;
  if (o.args.size() != 3) return usage(), 2;
  const auto plugin = findInstrument(o.args[1]);
  if (!plugin) {
    std::println(stderr, "no instrument \"{}\"", o.args[1]);
    return 1;
  }
  constexpr unsigned kRate = 48000;
  auto inst = audio::Instrument::load(plugin->file, plugin->id, kRate, 512, true);
  if (!inst) {
    std::println(stderr, "{}", inst.error());
    return 1;
  }
  if (!loadPresetFor(**inst, o.preset)) return 1;
  for (int i = 0; i < 20; ++i) audio::runLoop(50);  // what it loads in the background
  std::vector<audio::TimedMessage> ev;
  const std::uint8_t notes[] = {60, 64, 67, 72};
  for (int i = 0; i < 4; ++i) {
    ev.push_back({0.5 * i, {0x90, notes[i], 100}});
    ev.push_back({0.5 * i + 0.45, {0x80, notes[i], 0}});
  }
  for (const auto n : notes) ev.push_back({2.0, {0x90, n, 90}});
  for (const auto n : notes) ev.push_back({3.5, {0x80, n, 0}});
  const auto t0 = std::chrono::steady_clock::now();
  const auto s = audio::renderOffline(**inst, ev, kRate, 3.5, 10);
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  float peak = 0;
  for (const float v : s.samples) peak = std::max(peak, std::fabs(v));
  if (const auto saved = audio::saveWav(o.args[2], s); !saved) {
    std::println(stderr, "{}", saved.error());
    return 1;
  }
  const double secs = static_cast<double>(s.frames()) / kRate;
  std::println("{}: {:.2f} s rendered in {:.2f} s ({:.0f}x real time), peak {}", (*inst)->name(), secs, took,
               took > 0 ? secs / took : 0.0, peak > 0 ? std::format("{:.1f} dBFS", tormix::platform::gainToDb(static_cast<double>(peak))) : std::string("silent"));
  return peak > 0 ? 0 : 1;
}

int cmdPlugins(const Options& o) {
  namespace plugins = tormix::audio::plugins;
  const std::string sub = o.args.empty() ? "list" : o.args[0];
  if (sub == "probe") {
    // The child process of a scan: loads one file, prints what's in it.
    if (o.args.size() != 2) return usage(), 2;
    auto found = plugins::probe(o.args[1]);
    if (!found) {
      std::println("{}", found.error());
      return 1;
    }
    std::println("{}", plugins::toJson(*found));
    return 0;
  }
  if (sub == "play") return cmdPluginPlay(o);
  if (sub == "test") return cmdPluginTest(o);
  if (sub == "render") return cmdPluginRender(o);
  if (sub == "sounds") {
    // What a saved state (a .vstpreset) names, read from the file alone.
    if (o.args.size() < 2) return usage(), 2;
    const auto sounds = tormix::audio::stateSounds(std::filesystem::path(o.args[1]));
    if (sounds.empty()) {
      std::println("No sound names in {}", o.args[1]);
      return 1;
    }
    if (!sounds.whole.empty()) std::println("{}", sounds.whole);
    for (std::size_t i = 0; i < sounds.slots.size(); ++i)
      if (!sounds.slots[i].empty()) std::println("Slot {:2} (channel {}): {}", i + 1, i + 1, sounds.slots[i]);
    return 0;
  }
  if (sub == "units") {
    // What it tells a host about its parts and their sounds (silent: no audio device). With a
    // .vstpreset (a rig's saved state), as it plays that.
    if (o.args.size() < 2) return usage(), 2;
    const auto plugin = findInstrument(o.args[1]);
    if (!plugin) return 1;
    auto inst = tormix::audio::Instrument::load(plugin->file, plugin->id, 48000.0, 128);
    if (!inst) {
      std::println(stderr, "{}", inst.error());
      return 1;
    }
    if (o.args.size() > 2)
      if (auto r = (*inst)->loadPreset(o.args[2]); !r) std::println(stderr, "{}", r.error());
    for (int i = 0; i < 100; ++i) tormix::audio::runLoop(50), (*inst)->idle();  // big states load for a while
    (void)tormix::audio::renderOffline(**inst, {}, 48000, 2.0, 10);  // some plug-ins say more once they have processed
    for (int i = 0; i < 40; ++i) tormix::audio::runLoop(50), (*inst)->idle();
    for (const auto& line : (*inst)->unitReport()) std::println("{}", line);
    return 0;
  }
  if (sub == "params") {
    // Its parameters with their values as text (silent: no audio device).
    if (o.args.size() < 2) return usage(), 2;
    const auto plugin = findInstrument(o.args[1]);
    if (!plugin) return 1;
    auto inst = tormix::audio::Instrument::load(plugin->file, plugin->id, 48000.0, 128);
    if (!inst) {
      std::println(stderr, "{}", inst.error());
      return 1;
    }
    if (const auto presets = (*inst)->presets(); !presets.empty()) (void)(*inst)->loadPreset(presets.front());
    for (int i = 0; i < 20; ++i) tormix::audio::runLoop(50);
    const std::string want = o.args.size() > 2 ? lower(o.args[2]) : "";
    for (const auto& prm : (*inst)->parameters())
      if (want.empty() || lower(prm.name).contains(want))
        std::println("{:>10} {:<32} {:<24} steps {:<4} flags {:#x}", prm.id, prm.name, prm.value, prm.steps, prm.flags);
    return 0;
  }
  if (sub != "list") return usage(), 2;
  plugins::Cache cache;
  if (!o.rescan) {
    cache = plugins::loadCache();
  }
  const auto before = cache;
  cache = plugins::scan(cache, {plugins::currentExecutable().string(), "plugins", "probe"},
                        [](const std::filesystem::path& f) { std::println(stderr, "reading {}", f.filename().string()); });
  if (cache != before) {
    if (auto saved = plugins::saveCache(cache); !saved)
      std::println(stderr, "{}", saved.error());
  }
  int shown = 0;
  for (const auto& p : plugins::all(cache)) {
    if (!o.all && !p.instrument()) continue;
    std::println("{:<28} {:<32} {:<24} {}", p.vendor.substr(0, 28), p.name, p.categories, p.version);
    ++shown;
  }
  for (const auto& f : cache.files)
    if (!f.error.empty()) std::println("{}: {}", f.file.filename().string(), f.error);
  std::println("{} {}", shown, o.all ? "plug-ins" : "instruments");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  auto opts = parseArgs(std::span(argv, static_cast<std::size_t>(argc)));
  if (!opts) {
    usage();
    return 2;
  }
  // Settings from before the rename, copied across once (as the app does), whatever the command.
  (void)tormix::platform::migratePrefs(tormix::platform::legacyPrefDir(), tormix::platform::prefDir());
  if (opts->command == "check") return cmdCheck();
  if (opts->command == "list") return cmdList(*opts);
  if (opts->command == "get") return cmdGet(*opts);
  if (opts->command == "set") return cmdSet(*opts);
  if (opts->command == "export") return cmdExport(*opts);
  if (opts->command == "import") return cmdImport(*opts);
  if (opts->command == "watch") return cmdWatch(*opts);
  if (opts->command == "meters") return cmdMeters(*opts);
  if (opts->command == "scenes" || opts->command == "scene") return cmdScenes(*opts);
  if (opts->command == "midi") return cmdMidi(*opts);
  if (opts->command == "audio") return cmdAudio(*opts);
  if (opts->command == "plugins") return cmdPlugins(*opts);
  if (opts->command == "scarlett") return cmdScarlett(*opts);
  if (opts->command == "quantum") return cmdQuantum(*opts);
  if (opts->command == "sysex") return cmdSysex(*opts);
  usage();
  return 2;
}
