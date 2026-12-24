// The commands for the mixers' backends: list, get, set, export, import, watch, scenes, meters.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "tormix/backends/registry.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/processes.hpp"
#include "tormix/platform/text.hpp"
#include "cli.hpp"

namespace tormix::cli {

using namespace std::chrono_literals;
using platform::lower;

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

namespace {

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

}  // namespace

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

namespace {

// ---------- set ----------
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

}  // namespace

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
    if (!v || !(*v >= 0.0f && *v <= 1.0f)) {  // also not a number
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

}  // namespace tormix::cli
