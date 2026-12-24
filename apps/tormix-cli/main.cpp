// tormix-cli: command-line front end for Tormix: the mixers' backends, MIDI, audio, plug-ins
// and the Scarlett. `tormix-cli --help` lists the commands and options (usage() below is the
// one list, so it can't drift from a copy here).

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <print>
#include <span>
#include <string>

#include "tormix/platform/paths.hpp"
#include "tormix/version.hpp"
#include "cli.hpp"

namespace tormix::cli {

volatile std::sig_atomic_t gStop = 0;

void usage() {
  std::println(stderr,
               "usage: tormix-cli [--version] <check|list|get|set|export|import|watch|meters|scenes|scene|midi|audio|plugins|scarlett|quantum|sysex> [args] [--backend quantum|scarlett2|flow8|mock|system:DEVICE] [--host H] [--port P]\n"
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

namespace {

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

}  // namespace

}  // namespace tormix::cli

int main(int argc, char** argv) {
  using namespace tormix::cli;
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
