// tormix-cli scarlett, quantum and sysex: straight to an interface or a device.

#ifdef __linux__
#include <unistd.h>
#endif

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tormix/backends/registry.hpp"
#include "tormix/midi/backups.hpp"
#include "tormix/midi/ports.hpp"
#include "tormix/midi/sound_import.hpp"
#include "tormix/midi/sysex.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/processes.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/quantum/pipewire_pairs.hpp"
#include "tormix/quantum/usb.hpp"
#include "tormix/scarlett2/client.hpp"
#include "cli.hpp"

namespace tormix::cli {

using namespace std::chrono_literals;

namespace {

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

}  // namespace

int cmdScarlett(const Options& o) {
  const std::string sub = o.args.empty() ? "" : o.args[0];
  if (sub == "probe") return cmdScarlettProbe(o);
  return usage(), 2;
}

namespace {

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
    std::println("  {:<18} {}", qu::globalName(g.id), qu::globalValueText(g, mixes, *layout));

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
        line += std::format("  {} {:.0f}", i + 1, tormix::platform::gainToDb(static_cast<double>(v)));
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
    const auto runtime = tormix::platform::runtimeDir();
    if (runtime.empty()) {
      std::println(stderr, "XDG_RUNTIME_DIR isn't set: run it as the logged-in user");
      return 1;
    }
    file = runtime / "tormix" / std::format("quantum-pairs-{}.conf", dev->serial.empty() ? "0" : dev->serial);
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

}  // namespace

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

}  // namespace tormix::cli
