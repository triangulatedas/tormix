#include "soft_synths.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <set>

#include <SDL3/SDL_opengl.h>
#include <imgui.h>

#include "tormix/audio/soft_mixer.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"

#include "about.hpp"
#include "screenshot.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"
#include "platform_shell.hpp"
#include "plugin_window.hpp"

namespace tormix::desktop {

namespace {

using platform::lower;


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
#ifdef TORMIX_HAS_PLUGIN_WINDOWS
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

void SoftSynths::setRecorder(audio::AudioTape* tape, bool needed) {
  recorderNeeded_ = needed && tape;
  if (tape != recorder_) {
    recorder_ = tape;
    rack_.setTap(tape);
    if (tape && rack_.output().isOpen()) tape->setStream(rack_.output().rate(), rack_.output().throughMs() / 1000.0);
  }
}

void SoftSynths::update(const midi::Rig& rig, midi::Engine& engine, const AudioTarget& target, bool paused) {
  if (!enabled_) return;
#ifdef TORMIX_HAS_PLUGIN_WINDOWS
  for (auto* w : std::exchange(closed_, {})) freePluginWindow(w);
#endif
  takePictures();
  // Pictures taken (here or on a capture thread): load them again.
  for (const auto& pluginId : picturesReady_->take())
    if (auto pic = pictures_.find(pluginId); pic != pictures_.end()) {
      if (pic->second.texture) {
        const GLuint gl = pic->second.texture;
        glDeleteTextures(1, &gl);
      }
      pictures_.erase(pic);
    }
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
  rack_.setLevelDb(rig.audio.levelDb);
  // The latency limit and the buffer, for the software mixers of plain interfaces too.
  audio::mixers::setLatencyLimit(rig.audio.latencyLimitMs);
  audio::mixers::setPlayAnyway(rig.audio.playAnyway);
  audio::mixers::setBufferFrames(static_cast<unsigned>(std::max(16, rig.audio.bufferFrames)));
  // Unload what the rig no longer has.
  for (const auto& id : rack_.ids())
    if (!rig.instrument(id)) {
      closeEditor(id);
      forgetSounds(id);
      rack_.remove(id);
    }
  std::erase_if(failed_, [&](const auto& f) { return !rig.instrument(f.first); });

  const bool want = !paused && (!rig.instruments.empty() || recorderNeeded_);
  if (!want) {
    if (rack_.output().isOpen()) rack_.close();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  // The user's device, else the interface whose mixer Tormix shows, else the system output.
  // Its inputs: for the recorder, and for a software mixer on that device (docs/INTERFACES.md).
  if (!rig.audio.device.empty() && now >= chosenCheckAt_) {
    chosenCheckAt_ = now + std::chrono::seconds(2);
#if defined(__linux__)
    // PipeWire's devices, a few milliseconds (systemDevicePresent() can't tell there yet).
    const bool missing = !audio::findSystemDevice(rig.audio.device);
#else
    const bool missing = !audio::systemDevicePresent(rig.audio.device);
#endif
    if (missing != chosenMissing_ && !target.device.empty())
      status_ = missing ? std::format("{} isn't connected: the instruments play on {}", rig.audio.device, target.device)
                        : std::format("{} is back: the instruments play there", rig.audio.device);
    chosenMissing_ = missing;
  }
  const bool useChosen = !rig.audio.device.empty() && !(chosenMissing_ && !target.device.empty());
  const std::string deviceSetting = useChosen ? rig.audio.device : target.device;
  const audio::Output::Settings wanted{deviceSetting, static_cast<unsigned>(std::max(16, rig.audio.bufferFrames)),
                                       recorderNeeded_ || audio::mixers::wantsInputs(deviceSetting)};
  if (rack_.output().isOpen() && wanted != opened_) {
    rack_.close();  // opened again below with the new settings
    retryAudioAt_ = {};
  }
  // The device's rate changed under the stream (Audio MIDI Setup, another app): opened again
  // at the new one, and the plug-ins with it (below). Looked at every two seconds.
  if (rack_.output().isOpen() && now >= rateCheckAt_) {
    rateCheckAt_ = now + std::chrono::seconds(2);
    if (const auto d = audio::findSystemDevice(rack_.output().device()); d && d->rate > 0 && d->rate != rack_.output().rate()) {
      status_ = std::format("{} now runs at {} Hz: the instruments follow", d->name, d->rate);
      rack_.close();
      retryAudioAt_ = {};
    }
  }
  if (!rack_.output().isOpen()) {
    // Another device chosen while the last one couldn't open (gone, switched off): tried at
    // once, not at the next retry.
    if (wanted != opened_) retryAudioAt_ = {};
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
    latency_ = audio::latencyOf(rack_.output().device(), rack_.output().bufferFrames());
    if (latency_.outputMs <= 0)  // the system can't tell (Windows): the open stream's figures
      latency_ = {.outputMs = rack_.output().latencyMs(), .inputMs = rack_.output().throughMs() - rack_.output().latencyMs()};
    if (recorder_) recorder_->setStream(rack_.output().rate(), rack_.output().throughMs() / 1000.0);
  }
  rack_.syncMixer();
  // Too slow to play: the instruments are switched off, unless the user lets this device play anyway.
  overLimit_ = rig.audio.latencyLimitMs > 0 && latency_.outputMs > rig.audio.latencyLimitMs &&
               !std::ranges::contains(rig.audio.playAnyway, rack_.output().device());
  limitMs_ = rig.audio.latencyLimitMs;
  rack_.setInstrumentsOn(!overLimit_);
  const int outs = rack_.output().channels();
  for (const auto& si : rig.instruments) {
    if (rack_.has(si.id)) {
      rack_.setPair(si.id, midi::playPair(si, outs));
      continue;
    }
    const auto key = specKey(si);
    if (auto f = failed_.find(si.id); f != failed_.end() && f->second.key == key) continue;
    audio::Rack::Spec spec{si.id, si.file, si.pluginId, midi::playPair(si, outs), midi::statePath(si, rigFolder_), si.preset};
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
      if (openOnLoad_.erase(si.id) > 0) openEditor(si);
      status_ = r ? std::format("{} loaded", si.name) : std::format("{} loaded, but {}", si.name, r.error());
    }
    break;  // one per frame: loading takes a moment
  }
}

std::expected<std::unique_ptr<audio::Instrument>, std::string> SoftSynths::loadOffline(const midi::SoftInstrument& si,
                                                                                       unsigned rate) {
  auto inst = audio::Instrument::load(si.file, si.pluginId, rate, 512, true);
  if (!inst) return std::unexpected(std::format("{}: {}", si.name, inst.error()));
  // Its sound: the playing one's as it is now, else the one saved, else its preset.
  std::error_code ec;
  std::filesystem::path sound;
  // The playing one's sound goes through a file of its own, removed however this ends.
  struct Temp {
    std::filesystem::path file;
    ~Temp() {
      std::error_code e;
      if (!file.empty()) std::filesystem::remove(file, e);
    }
  } temp;
  if (rack_.has(si.id)) {
    const auto tmp = std::filesystem::temp_directory_path(ec) / std::format("tormix-export-{}.vstpreset", si.id);
    if (rack_.saveState(si.id, tmp)) sound = temp.file = tmp;
  }
  if (const auto saved = midi::statePath(si, rigFolder_); sound.empty() && !saved.empty() && std::filesystem::exists(saved, ec)) sound = saved;
  if (sound.empty() && !si.preset.empty()) sound = si.preset;
  if (!sound.empty())
    if (auto r = (*inst)->loadPreset(sound); !r) return std::unexpected(std::format("{}: {}", si.name, r.error()));
  return inst;
}

void SoftSynths::unloadAll() {
  for (const auto& id : rack_.ids()) {
    closeEditor(id);
    forgetSounds(id);
    rack_.remove(id);
  }
  stateSounds_.clear();
  reloadState_.clear();
  failed_.clear();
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
    stateSounds_[si.id] = audio::stateSounds(rigFolder_ / rel);
    if (si.state != rel) {
      si.state = rel;
      changed = true;
    }
  }
  return changed;
}

std::string SoftSynths::stateName(const std::string& id, int channel) const {
  auto it = stateSounds_.find(id);
  if (it == stateSounds_.end()) {
    if (rigFolder_.empty()) return {};
    it = stateSounds_.emplace(id, audio::stateSounds(rigFolder_ / ("Plugins/" + id + ".vstpreset"))).first;
  }
  return it->second.forChannel(channel);
}

std::string SoftSynths::problem(const std::string& id) const {
  if (!enabled_) return "Audio is off in this window";
  if (auto f = failed_.find(id); f != failed_.end()) return f->second.error;
  if (wasPaused_) return "Paused: a DAW has the audio interface";
  if (!audioError_.empty()) return audioError_;
  if (!rack_.has(id)) return "Loading...";
  if (overLimit_ && rack_.output().isOpen()) return latencyText();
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

std::string SoftSynths::shortStatus() const {
  const auto& o = rack_.output();
  if (!enabled_) return {};
  if (wasPaused_) return "Audio: released for the DAW";
  if (!o.isOpen()) return audioError_.empty() ? std::string("Audio: off") : "Audio: " + audioError_;
  if (overLimit_) return "Audio: instruments off, the latency is too high";
  std::string text = std::format("Audio {:.1f} ms · CPU {:.0f}%", o.latencyMs(), 100.0f * std::clamp(o.load(), 0.0f, 1.0f));
  if (const auto late = o.underruns(); late > 0) text += std::format(" · {} late", late);
  return text;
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
    if (!rescan) cache = plugins::loadCache();
    const auto before = cache;
    // Each file in a process of its own: a plug-in that crashes can't take Tormix with it.
    cache = plugins::scan(cache, {plugins::currentExecutable().string(), "--probe-plugin"}, [this](const std::filesystem::path& f) {
      std::lock_guard lock(scanMutex_);
      scanStatus_ = std::format("Reading {}...", f.stem().string());
    });
    if (cache != before) {
      (void)plugins::saveCache(cache);  // read again next time if lost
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

namespace {
// The pairs to choose from, as menu items or a combo's rows: the target's (those it can't mix
// disabled, why on hover), or any of the first 16 outputs when it doesn't say. True when
// another one was chosen into `first`.
bool pairRows(int& first, const AudioTarget& target, bool menu) {
  std::vector<AudioPair> pairs = target.pairs;
  if (pairs.empty())
    for (int f = 0; f < 16; f += 2) pairs.push_back({f, {}, true, {}});
  bool changed = false;
  for (const auto& p : pairs) {
    ImGui::BeginDisabled(!p.usable);
    const bool picked = menu ? ImGui::MenuItem(pairLabel(p).c_str(), nullptr, p.first == first, p.usable)
                             : ImGui::Selectable(pairLabel(p).c_str(), p.first == first);
    if (picked && p.usable && p.first != first) {
      first = p.first;
      changed = true;
    }
    ImGui::EndDisabled();
    if (!p.usable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", p.why.c_str());
  }
  return changed;
}
}  // namespace

bool SoftSynths::pairItems(int& first, const AudioTarget& target) { return pairRows(first, target, true); }

std::string SoftSynths::pairName(int first, const AudioTarget& target) {
  const auto it = std::ranges::find(target.pairs, first, &AudioPair::first);
  return it != target.pairs.end() ? pairLabel(*it) : std::format("USB {}/{}", first + 1, first + 2);
}

bool SoftSynths::pairCombo(const char* id, int& first, const AudioTarget& target, float width) {
  const auto cur = std::ranges::find(target.pairs, first, &AudioPair::first);
  bool changed = false;
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(id, pairName(first, target).c_str())) {
    changed = pairRows(first, target, false);
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Where it plays: a pair of the interface's USB playback channels,\n"
                      "a strip in the mixer view (fader, sends, meters)");
  if (cur != target.pairs.end() && !cur->usable) {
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
    // By file too: a Windows plug-in through yabridge has the class ID of its Linux version.
    ImGui::PushID((p.id + p.file.string()).c_str());
    const bool picked = chosen_ && chosen_->id == p.id && chosen_->file == p.file;
    if (ImGui::Selectable(("   " + p.name + (p.windows ? "  (Windows)" : "")).c_str(), picked)) chosen_ = p;
    ImGui::PopID();
  }
  if (list.empty()) ImGui::TextDisabled(scanning ? "Looking..." : "No VST3 instruments found");
  ImGui::EndChild();
  ImGui::BeginDisabled(scanning);
  if (ImGui::Button(scanning ? "Looking for plug-ins..." : "Look again", ImVec2(-FLT_MIN, 0))) startScan(true);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Reads every VST3 plug-in on this computer again (each in a process of its own,\n"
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
    if (p.windows) ImGui::TextDisabled("The Windows version, through yabridge (Wine)");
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
  std::string automatic =
      target.device.empty() ? std::format("{} sound output", kComputers) : std::format("{} (the mixer's)", target.device);
  automatic[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(automatic[0])));  // "The Mac's ..."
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
      const auto text = std::format("{}   {} outputs{}", d.name, d.outputs, d.isDefault ? std::format(", {} output", kComputers) : std::string());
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

  // Which of its playback pairs Tormix's own sound arrives on (MidiView::instrumentsPair): the
  // interface's routing or mixer decides where that is heard, which Tormix can't see.
  label("Into");
  {
    const int channels = streamChannels();
    const int pair = !rig.instruments.empty() ? rig.instruments.front().outputPair : channels > 0 && channels < 4 ? 0 : 2;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(std::format("Playback {}/{}", pair + 1, pair + 2).c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", rig.instruments.empty()
                                  ? "Where the recorder's playback and the click arrive on the interface.\n"
                                    "Hear it by sending that pair to an output: in the interface's mixer\n"
                                    "(the Quantum: its USB channel) or its routing (the Scarlett: Routing page)."
                                  : "Where the first instrument plays, and with it the recorder's playback and\n"
                                    "the click; each instrument's own pair is under Instruments.");
  }

  // Buffer: how many samples the audio thread makes at a time.
  label("Buffer");
  static constexpr std::array kFrames{32, 64, 128, 256, 512};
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
                        kFrames[i] <= 32    ? "Plays soonest; needs the most from the computer, and not every interface takes it"
                        : kFrames[i] <= 64  ? "Plays very soon; needs a lot from the computer"
                        : kFrames[i] <= 128 ? "Quick, and safe for most instruments (the default)"
                                            : "Safer for heavy instruments; a little later to sound");
  }

  // Level: the instruments into the interface, to sit with the calibrated hardware.
  label("Level");
  float db = static_cast<float>(rig.audio.levelDb);
  ImGui::SetNextItemWidth(200);
  if (ImGui::SliderFloat("##level", &db, -24.0f, 0.0f, db >= 0.0f ? "0 dB (as the plug-ins make it)" : "%.0f dB", ImGuiSliderFlags_AlwaysClamp)) {
    rig.audio.levelDb = std::round(db);
    changed = true;
  }
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && rig.audio.levelDb != 0.0) {
    rig.audio.levelDb = 0.0;
    changed = true;
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("How loud every software instrument plays into the interface.\n"
                      "Plug-ins are made to peak near 0 dBFS; hardware calibrated to the rig peaks lower\n"
                      "(about -10 dBFS): -10 dB here puts them together. Recordings and the master export\n"
                      "hear it too. A track's volume (CC 7 = 100) still plays the plug-in as it is.  (double-click = 0 dB)");

  // The latency limit (docs/INTERFACES.md, "Latency"): above it, playing gets uncomfortable.
  label("Latency limit");
  {
    float limit = static_cast<float>(rig.audio.latencyLimitMs);
    ImGui::SetNextItemWidth(200);
    if (ImGui::SliderFloat("##limit", &limit, 0.0f, 50.0f, limit <= 0.0f ? "none" : "%.0f ms", ImGuiSliderFlags_AlwaysClamp)) {
      rig.audio.latencyLimitMs = std::round(limit);
      changed = true;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && rig.audio.latencyLimitMs != 20.0) {
      rig.audio.latencyLimitMs = 20.0;
      changed = true;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Above this, software instruments are switched off (from a key to its sound), and a\n"
                        "software mixer's inputs aren't heard through Tormix (from an input to the outputs):\n"
                        "late sound is hard to play with. They are still metered and recorded.\n"
                        "0 = no limit.  (double-click = 20 ms)");
  }
  if (rack_.output().isOpen() && latency_.outputMs > 0) {
    label("");
    const auto& dev = rack_.output().device();
    const bool over = rig.audio.latencyLimitMs > 0 && latency_.outputMs > rig.audio.latencyLimitMs;
    if (over) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Key to sound %.1f ms", latency_.outputMs);
    else ImGui::TextDisabled("Key to sound %.1f ms", latency_.outputMs);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s at %u samples: the driver's output latency and safety offset plus a block.\n"
                        "Input to output (a software mixer): %.1f ms",
                        dev.c_str(), rack_.output().bufferFrames(), latency_.throughMs());
    ImGui::SameLine(0, 16);
    ImGui::TextDisabled("input to output %.1f ms", latency_.throughMs());
    if (over || std::ranges::contains(rig.audio.playAnyway, dev)) {
      ImGui::SameLine(0, 16);
      bool anyway = std::ranges::contains(rig.audio.playAnyway, dev);
      if (ImGui::Checkbox("Play anyway##anyway", &anyway)) {
        if (anyway) rig.audio.playAnyway.push_back(dev);
        else std::erase(rig.audio.playAnyway, dev);
        changed = true;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Play the software instruments on %s even though it is slower than the limit", dev.c_str());
    }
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

std::expected<void, std::string> SoftSynths::loadSound(const std::string& id, const std::filesystem::path& file) {
  auto* inst = rack_.instrument(id);
  if (!inst) return std::unexpected(std::format("{} is not loaded", id));
  auto r = inst->loadPreset(file);
  if (r) stateSounds_[id] = audio::stateSounds(file);  // the sound it holds now
  return r;
}

const std::vector<std::filesystem::path>& SoftSynths::presetFiles(const midi::SoftInstrument& si, bool rescan) {
  auto it = presetFiles_.find(si.id);
  if (it == presetFiles_.end() || rescan) {
    const auto* inst = rack_.instrument(si.id);
    it = presetFiles_.insert_or_assign(si.id, inst ? inst->presets() : audio::Instrument::presetsOf(si.vendor, si.pluginName)).first;
    for (const auto& f : it->second)
      if (!presetInfo_.contains(f)) presetInfo_[f] = audio::presetInfo(f);
  }
  return it->second;
}

bool SoftSynths::hasPresets(const midi::SoftInstrument& si) { return !presetFiles(si).empty(); }

void SoftSynths::openBrowser(const midi::SoftInstrument& si) {
  if (browserFor_ != si.id) {
    browserSearch_.fill('\0');
    browserFilter_ = {};
  }
  browserFor_ = si.id;
  browserOpen_ = true;
  browserScroll_ = true;
  presetFiles(si, true);  // new ones saved since
}

namespace {

// A tag list ("Acoustic, Bright") as its tags.
std::vector<std::string> tagsOf(const std::string& list) {
  std::vector<std::string> out;
  for (const auto part : std::views::split(std::string_view(list), std::string_view(", ")))
    if (!part.empty()) out.emplace_back(part.begin(), part.end());
  return out;
}

}  // namespace

bool SoftSynths::drawBrowser(midi::Rig& rig) {
  if (!browserOpen_) return false;
  auto si = std::ranges::find(rig.instruments, browserFor_, &midi::SoftInstrument::id);
  auto* inst = rack_.instrument(browserFor_);
  if (si == rig.instruments.end()) {
    browserOpen_ = false;
    return false;
  }
  const auto& files = presetFiles(*si);
  // Each preset's tags; a filter column for each kind of tag some have.
  auto value = [&](const audio::PresetInfo& info, int column) -> const std::string& {
    switch (column) {
      case 0: return info.category;
      case 1: return info.instrument;
      case 2: return info.character;
      default: return info.style;
    }
  };
  auto matches = [&](const std::filesystem::path& f, int skip) {
    const auto& info = presetInfo_[f];
    for (int c = 0; c < 4; ++c) {
      const auto& want = browserFilter_[static_cast<std::size_t>(c)];
      if (c == skip || want.empty()) continue;
      if (c < 2 ? value(info, c) != want : !std::ranges::contains(tagsOf(value(info, c)), want)) return false;
    }
    return true;
  };
  const std::string search = platform::lower(browserSearch_.data());
  auto found = [&](const std::filesystem::path& f) {
    if (search.empty()) return true;
    const auto& info = presetInfo_[f];
    const auto hay = platform::lower(f.stem().string() + " " + f.parent_path().filename().string() + " " + info.category + " " +
                                     info.instrument + " " + info.character + " " + info.style);
    return hay.find(search) != std::string::npos;
  };

  bool changed = false;
  auto load = [&](const std::filesystem::path& f) {
    if (si->preset == f.string()) return;
    if (!inst) {
      status_ = std::format("{} is not loaded", si->name);
      return;
    }
    if (auto r = inst->loadPreset(f); !r) {
      status_ = std::format("{}: {}", si->name, r.error());
      return;
    }
    si->preset = f.string();
    stateSounds_[si->id] = audio::stateSounds(f);
    statesChanged_ = true;  // its sound changed: saved with the rig
    changed = true;
  };

  ImGui::SetNextWindowSize(ImVec2(820, 520), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSizeConstraints(ImVec2(520, 320), ImVec2(FLT_MAX, FLT_MAX));
  if (browserScroll_) ImGui::SetNextWindowFocus();
  const std::string title = std::format("{}: sounds###soundbrowser", si->name);
  if (!ImGui::Begin(title.c_str(), &browserOpen_, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return false;
  }
  // Search, then the open-its-window button at the right.
  const float iw = ui::iconSegmentWidth();
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - iw - 6);
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  ImGui::InputTextWithHint("##search", "Search name, folder or tag", browserSearch_.data(), browserSearch_.size());
  ImGui::SameLine(0, 6);
  if (ui::iconSegment("##window", ui::Icon::OpenWindow, false, kNeutralOn, ui::Seg::Only)) openEditor(*si);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open %s's window", si->name.c_str());

  // The filter columns: the values among the presets the other filters leave, with counts.
  static constexpr std::array<const char*, 4> kColumns{"Category", "Instrument", "Character", "Style"};
  std::array<std::map<std::string, int>, 4> values;
  for (const auto& f : files)
    for (int c = 0; c < 4; ++c) {
      if (!matches(f, c) || !found(f)) continue;
      const auto& v = value(presetInfo_[f], c);
      if (c < 2) {
        if (!v.empty()) ++values[static_cast<std::size_t>(c)][v];
      } else {
        for (const auto& tag : tagsOf(v)) ++values[static_cast<std::size_t>(c)][tag];
      }
    }
  std::vector<int> shownColumns;
  for (int c = 0; c < 4; ++c)
    if (!values[static_cast<std::size_t>(c)].empty() || !browserFilter_[static_cast<std::size_t>(c)].empty()) shownColumns.push_back(c);
  if (!shownColumns.empty() &&
      ImGui::BeginTable("##filters", static_cast<int>(shownColumns.size()), ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchSame,
                        ImVec2(0, 170))) {
    for (int c : shownColumns) ImGui::TableSetupColumn(kColumns[static_cast<std::size_t>(c)]);
    ImGui::TableHeadersRow();
    ImGui::TableNextRow();
    for (int c : shownColumns) {
      ImGui::TableNextColumn();
      auto& want = browserFilter_[static_cast<std::size_t>(c)];
      ImGui::PushID(c);
      ImGui::BeginChild("##values", ImVec2(0, 140));
      if (ImGui::Selectable("All", want.empty())) want.clear();
      for (const auto& [v, n] : values[static_cast<std::size_t>(c)]) {
        if (ImGui::Selectable(std::format("{}  ({})", v, n).c_str(), want == v)) want = want == v ? std::string{} : v;
      }
      if (!want.empty() && !values[static_cast<std::size_t>(c)].contains(want)) ImGui::Selectable(want.c_str(), true);
      ImGui::EndChild();
      ImGui::PopID();
    }
    ImGui::EndTable();
  }

  // The presets left: click (or arrow to) one to hear it; double-click or Return closes.
  std::vector<const std::filesystem::path*> shown;
  for (const auto& f : files)
    if (matches(f, -1) && found(f)) shown.push_back(&f);
  int current = -1;
  for (std::size_t i = 0; i < shown.size(); ++i)
    if (si->preset == shown[i]->string()) current = static_cast<int>(i);
  bool moved = false;
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !shown.empty()) {
    int to = current;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) to = std::min(current + 1, static_cast<int>(shown.size()) - 1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) to = std::max(current - 1, 0);
    if (to != current && to >= 0) {
      load(*shown[static_cast<std::size_t>(to)]);
      current = to;
      moved = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) browserOpen_ = false;
  }
  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;
  if (ImGui::BeginTable("##presets", 4, flags, ImVec2(0, ImGui::GetContentRegionAvail().y - ImGui::GetTextLineHeightWithSpacing() - 4))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_None, 3.0f);
    ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_None, 2.0f);
    ImGui::TableSetupColumn("Character", ImGuiTableColumnFlags_None, 3.0f);
    ImGui::TableSetupColumn("Folder", ImGuiTableColumnFlags_None, 2.0f);
    ImGui::TableHeadersRow();
    for (std::size_t i = 0; i < shown.size(); ++i) {
      const auto& f = *shown[i];
      const auto& info = presetInfo_[f];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::PushID(static_cast<int>(i));
      const bool on = static_cast<int>(i) == current;
      if (ImGui::Selectable(f.stem().string().c_str(), on, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
        load(f);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) browserOpen_ = false;
      }
      if (on && (moved || browserScroll_)) ImGui::SetScrollHereY(0.4f);
      ImGui::PopID();
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", info.instrument.empty() ? info.category.c_str()
                                                         : std::format("{} / {}", info.category, info.instrument).c_str());
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", info.character.c_str());
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", f.parent_path().filename().string().c_str());
    }
    ImGui::EndTable();
  }
  browserScroll_ = false;
  ImGui::TextDisabled("%zu of %zu presets  ·  arrow keys play each one  ·  Return or double-click closes", shown.size(), files.size());
  ImGui::End();
  return changed;
}

