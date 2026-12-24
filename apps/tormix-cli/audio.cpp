// tormix-cli audio and plugins: the sound outputs, a test tone, VST3 instruments.

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/devices.hpp"
#include "tormix/audio/instrument.hpp"
#include "tormix/audio/offline.hpp"
#include "tormix/audio/output.hpp"
#include "tormix/audio/plugins.hpp"
#include "tormix/audio/preset_info.hpp"
#include "tormix/audio/rack.hpp"
#include "tormix/audio/tone.hpp"
#include "tormix/backends/registry.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/text.hpp"
#include "cli.hpp"

namespace tormix::cli {

using namespace std::chrono_literals;
using platform::lower;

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

namespace {

// ---------- plugins ----------

}  // namespace

std::optional<tormix::audio::plugins::Plugin> findInstrument(const std::string& name) {
  namespace plugins = tormix::audio::plugins;
  return plugins::findInstrument(plugins::loadCache(), name);
}

namespace {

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

}  // namespace

int cmdPlugins(const Options& o) {
  namespace plugins = tormix::audio::plugins;
  const std::string sub = o.args.empty() ? "list" : o.args[0];
  if (sub == "probe") {
    // The child process of a scan: loads one file, prints what's in it.
    if (o.args.size() != 2) return usage(), 2;
    auto found = plugins::probe(o.args[1]);
    if (!found) {
      std::println("{}", plugins::probeOutput(found.error()));
      return 1;
    }
    std::println("{}", plugins::probeOutput(plugins::toJson(*found)));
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

}  // namespace tormix::cli
