// tormix-cli midi: ports, monitor, routes, patches, rigs, Cubase and the INTEGRA-7.

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tormix/audio/instrument.hpp"
#include "tormix/audio/output.hpp"
#include "tormix/audio/plugins.hpp"
#include "tormix/audio/rack.hpp"
#include "tormix/midi/backups.hpp"
#include "tormix/midi/cubase.hpp"
#include "tormix/midi/engine.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/rig_transfer.hpp"
#include "tormix/midi/screen.hpp"
#include "tormix/midi/sound_files.hpp"
#include "tormix/midi/sound_import.hpp"
#include "tormix/midi/sysex.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"
#include "cli.hpp"

namespace tormix::cli {

using namespace std::chrono_literals;
using platform::lower;

namespace {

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
  if (found.size() == 1) return found.front();
  if (found.empty()) {
    std::println(stderr, "no MIDI {} matches '{}'", what, text);
  } else {
    std::println(stderr, "'{}' matches several MIDI {}s:", text, what);
    for (const auto& r : found) std::println(stderr, "  {}", r.label());
  }
  return std::nullopt;
}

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

}  // namespace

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

namespace {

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
      engine.setInstrumentSend({});  // the rack goes before the engine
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
    if (const auto r = std::from_chars(a.data(), a.data() + a.size(), v, 16); r.ec != std::errc{} || r.ptr != a.data() + a.size() || v > 0xFF) {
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
  const auto t = makeRigTransfer(std::move(*rig), file.parent_path(), ports.inputs(), ports.outputs());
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

}  // namespace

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

}  // namespace tormix::cli