void SoftSynths::openEditor(const midi::SoftInstrument& si) {
#ifdef TORMIX_HAS_PLUGIN_WINDOWS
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
        // The user closed it: a last picture (its latest settings), then detach the plug-in,
        // while its view still exists.
        if (auto e = editors_.find(id); e != editors_.end() && pendingPictures_.contains(id)) {
          int pw = 0, ph = 0;
          const auto rgba = capturePluginWindow(e->second, pw, ph);
          const auto file = capturedPicture(pendingPictures_[id].pluginId);
          std::error_code ec;
          std::filesystem::create_directories(file.parent_path(), ec);
          if (!rgba.empty() && writePng(file, pw, ph, rgba)) picturesReady_->add(pendingPictures_[id].pluginId);
        }
        pendingPictures_.erase(id);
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
  onPluginWindowScale(w, [this, id](double scale) {
    if (auto* i = rack_.instrument(id)) i->setEditorScale(scale);
  });
  auto size = inst->openEditor(
      pluginWindowView(w),
      [this, id](audio::Instrument::Size s) {
        if (auto e = editors_.find(id); e != editors_.end()) resizePluginWindow(e->second, s.width, s.height);
      },
      pluginWindowScale());
  if (!size) {
    status_ = size.error();
    closePluginWindow(w);
    editors_.erase(id);
    return;
  }
  // Edges to drag where the editor can take other sizes (Surge XT); set before its size, so
  // Windows sizes the new frame around it.
  setPluginWindowResizable(w, inst->editorResizable());
  resizePluginWindow(w, size->width, size->height);
  // No picture of it yet: take one once it has drawn (for the rack).
  {
    std::error_code ec;
    // Taken once it has drawn, then every few seconds while it's open (the last one shows
    // the latest settings); plug-ins that ship a picture keep theirs.
    if (audio::plugins::snapshot(si.file, si.pluginId).empty())
      pendingPictures_[si.id] = {std::chrono::steady_clock::now() + std::chrono::seconds(2), si.pluginId};
  }
#else
  status_ = std::format("{}'s own window: not on this system yet", si.name);
#endif
}

