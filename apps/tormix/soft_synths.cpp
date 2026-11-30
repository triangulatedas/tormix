#include "soft_synths.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <iterator>

#include <imgui.h>

#include "tormix/platform/paths.hpp"
#include "ui_common.hpp"
#ifdef __APPLE__
#include "mac_app.hpp"
#endif

namespace tormix::desktop {

namespace {

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::filesystem::path cacheFile() { return platform::prefDir() / "plugins.json"; }

// "Steinberg Media Technologies" -> "Steinberg"; short enough for lists.
std::string shortVendor(std::string v) {
  for (const char* tail : {" Media Technologies", " Corporation", " Audio Software", " GmbH", " Inc.", " Ltd"})
    if (v.ends_with(tail)) v.resize(v.size() - std::string_view(tail).size());
  return v;
}

std::string pairLabel(const AudioPair& p) {
  const auto numbers = std::format("{}/{}", p.first + 1, p.first + 2);
  return p.name.empty() || p.name.contains(numbers) ? std::format("USB {}", numbers) : std::format("{}  (USB {})", p.name, numbers);
}

}  // namespace

SoftSynths::SoftSynths(std::filesystem::path rigFolder, bool enabled) : rigFolder_(std::move(rigFolder)), enabled_(enabled) {}

SoftSynths::~SoftSynths() {
  for (auto& [id, w] : editors_) {
    if (auto* inst = rack_.instrument(id)) inst->closeEditor();
#ifdef __APPLE__
    closePluginWindow(w);
#endif
  }
  editors_.clear();
}

void SoftSynths::detach(midi::Engine& engine) {
  engine.setInstrumentSend({});
  attached_ = false;
}

std::string SoftSynths::specKey(const midi::SoftInstrument& si) { return si.file + "|" + si.pluginId; }

void SoftSynths::update(const midi::Rig& rig, midi::Engine& engine, const AudioTarget& target, bool paused) {
  if (!enabled_) return;
#ifdef __APPLE__
  for (auto* w : std::exchange(closed_, {})) freePluginWindow(w);
#endif
  if (!attached_) {
    engine.setInstrumentSend([this](const std::string& id, const midi::Message& m) { rack_.send(id, m.bytes); });
    attached_ = true;
  }
  if (paused != wasPaused_) {
    wasPaused_ = paused;
    if (!rig.instruments.empty())
      status_ = paused ? "A DAW is running: software instruments let go of the audio interface" : "Software instruments play again";
  }
  rack_.idle();
  // Unload what the rig no longer has.
  for (const auto& id : rack_.ids())
    if (!rig.instrument(id)) {
      closeEditor(id);
      forgetSounds(id);
      rack_.remove(id);
    }
  std::erase_if(failed_, [&](const auto& f) { return !rig.instrument(f.first); });

  const bool want = !paused && !rig.instruments.empty();
  if (!want) {
    if (rack_.output().isOpen()) rack_.close();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  // The user's device, else the interface whose mixer Tormix shows, else the system output.
  const audio::Output::Settings wanted{rig.audio.device.empty() ? target.device : rig.audio.device,
                                       static_cast<unsigned>(std::max(16, rig.audio.bufferFrames))};
  if (rack_.output().isOpen() && wanted != opened_) {
    rack_.close();  // opened again below with the new settings
    retryAudioAt_ = {};
  }
  if (!rack_.output().isOpen()) {
    if (now < retryAudioAt_) return;
    opened_ = wanted;
    if (auto r = rack_.open(wanted); !r) {
      audioError_ = r.error();
      retryAudioAt_ = now + std::chrono::seconds(5);
      return;
    }
    audioError_.clear();
    device_ = rack_.output().device();
    // Plug-ins are set up for one rate and buffer: at others, load them again (their sound
    // is saved first and loaded back).
    if ((loadedRate_ && loadedRate_ != rack_.output().rate()) || (loadedFrames_ && loadedFrames_ != rack_.output().bufferFrames())) {
      for (const auto& id : rack_.ids()) {
        closeEditor(id);
        const auto file = rigFolder_ / "Plugins" / (id + ".vstpreset");
        if (rack_.saveState(id, file)) reloadState_[id] = file;
        forgetSounds(id);
        rack_.remove(id);
      }
      failed_.clear();
    }
    loadedRate_ = rack_.output().rate();
    loadedFrames_ = rack_.output().bufferFrames();
  }
  for (const auto& si : rig.instruments) {
    if (rack_.has(si.id)) {
      rack_.setPair(si.id, si.outputPair);
      continue;
    }
    const auto key = specKey(si);
    if (auto f = failed_.find(si.id); f != failed_.end() && f->second.key == key) continue;
    audio::Rack::Spec spec{si.id, si.file, si.pluginId, si.outputPair,
                           si.state.empty() ? std::filesystem::path{} : rigFolder_ / si.state, si.preset};
    if (auto s = reloadState_.find(si.id); s != reloadState_.end()) {
      spec.state = s->second;  // as it was a moment ago
      reloadState_.erase(s);
    }
    forgetSounds(si.id);
    const auto r = rack_.add(spec);
    if (!rack_.has(si.id)) {
      failed_[si.id] = {key, r.error()};
      status_ = std::format("{}: {}", si.name, r.error());
    } else {
      failed_.erase(si.id);
      engine.instrumentReady(si.id);  // its tracks' program, volume and pan
      status_ = r ? std::format("{} loaded", si.name) : std::format("{} loaded, but {}", si.name, r.error());
    }
    break;  // one per frame: loading takes a moment
  }
}

bool SoftSynths::saveStates(midi::Rig& rig) {
  bool changed = false;
  for (auto& si : rig.instruments) {
    if (!rack_.has(si.id)) continue;
    const std::string rel = "Plugins/" + si.id + ".vstpreset";
    if (auto r = rack_.saveState(si.id, rigFolder_ / rel); !r) {
      status_ = std::format("{}: {}", si.name, r.error());
      continue;
    }
    if (si.state != rel) {
      si.state = rel;
      changed = true;
    }
  }
  return changed;
}

std::string SoftSynths::problem(const std::string& id) const {
  if (!enabled_) return "Audio is off in this window";
  if (auto f = failed_.find(id); f != failed_.end()) return f->second.error;
  if (wasPaused_) return "Paused: a DAW has the audio interface";
  if (!audioError_.empty()) return audioError_;
  if (!rack_.has(id)) return "Loading...";
  return "";
}

std::string SoftSynths::audioText() const {
  if (!enabled_) return "Audio off";
  if (wasPaused_) return "Audio released for the DAW";
  if (!audioError_.empty()) return audioError_;
  const auto& o = rack_.output();
  if (!o.isOpen()) return "Audio not in use";
  return std::format("{} · {:.0f} kHz · buffer {} · {:.1f} ms", o.device(), o.rate() / 1000.0, o.bufferFrames(), o.latencyMs());
}

void SoftSynths::startScan(bool rescan) {
  {
    std::lock_guard lock(scanMutex_);
    if (scanning_) return;
    scanning_ = true;
    scannedOnce_ = true;
    scanStatus_ = "Looking for plug-ins...";
  }
  scanThread_ = std::jthread([this, rescan] {
    namespace plugins = audio::plugins;
    plugins::Cache cache;
    if (!rescan)
      if (std::ifstream in(cacheFile()); in) {
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        if (auto c = plugins::cacheFromJson(text)) cache = std::move(*c);
      }
    const auto before = cache;
    // Each file in a process of its own: a plug-in that crashes can't take Tormix with it.
    cache = plugins::scan(cache, {plugins::currentExecutable().string(), "--probe-plugin"}, [this](const std::filesystem::path& f) {
      std::lock_guard lock(scanMutex_);
      scanStatus_ = std::format("Reading {}...", f.stem().string());
    });
    if (cache != before) {
      std::error_code ec;
      std::filesystem::create_directories(cacheFile().parent_path(), ec);
      std::ofstream(cacheFile()) << plugins::toJson(cache);
    }
    std::vector<plugins::Plugin> found;
    for (auto& p : plugins::all(cache))
      if (p.instrument()) found.push_back(std::move(p));
    int failed = 0;
    for (const auto& f : cache.files) failed += f.error.empty() ? 0 : 1;
    std::lock_guard lock(scanMutex_);
    scanned_ = std::move(found);
    scanning_ = false;
    scanStatus_ = failed ? std::format("{} plug-in file{} couldn't be read", failed, failed == 1 ? "" : "s") : "";
  });
}

bool SoftSynths::pairCombo(const char* id, int& first, const AudioTarget& target, float width) {
  std::vector<AudioPair> pairs = target.pairs;
  if (pairs.empty())
    for (int f = 0; f < 16; f += 2) pairs.push_back({f, {}, true, {}});
  const auto cur = std::ranges::find(pairs, first, &AudioPair::first);
  const std::string label = cur != pairs.end() ? pairLabel(*cur) : std::format("USB {}/{}", first + 1, first + 2);
  bool changed = false;
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(id, label.c_str())) {
    for (const auto& p : pairs) {
      ImGui::BeginDisabled(!p.usable);
      if (ImGui::Selectable(pairLabel(p).c_str(), p.first == first) && p.usable) {
        first = p.first;
        changed = true;
      }
      ImGui::EndDisabled();
      if (!p.usable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", p.why.c_str());
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Where it plays: a pair of the interface's USB playback channels,\n"
                      "a strip in the mixer view (fader, sends, meters)");
  if (cur != pairs.end() && !cur->usable) {
    ImGui::SameLine();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "not heard");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", cur->why.c_str());
  }
  return changed;
}

std::optional<midi::SoftInstrument> SoftSynths::drawAddWindow(bool* open, const midi::Rig& rig, const AudioTarget& target) {
  if (!scannedOnce_) startScan(false);
  ImGui::SetNextWindowSize(ImVec2(720, 460), ImGuiCond_Appearing);
  if (!ImGui::Begin("Add a software instrument", open, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return std::nullopt;
  }
  std::optional<midi::SoftInstrument> result;
  std::vector<audio::plugins::Plugin> list;
  bool scanning = false;
  std::string scanStatus;
  {
    std::lock_guard lock(scanMutex_);
    list = scanned_;
    scanning = scanning_;
    scanStatus = scanStatus_;
  }
  // Left: the instruments found on this computer.
  ImGui::BeginChild("##found", ImVec2(300, 0));
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##search", "Search instrument or maker", search_.data(), search_.size());
  ImGui::BeginChild("##list", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 1.6f), ImGuiChildFlags_Borders);
  const auto want = lower(search_.data());
  std::string vendor = "\x01";
  for (const auto& p : list) {
    const auto v = shortVendor(p.vendor);
    if (!want.empty() && !lower(p.name + " " + v).contains(want)) continue;
    if (v != vendor) {
      vendor = v;
      ImGui::TextDisabled("%s", vendor.c_str());
    }
    ImGui::PushID(p.id.c_str());
    if (ImGui::Selectable(("   " + p.name).c_str(), chosen_ && chosen_->id == p.id)) chosen_ = p;
    ImGui::PopID();
  }
  if (list.empty()) ImGui::TextDisabled(scanning ? "Looking..." : "No VST3 instruments found");
  ImGui::EndChild();
  ImGui::BeginDisabled(scanning);
  if (ImGui::Button(scanning ? "Looking for plug-ins..." : "Look again", ImVec2(-FLT_MIN, 0))) startScan(true);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Reads every VST3 plug-in on this Mac again (each in a process of its own,\n"
                      "so one that crashes can't take Tormix with it)");
  ImGui::EndChild();
  ImGui::SameLine();

  // Right: the chosen one.
  ImGui::BeginChild("##chosen", ImVec2(0, 0));
  if (!scanStatus.empty()) ImGui::TextDisabled("%s", scanStatus.c_str());
  if (!chosen_) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Pick an instrument on the left. It plays into a pair of the audio interface's USB channels, "
                        "a strip in the mixer view; tracks then pick it as their output, like a sound module.");
    ImGui::PopTextWrapPos();
  } else {
    const auto& p = *chosen_;
    ImGui::TextUnformatted(p.name.c_str());
    ImGui::TextDisabled("%s · %s · version %s", shortVendor(p.vendor).c_str(), p.categories.c_str(), p.version.c_str());
    ImGui::Spacing();
    if (addPair_ < 0) {
      // 3/4 when it can be heard, else the first that can.
      addPair_ = 2;
      if (!target.pairs.empty()) {
        const auto it = std::ranges::find(target.pairs, 2, &AudioPair::first);
        if (it == target.pairs.end() || !it->usable) {
          const auto u = std::ranges::find_if(target.pairs, &AudioPair::usable);
          addPair_ = u != target.pairs.end() ? u->first : 0;
        }
      }
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Plays into");
    ImGui::SameLine(90);
    pairCombo("##pair", addPair_, target, 260);
    ImGui::Spacing();
    if (ImGui::Button("Add", ImVec2(120, 0))) {
      midi::SoftInstrument si{midi::instrumentId(p.name, rig.instruments), p.name, p.id, p.name, p.vendor, p.file.string(),
                              addPair_, {}, {}};
      // Two of the same: "The Grand 3 2".
      if (std::ranges::any_of(rig.instruments, [&](const auto& i) { return i.name == si.name; }))
        si.name = std::format("{} {}", p.name, std::ranges::count_if(rig.instruments, [&](const auto& i) { return i.pluginId == p.id; }) + 1);
      result = std::move(si);
      chosen_.reset();
      *open = false;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Then pick it as a track's output.");
  }
  ImGui::EndChild();
  ImGui::End();
  return result;
}

std::optional<std::string> SoftSynths::drawList(midi::Rig& rig, const AudioTarget& target, bool* changed) {
  std::optional<std::string> remove;
  if (drawAudioSettings(rig, target)) *changed = true;
  for (auto& si : rig.instruments) {
    ImGui::PushID(si.id.c_str());
    ImGui::Separator();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(si.name.c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s by %s\n%s", si.pluginName.c_str(), shortVendor(si.vendor).c_str(), si.file.c_str());
    ImGui::SameLine(180);
    if (pairCombo("##pair", si.outputPair, target, 220)) *changed = true;
    ImGui::SameLine();
    auto* inst = rack_.instrument(si.id);
    ImGui::BeginDisabled(!inst);
    if (ImGui::Button("Sound...")) openEditor(si);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Opens %s's own window", si.name.c_str());
    ImGui::SameLine();
    if (inst && ImGui::Button("Preset")) ImGui::OpenPopup("##presets");
    if (ImGui::BeginPopup("##presets")) {
      if (presetItems(si)) *changed = true;
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove")) remove = si.id;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Unloads it; tracks that played it get no output");
    if (const auto why = problem(si.id); !why.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", why.c_str());
    ImGui::PopID();
  }
  return remove;
}

const midi::InstrumentProfile* SoftSynths::soundList(const std::string& id, int channel) {
  const auto* inst = rack_.instrument(id);
  if (!inst || channel < 1 || channel > 16) return nullptr;
  auto& s = soundLists_[{id, channel}];
  if (s.version == inst->programsVersion() && s.version != 0) return s.profile ? &*s.profile : nullptr;
  s.version = inst->programsVersion();
  s.profile.reset();
  const auto& programs = inst->programs(channel - 1);
  if (programs.empty()) return nullptr;
  midi::InstrumentProfile p;
  p.id = "plugin:" + id;
  p.name = programs.list.empty() ? inst->name() : std::format("{}: {}", inst->name(), programs.list);
  p.manufacturer = inst->vendor();
  // Past 128 sounds, bank select MSB picks the next 128 (Instrument reads it that way).
  const bool banks = programs.programs.size() > 128;
  p.bank = banks ? midi::InstrumentProfile::Bank::Msb : midi::InstrumentProfile::Bank::None;
  for (std::size_t i = 0; i < programs.programs.size(); ++i) {
    const auto& prog = programs.programs[i];
    p.patches.push_back({banks ? static_cast<int>(i / 128) : -1, -1, static_cast<int>(i % 128), prog.name, prog.category, {}, false});
  }
  s.profile = std::move(p);
  return &*s.profile;
}

bool SoftSynths::takesProgramChange(const std::string& id, int channel) const {
  const auto* inst = rack_.instrument(id);
  return inst && channel >= 1 && channel <= 16 && inst->currentProgram(channel - 1) >= 0;
}

bool SoftSynths::drawAudioSettings(midi::Rig& rig, const AudioTarget& target) {
  bool changed = false;
  constexpr float kLabel = 90.0f;
  auto label = [](const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(kLabel);
  };
  ImGui::PushID("audio");

  // Device: the interface whose mixer Tormix shows, unless the user picked another.
  label("Plays on");
  const std::string automatic =
      target.device.empty() ? std::string("The Mac's sound output") : std::format("{} (the mixer's)", target.device);
  ImGui::SetNextItemWidth(320);
  if (ImGui::BeginCombo("##device", rig.audio.device.empty() ? automatic.c_str() : rig.audio.device.c_str())) {
    if (ImGui::IsWindowAppearing()) devices_ = audio::outputDevices();
    if (ImGui::Selectable(automatic.c_str(), rig.audio.device.empty()) && !rig.audio.device.empty()) {
      rig.audio.device.clear();
      changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Follows the audio interface shown in the mixer view");
    ImGui::Separator();
    for (const auto& d : devices_) {
      const auto text = std::format("{}   {} outputs{}", d.name, d.outputs, d.isDefault ? ", the Mac's output" : "");
      if (ImGui::Selectable(text.c_str(), rig.audio.device == d.name) && rig.audio.device != d.name) {
        rig.audio.device = d.name;
        changed = true;
      }
    }
    if (devices_.empty()) ImGui::TextDisabled("No audio outputs found");
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The audio device the software instruments play into.\n"
                      "Tormix uses it at the rate it already runs at (set in Universal Control or the DAW)");

  // Buffer: how many samples the audio thread makes at a time.
  label("Buffer");
  static constexpr std::array kFrames{64, 128, 256, 512};
  const unsigned rate = rack_.output().isOpen() ? rack_.output().rate() : 48000;
  for (std::size_t i = 0; i < kFrames.size(); ++i) {
    if (i > 0) ImGui::SameLine(0, 1);
    const auto pos = i == 0 ? ui::Seg::First : i + 1 == kFrames.size() ? ui::Seg::Last : ui::Seg::Middle;
    if (ui::segment(std::to_string(kFrames[i]).c_str(), rig.audio.bufferFrames == kFrames[i], kNeutralOn, pos) &&
        rig.audio.bufferFrames != kFrames[i]) {
      rig.audio.bufferFrames = kFrames[i];
      changed = true;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%d samples: %.1f ms a block at %.0f kHz\n%s\nChanging it reloads the instruments (a moment of silence)",
                        kFrames[i], 1000.0 * kFrames[i] / rate, rate / 1000.0,
                        kFrames[i] <= 64    ? "Plays soonest; needs the most from the computer"
                        : kFrames[i] <= 128 ? "Quick, and safe for most instruments (the default)"
                                            : "Safer for heavy instruments; a little later to sound");
  }

  // What it does now.
  label("Now");
  auto& out = rack_.output();
  if (!out.isOpen()) {
    ImGui::TextDisabled("%s", audioText().c_str());
  } else {
    // The busiest block of the last second, so short peaks stay visible.
    const auto now = std::chrono::steady_clock::now();
    if (now - peakAt_ > std::chrono::seconds(1)) {
      shownPeak_ = rack_.takePeakLoad();
      peakAt_ = now;
    }
    const float load = out.load();
    ImGui::Text("%.0f kHz · %.1f ms", out.rate() / 1000.0, out.latencyMs());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s at %u Hz, %u-sample blocks.\nFrom a key press to the sound leaving the interface: about %.1f ms",
                        out.device().c_str(), out.rate(), out.bufferFrames(), out.latencyMs());
    ImGui::SameLine(0, 16);
    const ImU32 color = shownPeak_ >= 0.9f ? theme::kMeterRed : shownPeak_ >= 0.6f ? theme::kMeterYellow : theme::kMeterGreen;
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, color);
    ImGui::ProgressBar(std::clamp(load, 0.0f, 1.0f), ImVec2(90, 0), std::format("CPU {:.0f}%", 100.0f * load).c_str());
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How busy the audio thread is: the time it takes to make a block, of the time the block lasts.\n"
                        "Busiest block in the last second: %.0f%%. Near 100%% it clicks: choose a larger buffer.",
                        100.0f * shownPeak_);
    ImGui::SameLine(0, 16);
    const auto late = out.underruns();
    if (late == 0) {
      ImGui::TextDisabled("no late blocks");
    } else {
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%llu late block%s",
                         static_cast<unsigned long long>(late), late == 1 ? "" : "s");
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Blocks that weren't ready in time since the audio started (each one a click).\n"
                        "If they keep coming, choose a larger buffer.");
  }
  ImGui::PopID();
  return changed;
}

bool SoftSynths::presetItems(midi::SoftInstrument& si) {
  auto* inst = rack_.instrument(si.id);
  const auto presets = inst ? inst->presets() : std::vector<std::filesystem::path>{};
  bool changed = false;
  std::string folder = "\x01";
  for (const auto& p : presets) {
    // Grouped by their folders: "01 Yamaha C7 / Player".
    const auto rel = p.parent_path().filename().string();
    if (rel != folder) {
      folder = rel;
      const auto up = p.parent_path().parent_path().filename().string();
      ImGui::TextDisabled("%s", (up == si.pluginName || up.empty() ? rel : up + " / " + rel).c_str());
    }
    ImGui::PushID(p.string().c_str());
    if (ImGui::Selectable(("   " + p.stem().string()).c_str(), si.preset == p.string())) {
      if (auto r = inst->loadPreset(p); r) {
        si.preset = p.string();
        statesChanged_ = true;  // its sound changed: saved with the rig
        changed = true;
      } else {
        status_ = r.error();
      }
    }
    ImGui::PopID();
  }
  if (presets.empty()) ImGui::TextDisabled(inst ? "No presets found: use its own window" : "Not loaded");
  return changed;
}

void SoftSynths::openEditor(const midi::SoftInstrument& si) {
#ifdef __APPLE__
  if (auto it = editors_.find(si.id); it != editors_.end()) {
    raisePluginWindow(it->second);
    return;
  }
  auto* inst = rack_.instrument(si.id);
  if (!inst) return;
  const std::string id = si.id;
  PluginWindow* w = openPluginWindow(
      si.name, 800, 500, false,
      [this, id] {
        // The user closed it: detach the plug-in now, while its view still exists.
        if (auto* i = rack_.instrument(id)) i->closeEditor();
        statesChanged_ = true;
        if (auto e = editors_.find(id); e != editors_.end()) {
          closed_.push_back(e->second);  // freed in update(): the window is still closing now
          editors_.erase(e);
        }
      },
      [this, id](int width, int height) {
        auto e = editors_.find(id);
        auto* i = rack_.instrument(id);
        if (e == editors_.end() || !i) return;
        const auto s = i->resizeEditor({width, height});
        if (s.width != width || s.height != height) resizePluginWindow(e->second, s.width, s.height);
      });
  editors_[id] = w;
  auto size = inst->openEditor(pluginWindowView(w), [this, id](audio::Instrument::Size s) {
    if (auto e = editors_.find(id); e != editors_.end()) resizePluginWindow(e->second, s.width, s.height);
  });
  if (!size) {
    status_ = size.error();
    closePluginWindow(w);
    editors_.erase(id);
    return;
  }
  resizePluginWindow(w, size->width, size->height);
#else
  status_ = std::format("{}'s own window: not on this system yet", si.name);
#endif
}

void SoftSynths::closeEditor(const std::string& id) {
  auto it = editors_.find(id);
  if (it == editors_.end()) return;
  if (auto* inst = rack_.instrument(id)) inst->closeEditor();
#ifdef __APPLE__
  closePluginWindow(it->second);
#endif
  editors_.erase(it);
}

}  // namespace tormix::desktop