void SoftSynths::closeEditor(const std::string& id) {
  auto it = editors_.find(id);
  if (it == editors_.end()) return;
  if (auto* inst = rack_.instrument(id)) inst->closeEditor();
#ifdef TORMIX_HAS_PLUGIN_WINDOWS
  closePluginWindow(it->second);
#endif
  editors_.erase(it);
}

// ---- The rack ------------------------------------------------------------------------

std::filesystem::path SoftSynths::capturedPicture(const std::string& pluginId) {
  return platform::prefDir() / "Snapshots" / (pluginId + ".png");
}

void SoftSynths::takePictures() {
#ifdef TORMIX_HAS_PLUGIN_WINDOWS
  const auto now = std::chrono::steady_clock::now();
  for (auto it = pendingPictures_.begin(); it != pendingPictures_.end();) {
    const auto& [id, pending] = *it;
    if (now < pending.due) {
      ++it;
      continue;
    }
    auto e = editors_.find(id);
    const auto& pluginId = pending.pluginId;
    if (e != editors_.end() && !pluginId.empty()) {
      const auto file = capturedPicture(pluginId);
      std::error_code ec;
      std::filesystem::create_directories(file.parent_path(), ec);
      int w = 0, h = 0;
      const auto rgba = capturePluginWindow(e->second, w, h);
      if (!rgba.empty()) {
        if (writePng(file, w, h, rgba)) picturesReady_->add(pluginId);
      } else {
        // Drawn by the graphics card: the window as shown on screen (answers later).
        captureWindowAsShown(e->second, [ready = picturesReady_, file, pluginId](std::vector<std::uint8_t> px, int cw, int ch) {
          if (!px.empty() && writePng(file, cw, ch, px)) ready->add(pluginId);
        });
      }
    }
    if (e != editors_.end()) {  // still open: again in a while
      it->second.due = now + std::chrono::seconds(5);
      ++it;
    } else {
      it = pendingPictures_.erase(it);
    }
  }
#endif
}

const SoftSynths::Picture& SoftSynths::picture(const midi::SoftInstrument& si) {
  auto& p = pictures_[si.pluginId];
  if (p.tried) return p;
  p.tried = true;
  auto file = audio::plugins::snapshot(si.file, si.pluginId);
  if (file.empty()) file = capturedPicture(si.pluginId);
  std::error_code ec;
  if (file.empty() || !std::filesystem::exists(file, ec)) return p;
  const auto bytes = platform::readFile(file).value_or("");
  const auto img = decodePng(platform::asBytes(bytes));
  if (img.width == 0) return p;
  p.texture = uploadTexture(img);
  p.width = static_cast<float>(img.width);
  p.height = static_cast<float>(img.height);
  return p;
}

SoftSynths::RackResult SoftSynths::drawRack(midi::Rig& rig, const AudioTarget& target, float width, float height) {
  RackResult res;
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, theme::kRadiusPanel);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(theme::kSpaceCard, theme::kSpaceCard));
  ImGui::BeginChild("##rack", ImVec2(width, height), ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();
  const float cw = ImGui::GetContentRegionAvail().x;

  // Header: what it is, how the audio is doing, the settings.
  {
    const float iw = ui::iconSegmentWidth();
    ImGui::AlignTextToFramePadding();
    caption("INSTRUMENTS");
    ImGui::SameLine(cw - 2.0f * iw - ImGui::GetStyle().ItemSpacing.x + ImGui::GetStyle().WindowPadding.x);
    if (ui::iconSegment("##addinst", ui::Icon::Plus, false, kNeutralOn, ui::Seg::Only)) res.add = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add an instrument\nA VST3 instrument from this Mac");
    ImGui::SameLine();
    if (ui::iconSegment("##audio", ui::Icon::Gear, false, kNeutralOn, ui::Seg::Only) && openAudioSettings) openAudioSettings();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Audio settings\nWhich device the instruments play on, and the buffer size");
    ImGui::Dummy(ImVec2(0, 2));
  }

  // The instruments, stacked.
  ImGui::BeginChild("##rackcards", ImVec2(0, 0));
  const float w = ImGui::GetContentRegionAvail().x;
  auto* cdl = ImGui::GetWindowDrawList();
  for (auto& si : rig.instruments) {
    ImGui::PushID(si.id.c_str());
    auto* inst = rack_.instrument(si.id);
    // The meter: what it plays now, falling back smoothly.
    float& level = levels_[si.id];
    const float peak = inst ? inst->takePeak() : 0.0f;
    level = platform::meterFall(level, peak, ImGui::GetIO().DeltaTime, 85.0f);

    // One card: its picture, the name on it, a light and More in the corners, a thin meter
    // under it. Click: its own window; right-click or More: the menu.
    {
      const auto& pic = picture(si);
      const ImVec2 p = ImGui::GetCursorScreenPos();
      constexpr float kHeight = 84.0f;
      const float ph = kHeight;
      ImVec2 uv0(0, 0), uv1(1, 1);
      if (pic.texture) {
        // Fill the card, cropped around the middle of the window (both ways).
        const float cardAspect = w / ph, picAspect = pic.width / pic.height;
        if (picAspect > cardAspect) {
          const float f = cardAspect / picAspect;
          uv0.x = (1.0f - f) * 0.5f;
          uv1.x = (1.0f + f) * 0.5f;
        } else {
          const float f = picAspect / cardAspect;
          uv0.y = (1.0f - f) * 0.5f;
          uv1.y = (1.0f + f) * 0.5f;
        }
      }
      const ImVec2 q(p.x + w, p.y + ph);
      const float more = ImGui::GetFrameHeight();
      const ImVec2 moreA(q.x - more - 2, p.y + 2), moreB(q.x - 2, p.y + 2 + more);
      const bool clicked = ImGui::InvisibleButton("##picture", ImVec2(w, ph), ImGuiButtonFlags_MouseButtonLeft);
      const bool hot = ImGui::IsItemHovered();
      const bool onMore = hot && ImGui::IsMouseHoveringRect(moreA, moreB);
      if (ImGui::BeginItemTooltip()) {
        ImGui::Text("%s by %s", si.pluginName.c_str(), shortVendor(si.vendor).c_str());
        ImGui::TextDisabled("Plays into %s", pairName(si.outputPair, target).c_str());
        ImGui::EndTooltip();
      }
      if (pic.texture) {
        cdl->AddImageRounded(static_cast<ImTextureID>(pic.texture), p, q, uv0, uv1, IM_COL32_WHITE, theme::kRadiusCard);
      } else {
        // No picture: a card in a colour of its own.
        const auto hue = std::hash<std::string>{}(si.pluginName) % kPalette.size();
        const ImU32 c = kPalette[hue];
        cdl->AddRectFilled(p, q, theme::kBrandGround, theme::kRadiusCard);
        cdl->AddRectFilledMultiColor(ImVec2(p.x + 1, p.y + 1), ImVec2(q.x - 1, q.y - 1), setAlpha(c, 0x66), setAlpha(c, 0x66),
                                     setAlpha(c, 0x14), setAlpha(c, 0x14));
      }
      // The name on a veil that dims the picture a little: when pointed at (always on a card
      // without a picture, which would say nothing otherwise).
      if (hot || !pic.texture) {
        cdl->AddRectFilled(p, q, theme::kSurfaceInset, theme::kRadiusCard);
        const float big = ImGui::GetFontSize() * 1.2f;
        const std::string title = fitText(si.name, w - 2 * more - 8);
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(big, FLT_MAX, 0.0f, title.c_str());
        const ImVec2 at(p.x + (w - ts.x) * 0.5f, p.y + (ph - ts.y) * 0.5f);
        // A darker band behind it, and a shadow, so it reads on light pictures too.
        for (int layer = 0; layer < 2; ++layer)  // twice the veil: about half dark
          cdl->AddRectFilled(ImVec2(at.x - 10, at.y - 3), ImVec2(at.x + ts.x + 10, at.y + ts.y + 3), theme::kSurfaceInset,
                             (ts.y + 6) * 0.5f);
        cdl->AddText(ImGui::GetFont(), big, ImVec2(at.x + 1, at.y + 1), theme::kBrandGround, title.c_str());
        cdl->AddText(ImGui::GetFont(), big, at, theme::kText, title.c_str());
      }
      // Light (plays now), top left.
      {
        const bool playing = level > 0.003f;  // about -50 dBFS
        const ImVec2 c(p.x + 9, p.y + 9);
        cdl->AddCircleFilled(c, 4.5f, theme::kSurfaceWell);
        cdl->AddCircleFilled(c, 3.2f, playing ? theme::kLightOn : theme::kLightOff);
      }
      // More, top right (when the pointer is on the card).
      if (hot) {
        cdl->AddRectFilled(moreA, moreB, onMore ? theme::kControlHover : theme::kSurfaceInset, theme::kRadiusFrame);
        ui::drawIcon(cdl, ui::Icon::More, ImVec2((moreA.x + moreB.x) * 0.5f, (moreA.y + moreB.y) * 0.5f), more * 0.8f, theme::kText);
        cdl->AddRect(p, q, theme::kBrandElectric, theme::kRadiusCard, 0, 1.5f);
      }
      if ((clicked && onMore) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##instmenu");
      else if (clicked && inst) openEditor(si);
      if (ImGui::BeginPopup("##instmenu")) {
        ImGui::TextDisabled("%s", si.name.c_str());
        if (ImGui::MenuItem("Open its window", nullptr, false, inst != nullptr)) openEditor(si);
        if (ImGui::BeginMenu("Plays into")) {
          if (pairItems(si.outputPair, target)) res.changed = true;
          ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Remove from the rig")) res.remove = si.id;
        ImGui::EndPopup();
      }
      // Level, thin, under it.
      const float db = platform::gainToDb(level);
      const float frac = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
      const ImU32 mc = db > -6.0f ? theme::kMeterRed : db > -18.0f ? theme::kMeterYellow : theme::kMeterGreen;
      const float my = q.y + 2.0f;
      cdl->AddRectFilled(ImVec2(p.x, my), ImVec2(q.x, my + 3.0f), theme::kSurfaceWell, 1.5f);
      if (frac > 0.0f) cdl->AddRectFilled(ImVec2(p.x, my), ImVec2(p.x + w * frac, my + 3.0f), mc, 1.5f);
      ImGui::Dummy(ImVec2(0, 4));
    }
    if (const auto why = problem(si.id); !why.empty()) {
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", why.c_str());
      ImGui::PopTextWrapPos();
    }
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::PopID();
  }
  if (rig.instruments.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("No software instruments yet. Add one with + above: it plays from your keyboard like a sound module, "
                        "into a pair of the audio interface.");
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();
  ui::frameWindow();
  ImGui::EndChild();
  return res;
}

std::string SoftSynths::latencyText() const {
  return std::format("Switched off: {} takes {:.0f} ms from a key to the sound, more than the {:.0f} ms limit "
                     "(Settings > Audio: a larger limit, a smaller buffer, or Play anyway)",
                     rack_.output().device(), latency_.outputMs, limitMs_);
}

}  // namespace tormix::desktop
