#include "app.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "tormix/mixer/taper.hpp"
#include "about.hpp"
#include "midi_view.hpp"
#include "xtouch_link.hpp"
#include "tormix/backends/registry.hpp"
#include "tormix/audio/devices.hpp"
#include "tormix/surface/stereo.hpp"
#include "tormix/surface/help.hpp"
#include "tormix/surface/mackie.hpp"
#include "tormix/version.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"
#ifdef __APPLE__
#include "mac_app.hpp"
#endif

namespace tormix::desktop {

namespace {

using namespace std::chrono_literals;

constexpr float kStripWidth = theme::kSizeStripInput;
constexpr float kMixStripWidth = theme::kSizeStripMix;
constexpr float kMonitorStripWidth = theme::kSizeStripMonitor;
constexpr float kReturnStripWidth = theme::kSizeStripReturn;
constexpr ImU32 kDimColor = theme::kStateDim;
constexpr ImU32 kSpeakerColor = theme::kStateOn;
constexpr auto kAutosaveDelay = 1s;

constexpr ImU32 kPhantomColor = theme::kStatePhantom;
constexpr ImU32 kPadColor = theme::kStatePad;
constexpr ImU32 kLinkColor = theme::kStateLink;
constexpr ImU32 kSoftLinkColor = theme::kStateSoftlink;

ImU32 kindColor(ChannelKind kind) {
  switch (kind) {
    case ChannelKind::Analog: return theme::kKindAnalog;
    case ChannelKind::Digital: return theme::kKindDigital;
    case ChannelKind::Playback: return theme::kKindPlayback;
    case ChannelKind::Other: break;
  }
  return theme::kKindOther;
}

// "Guitar L" + "Guitar R" -> "Guitar"; otherwise "A / B".
std::string pairLabel(const std::string& a, const std::string& b) {
  if (a.size() == b.size() && a.size() > 2 && a.ends_with(" L") && b.ends_with(" R") &&
      a.substr(0, a.size() - 2) == b.substr(0, b.size() - 2))
    return a.substr(0, a.size() - 2);
  return a == b ? a : std::format("{} / {}", a, b);
}

// "ADAT 3" + "ADAT 4" -> "ADAT 3/4"; "In 1" + "In 2" -> "In 1/2".
std::string pairHardwareLabel(const std::string& a, const std::string& b) {
  const auto space = b.find_last_of(' ');
  const auto prefixLen = a.find_last_of(' ');
  if (space != std::string::npos && prefixLen != std::string::npos && a.compare(0, prefixLen, b, 0, space) == 0)
    return a + "/" + b.substr(space + 1);
  return a + " + " + b;
}

// Fader position of 0 dB, for the detent on fader-curve params; -1 (none) for other params.
float unityDetent(const Param* p) {
  return p && p->info.curve == Curve::Fader ? static_cast<float>(dbToFader(0.0)) : -1.0f;
}

bool on(const MixerSession& s, const std::string& id) { return s.getFloat(id).value_or(0.0f) >= 0.5f; }

ImGuiKey keyFromName(std::string_view name) {
  if (name.empty()) return ImGuiKey_None;
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
    if (name == ImGui::GetKeyName(static_cast<ImGuiKey>(k))) return static_cast<ImGuiKey>(k);
  return ImGuiKey_None;
}

// Keys that can be bound: keyboard keys only (no mouse buttons, gamepad or bare modifiers).
bool bindable(ImGuiKey k) {
  if (k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY) return false;
  if (k >= ImGuiKey_GamepadStart && k <= ImGuiKey_GamepadRStickDown) return false;
  if (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper) return false;
  if (k >= ImGuiKey_ReservedForModCtrl && k <= ImGuiKey_ReservedForModSuper) return false;
  return k != ImGuiKey_Escape;
}

// Horizontal level bar on the -60..0 dBFS scale, in the meter zone colours.
void hMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const ui::MeterView& v) {
  dl->AddRectFilled(a, b, theme::kSurfaceWell, 1.5f);
  const float w = b.x - a.x;
  auto x = [&](float db) { return a.x + w * std::clamp((db - ui::kMeterFloorDb) / -ui::kMeterFloorDb, 0.0f, 1.0f); };
  const float level = x(v.db);
  struct Zone {
    float from, to;
    ImU32 color;
  };
  for (const Zone z : {Zone{ui::kMeterFloorDb, -18.0f, theme::kMeterGreen}, Zone{-18.0f, -6.0f, theme::kMeterYellow},
                       Zone{-6.0f, 0.0f, theme::kMeterRed}}) {
    const float x0 = x(z.from), x1 = std::min(level, x(z.to));
    if (x1 > x0) dl->AddRectFilled(ImVec2(x0, a.y), ImVec2(x1, b.y), z.color);
  }
  if (v.peakDb > ui::kMeterFloorDb) {
    const float px = x(v.peakDb);
    dl->AddLine(ImVec2(px, a.y), ImVec2(px, b.y), theme::kMeterPeak, 1.5f);
  }
}

// The same, standing up (bottom = -60 dBFS).
void vMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const ui::MeterView& v) {
  dl->AddRectFilled(a, b, theme::kSurfaceWell, 1.5f);
  const float h = b.y - a.y;
  auto y = [&](float db) { return b.y - h * std::clamp((db - ui::kMeterFloorDb) / -ui::kMeterFloorDb, 0.0f, 1.0f); };
  const float level = y(v.db);
  struct Zone {
    float from, to;
    ImU32 color;
  };
  for (const Zone z : {Zone{ui::kMeterFloorDb, -18.0f, theme::kMeterGreen}, Zone{-18.0f, -6.0f, theme::kMeterYellow},
                       Zone{-6.0f, 0.0f, theme::kMeterRed}}) {
    const float y0 = y(z.from), y1 = std::max(level, y(z.to));
    if (y1 < y0) dl->AddRectFilled(ImVec2(a.x, y1), ImVec2(b.x, y0), z.color);
  }
  if (v.peakDb > ui::kMeterFloorDb) {
    const float py = y(v.peakDb);
    dl->AddLine(ImVec2(a.x, py), ImVec2(b.x, py), theme::kMeterPeak, 1.5f);
  }
}

// Text reading bottom to top, its baseline side at `bottomLeft.x`, ending at most `maxLen` up.
void verticalText(ImDrawList* dl, ImVec2 bottomLeft, const std::string& text, ImU32 color, float maxLen) {
  const std::string t = fitText(text, maxLen);
  const int first = dl->VtxBuffer.Size;
  // Laid out flat at the pivot (unclipped: the clip rect applies after turning), then turned -90 degrees.
  ImGui::GetFont()->RenderText(dl, ImGui::GetFontSize(), bottomLeft, color, ImVec4(-1e6f, -1e6f, 1e6f, 1e6f), t.c_str(),
                               t.c_str() + t.size());
  for (int i = first; i < dl->VtxBuffer.Size; ++i) {
    auto& v = dl->VtxBuffer[i];
    const float dx = v.pos.x - bottomLeft.x, dy = v.pos.y - bottomLeft.y;
    v.pos = ImVec2(bottomLeft.x + dy, bottomLeft.y - dx);
  }
}

// "Playback 3" -> "Playback", "Mix A" -> "Mix": a source's family, for grouping columns.
std::string sourceFamily(const std::string& label) {
  const auto sp = label.find_last_of(' ');
  return sp == std::string::npos ? label : label.substr(0, sp);
}

// "ADAT out 1", "ADAT out 8" -> "ADAT out 1-8"; different families -> "a - b".
std::string rangeLabel(const std::string& a, const std::string& b) {
  if (a == b) return a;
  const auto fa = sourceFamily(a), fb = sourceFamily(b);
  if (fa == fb && fa != a) return std::format("{} {}-{}", fa, a.substr(fa.size() + 1), b.substr(fb.size() + 1));
  return std::format("{} - {}", a, b);
}

// "route.adat.10" -> 10, for ordering numbered params; 0 when there is no number.
int trailingNumber(std::string_view id) {
  const auto dot = id.find_last_of('.');
  int n = 0;
  if (dot != std::string_view::npos) std::from_chars(id.data() + dot + 1, id.data() + id.size(), n);
  return n;
}

// Settings shown in the device settings window: known ones first, then any parameter the
// backend files under "Device" with a label.
// What a device's view shows: "routing" (the matrix) or "mixer" (strips). Without a mixer
// always routing; with both, the layout's choice, else routing for an interface without
// preamps (an expander like the Scarlett 2nd gen) and mixer for the rest.
std::string pageOf(const DeviceModel& m, const surface::DeviceLayout& l) {
  if (m.mixes.empty()) return "routing";
  if (!m.caps.routing) return "mixer";
  if (l.page == "routing" || l.page == "mixer") return l.page;
  return m.caps.preamps ? "mixer" : "routing";
}

std::vector<std::pair<std::string, std::string>> settingRows(const DeviceModel& m) {
  static constexpr std::pair<const char*, const char*> kKnown[] = {
      {"device.mixerMode", "Mixer mode"},
      {"device.spdifSource", "S/PDIF output plays"},
      {"device.mainOutVolumeLink", "Main Out knob controls"},
      {"device.adatEnable", "ADAT"},
      {"device.dimLevel", "Dim level"},
      {"device.muteButtonMode", "Mute button mode"},
      {"device.speakerSelectMode", "Speaker select mode"},
      {"device.ledBrightness", "LED brightness"},
  };
  std::vector<std::pair<std::string, std::string>> rows;
  for (const auto& [id, label] : kKnown)
    if (m.find(id)) rows.emplace_back(id, label);
  for (const auto& [id, p] : m.params)
    if (p.info.group == "Device" && !p.info.label.empty()) rows.emplace_back(id, p.info.label);
  return rows;
}

}  // namespace

namespace {
// What the Quantum's solo does (measured on the unit, 2026-12-01).
constexpr const char* kSoloTip = "Solo: in the main mix only the soloed channels play.\nAux mixes are not affected.";
}  // namespace

App::App(std::vector<std::string> backends, BackendOptions options, std::filesystem::path layoutFile,
         std::filesystem::path rigFile, bool midi)
    : backendOptions_(std::move(options)), fixedDevices_(!backends.empty()),
      midi_(std::make_unique<MidiView>(std::move(rigFile), midi)), layoutFile_(std::move(layoutFile)) {
  // What lights up on a controller: the app's own commands here, MIDI ones in the MIDI view.
  midi_->commandIsOn = [this](std::string_view command) {
    if (command == "main.mute" || command == "main.dim") {
      const char* id = command == "main.mute" ? "device.mute" : "device.dim";
      return session().getFloat(id).value_or(0.0f) >= 0.5f;
    }
    if (command == "view.toggle") return midiView();
    // The recorder's state, for transport buttons with lights (MPC Play, Record, Overdub).
    if (command == "transport.play") return recorder_.playing() && !recorder_.recording();
    if (command == "transport.record") return recorder_.recording();
    if (command == "transport.armed") return recorder_.armed();
    if (command == "transport.loop") return recorder_.looping();
    if (command == "transport.click") return recorder_.tempo().click;
    if (command == "transport.timebase") return recorder_.tempo().bars;
    if (!midiView() && (command == "track.mute" || command == "track.solo")) {
      const auto& m = session().model();
      if (!m) return false;
      const int n = selectedStrip(*m, layouts_.forDevice(m->info.id));
      return n && on(session(), std::format("mix.main.input.{}.{}", n, command == "track.mute" ? "mute" : "solo"));
    }
    return midi_->midiCommandOn(command);
  };
  midi_->recordMarked = [this](const std::string& id) { return recorder_.recordMarked(id); };
  midi_->toggleRecordMark = [this](const std::string& id) { recorder_.toggleRecordMark(id); };
  recorder_.audioChoices = [this] { return audioChoices(); };
  recorder_.audio.peaks = [this](const std::string& file) { return midi_->recorderAudio().peaks(file); };
  recorder_.audio.loadedCount = [this] { return midi_->recorderAudio().loadedCount(); };
  recorder_.audio.level = [this](const std::string& track) { return midi_->recorderAudio().level(track); };
  recorder_.audio.samples = [this](const std::string& file) {
    RecorderView::AudioSide::Samples out;
    if (const auto* s = midi_->recorderAudio().sound(file)) out = {s->samples.data(), s->frames(), s->channels, static_cast<double>(s->rate)};
    return out;
  };
  recorder_.audio.playLevel = [this](const std::string& track) { return midi_->recorderAudio().playLevel(track); };
  recorder_.audio.masterLevel = [this] { return midi_->recorderAudio().masterLevel(); };
  recorder_.midiSide.mix = [this](const std::string& track) -> std::optional<RecorderView::MidiSide::Mix> {
    const auto m = midi_->trackMix(track);
    if (!m) return std::nullopt;
    return RecorderView::MidiSide::Mix{m->volume, m->pan};
  };
  recorder_.midiSide.setVolume = [this](const std::string& track, int v) { midi_->setTrackVolume(track, v); };
  recorder_.midiSide.setPan = [this](const std::string& track, int v) { midi_->setTrackPan(track, v); };
  recorder_.midiSide.activity = [this](const std::string& track) { return midi_->trackActivity(track); };
  recorder_.midiSide.programName = [this](const std::string& track, int msb, int lsb, int program) {
    return midi_->programName(track, msb, lsb, program);
  };
  recorder_.midiSide.sound = [this](const std::string& track) {
    auto s = midi_->trackSound(track);
    return RecorderView::MidiSide::Sound{std::move(s.instrument), std::move(s.device), std::move(s.deviceName), s.channel,
                                         std::move(s.setup)};
  };
  recorder_.midiSide.deviceReturn = [this](const std::string& device) {
    const auto r = midi_->deviceReturn(device);
    return RecorderView::MidiSide::Return{r.channel, r.input};
  };
  recorder_.midiSide.setDeviceReturn = [this](const std::string& device, const RecorderView::MidiSide::Return& r) {
    midi_->setDeviceReturn({device, r.channel, r.input});
  };
  recorder_.audio.setCapture = [this](std::vector<RecorderView::AudioSide::Capture> list) {
    std::vector<RecorderAudio::Capture> out;
    for (auto& c : list) out.push_back({std::move(c.id), std::move(c.name), std::move(c.input)});
    midi_->recorderAudio().setCapture(std::move(out));
  };
  recorder_.audio.captureReady = [this] { return midi_->recorderAudio().captureReady(); };
  recorder_.audio.takeErrors = [this] { return midi_->recorderAudio().takeErrors(); };
  recorder_.audio.startCapture = [this](double at) { midi_->recorderAudio().startCapture(at); };
  recorder_.audio.stopCapture = [this] {
    std::vector<RecorderView::AudioSide::Written> out;
    for (auto& w : midi_->recorderAudio().stopCapture()) out.push_back({std::move(w.track), std::move(w.file), w.fileStart});
    return out;
  };
  recorder_.audio.captureWriting = [this] { return midi_->recorderAudio().captureWriting(); };
  recorder_.audio.channelMix = [this](const std::string& channel) { return channelMix(channel); };
  recorder_.midiSide.loadOffline = [this](const std::string& instrument, unsigned rate) { return midi_->loadOffline(instrument, rate); };
  recorder_.midiSide.rate = [this] { return midi_->audioRate(); };
  recorder_.midiSide.instrumentsDb = [this] { return midi_->instrumentsLevelDb(); };
  recorder_.audio.problem = [this](const std::string& track) { return midi_->recorderAudio().problem(track); };
  midi_->mixerScenes.names = [this, askedAt = -10.0]() mutable {
    auto* s = sceneSession();
    if (!s) return std::vector<std::string>{};
    if (s->scenes().empty() && ImGui::GetTime() - askedAt > 3.0) {  // not answered yet: ask now and then
      askedAt = ImGui::GetTime();
      (void)s->requestScenes();
    }
    return s->scenes();
  };
  midi_->mixerScenes.recall = [this](const std::string& name) {
    if (auto* s = sceneSession()) recallScene(*s->model(), layouts_.forDevice(s->model()->info.id), name);
  };
  recorder_.links.recordingStarted = [this](const std::filesystem::path& dir) { noteRecordedWith(dir); };
  recorder_.links.opened = [this](const std::filesystem::path& dir) { openedReel(dir); };
  midi_->openSettings = [this](MidiView::SettingsPage p) {
    openPrefs(p == MidiView::SettingsPage::Midi ? Prefs::Midi : Prefs::Audio);
  };
  midiAllowed_ = midi;
  portProbe_ = std::make_unique<XTouchLink>(midi, "");
  if (auto loaded = surface::LayoutStore::load(layoutFile_)) {
    layouts_ = std::move(*loaded);
  } else if (const auto aside = platform::keepAside(layoutFile_); !aside.empty()) {
    // Not overwritten by the next save: the user may still want it.
    status_ = std::format("layout not read ({}); kept as {}", loaded.error().message, platform::tildePath(aside));
  } else {
    status_ = "layout ignored: " + loaded.error().message;
  }
  if (const auto dir = midi_->settingsDir(); !dir.empty()) {
    // Reels from before there was a choice (in the settings folder) move to where they go now.
    const auto old = dir / "Reels", now = projectsFolder();
    std::error_code ec;
    if (old != now && std::filesystem::is_directory(old, ec)) {
      // Left empty by a move (Finder's hidden files aside): gone.
      bool empty = true;
      for (const auto& e : std::filesystem::directory_iterator(old, ec))
        if (!e.path().filename().string().starts_with(".")) empty = false;
      if (empty) std::filesystem::remove_all(old, ec);
    }
    recorder_.setDeck(&midi_->deck(), std::filesystem::is_directory(old, ec) ? old : now);
    if (old != now && std::filesystem::is_directory(old, ec)) {
      if (const auto e = recorder_.moveReels(now); e.empty()) status_ = std::format("Your reels moved to {}", now.string());
      else status_ = std::format("Reels stay in {}: {}", old.string(), e);
    }
  }
  if (fixedDevices_) {
    layouts_.devices = std::move(backends);
    layoutFile_.clear();  // a fixed run (screenshots, tests) doesn't rewrite the user's layout
  }
  syncDevices();
}

App::~App() {
  saveLayout();
  recorder_.stopAndSave();  // a take being recorded is kept; midi_ saves its rig in its destructor
}

// ---- Devices -----------------------------------------------------------------------------

void App::syncDevices() {
  auto& wanted = layouts_.devices;
  std::erase_if(wanted, [](const std::string& id) {
    const auto* d = backends::findBackend(id);
    return !d || !d->create;
  });
  if (wanted.empty()) wanted.emplace_back("quantum");
  const std::string focused = devices_.empty() ? layouts_.focus : devices_[focus_].backend;
  std::vector<Device> next;
  for (const auto& id : wanted) {
    auto it = std::ranges::find(devices_, id, &Device::backend);
    if (it != devices_.end()) {
      next.push_back(std::move(*it));
      continue;
    }
    auto options = backends::optionsFor(id, backendOptions_);
    // What a plain interface can't store (its names, mix and scenes) Tormix keeps.
    if (const auto dir = midi_->settingsDir(); !dir.empty()) options.stateDir = dir / "Devices";
    Device d{id, std::make_unique<MixerSession>(backends::findBackend(id)->create(std::move(options))), false};
    if (auto r = d.session->start(); !r) status_ = std::format("{} failed to start: {}", id, r.error().message);
    next.push_back(std::move(d));
  }
  devices_ = std::move(next);  // sessions no longer wanted stop with their destructor
  auto f = std::ranges::find(devices_, focused, &Device::backend);
  focus_ = f == devices_.end() ? 0 : static_cast<std::size_t>(f - devices_.begin());
  layouts_.focus = devices_[focus_].backend;
}

void App::focusDevice(std::size_t i) { focusRequest_ = i; }

void App::applyFocus(std::size_t i) {
  if (i >= devices_.size() || i == focus_) return;
  focus_ = i;
  layouts_.focus = devices_[i].backend;
  sendAux_.clear();
  markLayoutDirty();
}

std::optional<std::size_t> App::deviceIndex(std::string_view backend) const {
  auto it = std::ranges::find(devices_, backend, &Device::backend);
  return it == devices_.end() ? std::nullopt : std::optional<std::size_t>(static_cast<std::size_t>(it - devices_.begin()));
}

const MixerSession* App::sessionFor(std::string_view backend) const {
  auto it = std::ranges::find(devices_, backend, &Device::backend);
  return it == devices_.end() ? nullptr : it->session.get();
}

std::string App::deviceName(const Device& d) const {
  if (const auto& m = d.session->model()) return m->info.name;
  const auto* desc = backends::findBackend(d.backend);
  return desc && !desc->shortName.empty() ? desc->shortName : d.backend;
}

std::string App::windowTitle() const {
  if (const auto& m = session().model()) return std::format("Tormix - {}", m->info.name);
  return "Tormix";
}

void App::update() {
  if (devicesChanged_) {
    devicesChanged_ = false;
    syncDevices();
  }
  // Between frames: nothing holds the old device's model now.
  if (const auto req = std::exchange(focusRequest_, std::nullopt); req && !devices_.empty())
    applyFocus(*req == kNextDevice ? (focus_ + 1) % devices_.size() : *req);
  for (auto& d : devices_) {
    d.session->update();
    if (const auto& m = d.session->model()) {
      d.wasConnected = true;
      if (prepared_.insert(m->info.id).second) layouts_.forDevice(m->info.id).ensureDefaults(*m);
    }
  }
  {
    const auto now = std::chrono::steady_clock::now();
    midi_->setReelFolder(recorder_.reelFolder());
    connectLoopbacks();
    if (lastFrame_ != std::chrono::steady_clock::time_point{}) recorder_.update(std::chrono::duration<double>(now - lastFrame_).count());
    lastFrame_ = now;
  }
  {
    std::vector<RecorderView::MidiTrackRef> refs;
    for (const auto& t : midi_->trackSummaries()) refs.push_back({t.id, t.name, t.output, t.color});
    recorder_.setMidiTracks(refs);
  }
  midi_->setScreen(recorderView() ? std::optional(recorderScreen()) : midiView() ? std::nullopt : std::optional(mixerScreen()));
  midi_->update();
  midi_->setAudioTarget(audioTarget());
  // Who has the devices: a running DAW takes the controller and the MIDI routing (unless
  // the user switched that off, or took over).
  dawWatch_.poll();
  if (dawWatch_.running().empty()) dawOverride_.clear();
  const auto& cs = layouts_.controller;
  syncSurfaces();
  if (const bool pause = cs.pauseMidiForDaw && dawHolds(); pause != midiPaused_) {
    midiPaused_ = pause;
    midi_->setPaused(pause);
    status_ = pause ? std::format("{} is running: MIDI routing paused", dawWatch_.running()) : "MIDI routing resumed";
  }
  updateSurface();
  // Commands from learned MIDI triggers (a pedal, a pad, a free controller button): here, not
  // in draw(), so they work with the window closed too.
  if (const auto ids = midi_->takeCommandRequests(); !ids.empty()) {
    const auto& model = session().model();
    auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
    for (const auto& id : ids)
      for (const auto& info : surface::kCommands)
        if (info.id == id) run(info.command, model ? &*model : nullptr, layout);
  }
  stepCalibrationJob();
  if (layoutDirty_ && std::chrono::steady_clock::now() - layoutChanged_ > kAutosaveDelay) saveLayout();
}

AudioTarget App::audioTarget() const {
  // Software instruments play into the audio interface whose mixer Tormix shows: its USB
  // playback channels, in pairs, named like their strips. A pair the interface doesn't mix
  // (the Quantum in Analog + ADAT mode mixes only USB 1-4) is offered but marked.
  AudioTarget t;
  for (const auto& d : devices_) {
    const auto& m = d.session->model();
    if (!m || d.backend != "quantum") continue;
    t.device = m->info.name;
    std::vector<const Channel*> usb;
    for (const auto& c : m->inputs)
      if (c.kind == ChannelKind::Playback) usb.push_back(&c);
    std::ranges::sort(usb, {}, &Channel::number);
    const auto* mode = m->find("device.mixerMode");
    const std::string modeText = mode ? formatValue(*mode) : std::string{};
    auto disabled = [&](const Channel* c) {
      const auto* p = m->find(c->id + ".x.disabled");
      return p && std::holds_alternative<float>(p->value) && std::get<float>(p->value) > 0.5f;
    };
    for (std::size_t i = 0; i + 1 < usb.size(); i += 2) {
      AudioPair pair;
      pair.first = static_cast<int>(i);
      std::string name = usb[i]->userLabel;
      for (const char* tail : {" L", " l", " 1"})
        if (name.ends_with(tail)) name.resize(name.size() - 2);
      pair.name = name;
      pair.usable = !disabled(usb[i]) && !disabled(usb[i + 1]);
      if (!pair.usable)
        pair.why = modeText.empty() ? std::string("The interface's mixer has these channels switched off")
                                    : std::format("Not mixed in the Quantum's \"{}\" mode (only USB 1-4 are)", modeText);
      t.pairs.push_back(std::move(pair));
    }
    break;
  }
  if (!t.device.empty()) return t;
  // Else a plain interface with Tormix's software mixer: the shown one, else the first.
  const Device* plain = nullptr;
  for (std::size_t i = 0; i < devices_.size(); ++i) {
    const auto& d = devices_[i];
    if (backends::kindOf(d.backend) != "system" || !d.session->model()) continue;
    if (!plain || i == focus_) plain = &d;
  }
  if (!plain) return t;
  const auto& m = *plain->session->model();
  t.device = backends::optionsFor(plain->backend, {}).device;
  std::vector<const Channel*> play;
  for (const auto& c : m.inputs)
    if (c.kind == ChannelKind::Playback) play.push_back(&c);
  for (std::size_t i = 0; i + 1 < play.size(); i += 2) {
    AudioPair pair;
    pair.first = static_cast<int>(i);
    pair.name = play[i]->userLabel.empty() ? std::format("Play {}/{}", i + 1, i + 2) : play[i]->userLabel;
    t.pairs.push_back(std::move(pair));
  }
  return t;
}

void App::saveLayout() {
  if (layoutFile_.empty()) return;
  if (auto r = layouts_.save(layoutFile_); !r) status_ = r.error().message;
  layoutDirty_ = false;
}

void App::markLayoutDirty() {
  layoutDirty_ = true;
  layoutChanged_ = std::chrono::steady_clock::now();
}

void App::floatControl(const std::string& id, bool changed, float value) {
  if (ImGui::IsItemActivated()) session().beginEdit(id);
  if (changed) (void)session().set(id, value);
  if (ImGui::IsItemDeactivated()) session().endEdit(id);
}

void App::toggleControl(const std::string& id, const char* label, float width, unsigned int color,
                        std::optional<ui::Icon> icon) {
  if (!session().param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const bool isOn = on(session(), id);
  ImGui::PushID(id.c_str());
  const ImVec2 size(width, ImGui::GetFrameHeight());
  if (icon ? ui::iconToggle("##t", *icon, isOn, size, color) : ui::toggle(label, isOn, size, color))
    (void)session().set(id, isOn ? 0.0f : 1.0f);
  if (icon && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label);
  ImGui::PopID();
}

void App::draw() {
  if (helpOpen_) controllerHelpKeys();
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus;
  ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::kSurfaceWindow);  // floating windows are a step lighter
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::Begin("##main", nullptr, flags);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  mainDrawList_ = ImGui::GetWindowDrawList();
  mainWindow_ = ImGui::GetCurrentWindow();

  const auto& model = session().model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  const float statusH = ImGui::GetFrameHeightWithSpacing();
  {
    Toolbar tb(toolbarBand_, false);  // an icon toolbar: no caption row; icons and hover texts say what each group is
    drawViewSwitch(tb);
    if (recorderView()) {
      recorder_.drawToolbar(tb);
      drawRightGroup(tb, nullptr);
    } else if (midiView()) {
      midi_->drawToolbar(tb);
      drawRightGroup(tb, nullptr);
    } else {
      drawDeviceSwitcher(tb);
      if (model) {
        if (!model->mixes.empty() && std::ranges::none_of(model->mixes, [&](const Mix& x) { return x.id == layout->mix; }))
          layout->mix = model->mixes.front().id;  // a mixer without "main" (Scarlett): its first mix
        if (!model->mixes.empty() && model->caps.routing) drawPageSwitch(tb, *model, *layout);
        if (pageOf(*model, *layout) == "mixer") drawToolbar(tb, *model, *layout);  // strip options
      }
      drawRightGroup(tb, model ? &*model : nullptr);
    }
    tb.finish();
  }
  if (recorderView()) {
    recorder_.drawBody(ImGui::GetContentRegionAvail().y - statusH);
  } else if (midiView()) {
    midi_->drawBody(ImGui::GetContentRegionAvail().y - statusH);
  } else if (model && pageOf(*model, *layout) == "routing") {
    drawRouterView(*model, ImGui::GetContentRegionAvail().y - statusH);
  } else if (model) {
    drawStrips(*model, *layout, ImGui::GetContentRegionAvail().y - statusH);
  } else {
    const auto& d = devices_[focus_];
    const auto* desc = backends::findBackend(d.backend);
    ImGui::TextUnformatted(std::format("{}: {}", deviceName(d), d.wasConnected ? "lost, looking for it again..."
                                                                               : "connecting...").c_str());
    if (desc) ImGui::TextDisabled("%s", desc->displayName.c_str());
    if (!session().log().empty()) ImGui::TextDisabled("%s", session().log().back().text.c_str());
    ImGui::TextDisabled("Other devices are in the switcher above; the MIDI view works without any.");
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - statusH - ImGui::GetStyle().WindowPadding.y);
  }
  drawStatusBar();
  ImGui::End();

  handleShortcuts(model ? &*model : nullptr, layout);
  if (showPrefs_) drawPrefsWindow();
  drawControllerHelp();
  drawReelLink();
  // ⌘, opens Settings, as everywhere on macOS.
  if (ImGui::GetIO().KeySuper && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) openPrefs(prefsPage_);
  if (showAbout_) {
    placeWindow(&showAbout_);
    drawAboutWindow(&showAbout_);
  }
  midi_->drawWindows();

  if (model) {
    if (showChannels_) {
      placeWindow(&showChannels_);
      drawChannelWindow(*model, *layout);
    }
  }
  liftFloatingWindows();
  // An empty part of the toolbar, under nothing else: dragging there moves the window.
  // Nothing in front of the toolbar (a popup, a floating window): where it's empty, dragging
  // may move the window (titleBarAt decides by the point clicked).
  toolbarEmptyHovered_ = mainWindow_ && GImGui->HoveredWindow == mainWindow_ && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
}

void App::openSysex() { midi_->showSysex(); }
void App::openInstruments() { midi_->showInstruments(); }
void App::openAddDevice() { midi_->showAddDevice(); }

void App::anchorWindow(const bool* flag) {
  // Under the button just drawn: right-aligned in the window's right half, left-aligned in
  // the left half (so it opens towards the middle, never off the window).
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const auto* vp = ImGui::GetMainViewport();
  const bool right = (a.x + b.x) * 0.5f > vp->WorkPos.x + vp->WorkSize.x * 0.5f;
  anchors_[flag] = {ImVec2(right ? b.x : a.x, b.y + 6.0f), ImVec2(right ? 1.0f : 0.0f, 0.0f)};
}

void App::placeWindow(const bool* flag) {
  if (auto it = anchors_.find(flag); it != anchors_.end())
    ImGui::SetNextWindowPos(it->second.first, ImGuiCond_Appearing, it->second.second);
}

bool App::titleBarAt(float x, float y) const {
  // Judged at the point clicked: in the band, off every control, nothing in front of it.
  // (Judging by the last frame's hover alone let a quick click on a control start a window
  // drag, and the app then missed the button's release.)
  return toolbarEmptyHovered_ && y < toolbarBand_.bottom && !toolbarBand_.onControl(x, y);
}

// Floating windows and menus get a soft shadow and an edge on the main window under them,
// so they stand apart from it (ImGui has no window shadows). Runs after every Begin of the
// frame; drawn into the main window's list, which is rendered beneath them.
void App::liftFloatingWindows() {
  if (!mainDrawList_) return;
  auto* dl = mainDrawList_;
  dl->PushClipRectFullScreen();
  for (ImGuiWindow* w : GImGui->Windows) {
    // Only real floating windows: not ImGui's invisible fallback ("Debug##Default"), nor one
    // that drew nothing this frame.
    if (w == mainWindow_ || !w->Active || w->Hidden || w->ParentWindow || w->IsFallbackWindow ||
        w->DrawList->VtxBuffer.Size == 0 || (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip)))
      continue;
    const ImVec2 a = w->Pos, b(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
    const float r = w->WindowRounding;
    constexpr int kLayers = 10;
    for (int i = kLayers; i >= 1; --i) {
      const float spread = static_cast<float>(i) * 2.2f;
      const float t = 1.0f - static_cast<float>(i) / (kLayers + 1);
      dl->AddRectFilled(ImVec2(a.x - spread, a.y - spread + 4.0f), ImVec2(b.x + spread, b.y + spread + 6.0f),
                        ImGui::GetColorU32(theme::kShadowFloating, 0.07f * t), r + spread);
    }
    dl->AddRect(ImVec2(a.x - 1.0f, a.y - 1.0f), ImVec2(b.x + 1.0f, b.y + 1.0f), theme::kBorderFloating, r + 1.0f, 0, 1.0f);
  }
  dl->PopClipRect();
}

// ---- X-Touch -----------------------------------------------------------------------

std::vector<const Channel*> App::shownStrips(const DeviceModel& m, const surface::DeviceLayout& layout) const {
  std::vector<const Channel*> out;
  for (const auto& ch : m.inputs) {
    if (!layout.isVisible(ch.number)) continue;
    // A pair shown as one strip is drawn by its first visible channel.
    if (auto soft = layout.softPartner(m, ch.number); soft && *soft < ch.number && layout.isVisible(*soft)) continue;
    if (layout.mergeStereo && ch.stereoPartner && *ch.stereoPartner < ch.number && layout.isVisible(*ch.stereoPartner))
      continue;
    out.push_back(&ch);
  }
  return out;
}

void App::stripSelection(int n) {
  // A click where there is no control selects the channel, as a MIDI track is selected.
  if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered())
    selectedInput_ = n;
  if (selectedInput_ != n) return;
  // The same outline as a selected MIDI track, just inside the strip's edge.
  const float th = 2.5f;
  const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
  auto* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), false);
  dl->AddRect(ImVec2(wp.x + th * 0.5f, wp.y + th * 0.5f), ImVec2(wp.x + ws.x - th * 0.5f, wp.y + ws.y - th * 0.5f),
              theme::kSelectPrimary, ImGui::GetStyle().ChildRounding, 0, th);
  dl->PopClipRect();
}

void App::connectLoopbacks() {
  auto lower = [](std::string t) {
    for (auto& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
  };
  auto firstNumber = [](const std::string& t) {
    int n = 0;
    bool in = false;
    for (const char c : t) {
      if (std::isdigit(static_cast<unsigned char>(c))) n = n * 10 + (c - '0'), in = true;
      else if (in) break;
    }
    return n;
  };
  std::map<std::string, RecorderAudio::Stream::Loopback> result;
  std::set<std::pair<std::string, std::string>> keep;
  const int instruments = midi_->instrumentsPair();
  for (const auto& t : recorder_.surfaceTracks()) {
    if (!t.audio || !lower(t.source).starts_with("usb") || firstNumber(t.source) - 1 == instruments) continue;
    auto& out = result[t.id];
    // The track's channel: its id is "in:<device id>:<channel>" (recordId).
    const auto colon = t.id.rfind(':');
    int n = 0;
    if (!t.id.starts_with("in:") || colon <= 3 ||
        std::from_chars(t.id.data() + colon + 1, t.id.data() + t.id.size(), n).ec != std::errc{}) {
      out.why = std::format("{}: add it again from the mixer to record it", t.source);
      continue;
    }
    const auto deviceId = t.id.substr(3, colon - 3);
    MixerSession* session = nullptr;
    for (auto& d : devices_)
      if (d.session->model() && d.session->model()->info.id == deviceId) session = d.session.get();
    if (!session) {
      out.why = std::format("The interface with {} isn't connected", t.source);
      continue;
    }
    const auto& m = *session->model();
    std::vector<int> channels{n};
    if (const auto* ch = m.input(n); ch && ch->stereoPartner) channels.push_back(*ch->stereoPartner);
    else if (t.source.contains('/')) channels.push_back(pairNeighbour(n));
    auto sendId = [](const std::string& aux, int c) { return std::format("mix.{}.input.{}.level", aux, c); };
    // A loopback that only this track sends to (connected before), else one nothing sends to.
    const Mix* chosen = nullptr;
    bool fresh = false;
    for (int pass = 0; pass < 2 && !chosen; ++pass)
      for (const auto& mix : m.mixes) {
        if (!lower(mix.hardwareLabel).starts_with("loopback")) continue;
        if (std::ranges::any_of(keep, [&](const auto& k) { return k.first == deviceId && k.second.starts_with("mix." + mix.id + "."); }))
          continue;  // taken by another track this frame
        std::vector<int> senders;
        for (const auto& in : m.inputs)
          if (auto v = session->getFloat(sendId(mix.id, in.number)); v && *v > 0.001f) senders.push_back(in.number);
        const bool ours = !senders.empty() && std::ranges::all_of(senders, [&](int c) { return std::ranges::contains(channels, c); });
        if ((pass == 0 && ours) || (pass == 1 && senders.empty())) {
          chosen = &mix;
          fresh = pass == 1;
          break;
        }
      }
    if (!chosen) {
      out.why = std::format("To record {}, Tormix needs a loopback of {} that nothing else is sent to", t.source, m.info.name);
      continue;
    }
    const float unity = static_cast<float>(dbToFader(0.0));
    for (const int c : channels) {
      const auto id = sendId(chosen->id, c);
      if (!session->param(id)) continue;
      if (auto v = session->getFloat(id); !v || std::abs(*v - unity) > 0.002f) (void)session->set(id, unity);
      keep.insert({deviceId, id});
    }
    if (fresh) {
      // A loopback just taken: its own level at 0 dB and on, so it records what plays.
      if (session->param("mix." + chosen->id + ".level")) (void)session->set("mix." + chosen->id + ".level", unity);
      if (session->param("mix." + chosen->id + ".mute")) (void)session->set("mix." + chosen->id + ".mute", 0.0f);
    }
    out.input = chosen->hardwareLabel;
  }
  // Sends Tormix turned on that no track needs now: off again.
  for (const auto& [deviceId, id] : loopbackSends_) {
    if (keep.contains({deviceId, id})) continue;
    for (auto& d : devices_)
      if (d.session->model() && d.session->model()->info.id == deviceId) (void)d.session->set(id, 0.0f);
  }
  loopbackSends_ = std::move(keep);
  midi_->setLoopbacks(std::move(result));
}

std::string App::recordId(const DeviceModel& m, int n) { return std::format("in:{}:{}", m.info.id, n); }

void App::toggleChannelRecord(const DeviceModel& m, const surface::DeviceLayout& layout, int n) {
  const auto* ch = m.input(n);
  if (!ch) return;
  const Channel* partner = nullptr;
  if (auto soft = layout.softPartner(m, n)) partner = m.input(*soft);
  else if (layout.mergeStereo && ch->stereoPartner && layout.isVisible(*ch->stereoPartner)) partner = m.input(*ch->stereoPartner);
  const auto name = partner ? pairLabel(layout.labelFor(*ch), layout.labelFor(*partner)) : layout.labelFor(*ch);
  const auto source = partner ? pairHardwareLabel(ch->hardwareLabel, partner->hardwareLabel) : ch->hardwareLabel;
  // Record on a channel not on the tape yet: put it there and mark it, in one click.
  const auto id = recordId(m, n);
  if (!recorder_.onTape(id)) {
    recorder_.addAudio(id, name, source);
    if (!recorder_.recordMarked(id)) recorder_.toggleRecordMark(id);
    return;
  }
  recorder_.toggleRecordMark(id);
}

std::filesystem::path App::defaultProjectsFolder() const {
  const auto dir = midi_->settingsDir();
  std::error_code ec;
  if (dir.empty() || !std::filesystem::equivalent(dir, tormix::platform::prefDir(), ec)) return dir / "Reels";
  const char* home = std::getenv("HOME");
#ifdef _WIN32
  if (!home) home = std::getenv("USERPROFILE");
#endif
  return home ? std::filesystem::path(home) / "Music" / "Tormix" : dir / "Reels";
}

std::filesystem::path App::projectsFolder() const {
  return layouts_.projectsFolder.empty() ? defaultProjectsFolder() : std::filesystem::path(layouts_.projectsFolder);
}

std::optional<RecorderView::AudioSide::ChannelMix> App::channelMix(const std::string& channel) {
  // "in:<device>:<n>": the device it was recorded from, focused or not.
  const auto colon = channel.rfind(':');
  if (!channel.starts_with("in:") || colon == std::string::npos || colon < 3) return std::nullopt;
  auto* s = sessionOf(channel.substr(3, colon - 3));
  if (!s || !s->model()) return std::nullopt;
  MixerSession& session = *s;
  const auto& m = *session.model();
  int n = 0;
  if (std::from_chars(channel.data() + colon + 1, channel.data() + channel.size(), n).ec != std::errc{}) return std::nullopt;
  const auto* ch = m.input(n);
  if (!ch) return std::nullopt;
  const auto& layout = layouts_.forDevice(m.info.id);
  const Channel* partner = nullptr;
  if (auto soft = layout.softPartner(m, n)) partner = m.input(*soft);
  else if (layout.mergeStereo && ch->stereoPartner && layout.isVisible(*ch->stereoPartner)) partner = m.input(*ch->stereoPartner);
  RecorderView::AudioSide::ChannelMix mix;
  const auto level = session.getFloat(std::format("mix.main.input.{}.level", n));
  if (level) mix.db = *level <= 0.0f ? -60.0 : std::max(-60.0, faderToDb(*level));
  mix.mute = on(session, std::format("mix.main.input.{}.mute", n));
  // Pan 0..1 on the device; a pair's balance is where its two pans sit together.
  auto pan = [&](int c) { return 2.0 * session.getFloat(std::format("mix.main.input.{}.pan", c)).value_or(0.5f) - 1.0; };
  if (partner) {
    const bool first = n < partner->number;
    // Hard left/right (-1/+1) sit at balance 0; both moved the same way move it.
    mix.pan = std::clamp((pan(first ? n : partner->number) + pan(first ? partner->number : n)) / 2.0, -1.0, 1.0);
  } else {
    mix.pan = pan(n);
  }
  return mix;
}

std::vector<RecorderView::AudioChoice> App::audioChoices() {
  std::vector<RecorderView::AudioChoice> out;
  const auto& model = session().model();
  if (!model) return out;
  const auto& m = *model;
  const auto& layout = layouts_.forDevice(m.info.id);
  for (const auto* ch : shownStrips(m, layout)) {
    const Channel* partner = nullptr;
    if (auto soft = layout.softPartner(m, ch->number)) partner = m.input(*soft);
    else if (layout.mergeStereo && ch->stereoPartner && layout.isVisible(*ch->stereoPartner)) partner = m.input(*ch->stereoPartner);
    out.push_back({recordId(m, ch->number),
                   partner ? pairLabel(layout.labelFor(*ch), layout.labelFor(*partner)) : layout.labelFor(*ch),
                   partner ? pairHardwareLabel(ch->hardwareLabel, partner->hardwareLabel) : ch->hardwareLabel});
  }
  return out;
}

void App::recordButton(const DeviceModel& m, const surface::DeviceLayout& layout, int n, float width) {
  const bool marked = recorder_.recordMarked(recordId(m, n));
  if (ui::iconToggle("##rec", ui::Icon::Record, marked, ImVec2(width, ImGui::GetFrameHeight()), theme::kStateRecord))
    toggleChannelRecord(m, layout, n);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(marked ? "Records when you press Record (the recorder).\nClick: no longer (it stays on the tape)"
                             : "Record: click to record this channel when you press Record.\n"
                               "Puts it on the recorder's tape too, if it isn't there yet");
}

void App::recordMenuItem(const DeviceModel& m, const surface::DeviceLayout& layout, int n) {
  ImGui::Separator();
  const auto id = recordId(m, n);
  bool here = recorder_.onTape(id);
  const bool holds = recorder_.hasRecording(id);
  ImGui::BeginDisabled(here && holds);
  if (ImGui::Checkbox("In the recorder", &here)) {
    if (here) {
      for (const auto& c : audioChoices())
        if (c.id == id) recorder_.addAudio(c.id, c.name, c.source);
    } else {
      recorder_.removeTrack(id);
    }
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextDisabled(here && holds ? "it holds a recording: remove it in the recorder" : "an audio track on the tape");
  bool marked = recorder_.recordMarked(id);
  if (ImGui::Checkbox("Record", &marked)) toggleChannelRecord(m, layout, n);
  ImGui::SameLine();
  ImGui::TextDisabled("records when you press Record (red line on the fader)");
}

int App::selectedStrip(const DeviceModel& m, const surface::DeviceLayout& layout) {
  // Only a channel that is shown as a strip (the first of a pair) counts.
  for (const auto* ch : shownStrips(m, layout))
    if (ch->number == selectedInput_) return selectedInput_;
  return selectedInput_ = 0;
}

void App::stepInput(const DeviceModel& m, const surface::DeviceLayout& layout, int by) {
  const auto strips = shownStrips(m, layout);
  if (strips.empty()) return;
  const auto it = std::ranges::find(strips, selectedStrip(m, layout), &Channel::number);
  const int n = static_cast<int>(strips.size());
  const int i = it == strips.end() ? (by > 0 ? 0 : n - 1) : std::clamp(static_cast<int>(it - strips.begin()) + by, 0, n - 1);
  selectedInput_ = strips[static_cast<std::size_t>(i)]->number;
}

void App::toggleSelectedInput(const DeviceModel& m, const surface::DeviceLayout& layout, const char* what) {
  const int n = selectedStrip(m, layout);
  if (!n) {
    status_ = "Select a channel first: click its strip";
    return;
  }
  const auto id = std::format("mix.main.input.{}.{}", n, what);
  if (!session().param(id)) return;
  const float v = on(session(), id) ? 0.0f : 1.0f;
  for (const auto& i : surface::linkedTargets(layout, m, id)) (void)session().set(i, v);
}

NowPlaying App::recorderScreen() {
  // The MPC's screen in the recorder view: what the tape does, where it is, ARMED.
  NowPlaying n;
  if (const double left = recorder_.preRollLeft(); left > 0) {  // the pre-roll: time to the punch-in
    n.performance = "Pre-roll";
    n.track = std::format("-{:.1f}", left);
    n.sound = "to the punch-in";
    return n;
  }
  n.performance = recorder_.recording() ? "Recording" : recorder_.playing() ? "Playing" : "Recorder";
  const auto tenths = static_cast<long long>(std::max(0.0, recorder_.position()) * 10.0);
  n.track = std::format("{:02}:{:02}.{}", tenths / 600, tenths / 10 % 60, tenths % 10);
  n.sound = recorder_.armed() ? "ARMED" : "";
  n.hasSounds = true;
  return n;
}

NowPlaying App::mixerScreen() {
  // The MPC's screen in the mixer view: the mix the faders control; the selected channel
  // and its level there (else the mix's own level).
  NowPlaying n;
  n.none = "No channel";
  const auto& model = session().model();
  if (!model || model->mixes.empty()) {
    n.performance = "Mixer";
    n.none = "No mixer";
    return n;
  }
  const auto& m = *model;
  auto& layout = layouts_.forDevice(m.info.id);
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string mixName = mix != m.mixes.end() ? layout.mixLabelFor(*mix) : layout.mix;
  auto level = [&](const std::string& id) {
    const auto* p = session().param(id);
    return p ? formatValue(*p) : std::string("-");
  };
  const int sel = selectedStrip(m, layout);
  const auto* ch = sel ? m.input(sel) : nullptr;
  if (!ch) {
    n.performance = "Mixer";
    n.track = mixName;
    n.sound = level(std::format("mix.{}.level", layout.mix));
    return n;
  }
  n.performance = mixName;
  const Channel* partner = nullptr;
  if (auto soft = layout.softPartner(m, sel)) partner = m.input(*soft);
  else if (layout.mergeStereo && ch->stereoPartner && layout.isVisible(*ch->stereoPartner)) partner = m.input(*ch->stereoPartner);
  n.track = partner ? pairLabel(layout.labelFor(*ch), layout.labelFor(*partner)) : layout.labelFor(*ch);
  n.sound = level(std::format("mix.{}.input.{}.level", layout.mix, sel));
  if (on(session(), std::format("mix.main.input.{}.mute", sel))) n.sound += "  Mute";
  if (on(session(), std::format("mix.main.input.{}.solo", sel))) n.sound += "  Solo";
  return n;
}

void App::markOnSurface() {
  if (!markStrip_) return;
  const ImVec2 wp = ImGui::GetWindowPos();
  const float w = ImGui::GetWindowWidth();
  auto* dl = ImGui::GetWindowDrawList();
  dl->PushClipRect(wp, ImVec2(wp.x + w, wp.y + 4), false);
  dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + theme::kSizeMark), theme::kSurfaceMark);
  dl->PopClipRect();
  if (ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + w, wp.y + 6))) ImGui::SetTooltip("On the controllers' faders");
}

std::string App::auxMix(const DeviceModel& m, const surface::DeviceLayout& layout) {
  // The aux mix on the faders; else the last one shown; else the first ticked one.
  if (layout.mix != "main") return layout.mix;
  if (!layout.lastAux.empty()) return layout.lastAux;
  for (const auto& mix : m.mixes)
    if (layout.activeRoutes.contains(mix.id)) return mix.id;
  return {};
}

float App::midiMeter(const std::string& track) {
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const auto count = midi_->trackActivity(track);
  auto& seen = midiSeen_[track];
  if (seen.first != count) seen = {count, now};
  return now - seen.second < 0.12 ? 0.5f : 0.0f;  // about -6 dB: a blink, not a level
}

surface::SurfaceSnapshot App::surfaceSnapshot(const surface::XTouch& unit) {
  surface::SurfaceSnapshot snap;
  snap.page = unit.page();
  using V = surface::SurfaceSnapshot::View;
  snap.view = midiView() ? V::Midi : recorderView() ? V::Recorder : V::Mixer;
  snap.performances = midi_->performanceNames();
  snap.currentPerformance = midi_->currentPerformance();
  for (std::size_t i = 0; i < snap.fLit.size(); ++i) {
    const int n = static_cast<int>(i);
    snap.fLit[i] = snap.view == V::Midi       ? n < static_cast<int>(snap.performances.size())
                   : snap.view == V::Recorder ? false
                                              : n < static_cast<int>(session().scenes().size());
    snap.fCurrent[i] = snap.view == V::Midi && snap.currentPerformance == n;
    snap.slotLit[i] = midi_->soundSlotStored(n);
    snap.slotCurrent[i] = midi_->soundSlotPlaying(n);
  }
  snap.performanceModified = midi_->performanceModified();
  std::tie(snap.soundTrack, snap.soundText) = midi_->selectedSound();
  const auto& model = session().model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  if (model) {
    snap.master = session().getFloat(std::format("mix.{}.level", layout->mix));
    if (snap.view == V::Mixer && layout->mix != "main") snap.view = V::Aux;
    if (const auto aux = auxMix(*model, *layout); !aux.empty())
      for (const auto& mix : model->mixes)
        if (mix.id == aux) {
          snap.auxName = layout->mixLabelFor(mix);
          if (const auto* p = session().param(std::format("mix.{}.level", aux))) snap.auxValue = formatValue(*p);
        }
  }
  // By name: positional, a new field slips everything after it (the jog wheel stopped once).
  snap.transport = {.playing = recorder_.playing(),
                    .recording = recorder_.recording(),
                    .armed = recorder_.armed(),
                    .showTime = recorderView() || recorder_.playing(),
                    .position = recorder_.position(),
                    .preRoll = recorder_.preRollLeft(),
                    .loop = recorder_.looping(),
                    .click = recorder_.tempo().click,
                    .jogMovesTape = recorderView()};
  if (recorder_.tempo().bars) {  // the counter in bars: bar, beat, 16th, tick (120 a 16th)
    const auto& tempo = recorder_.tempo();
    const double pos = recorder_.position();
    const auto [bar, beat] = tempo.barBeat(pos);
    const auto mark = tempo.at(pos);
    const int subs = std::max(1, 16 / mark.unit);  // 16ths a beat
    const double inBeat = tempo.beatAt(pos) - std::floor(tempo.beatAt(pos) + 1e-9);
    const double sub = std::max(0.0, inBeat) * subs;
    snap.transport.bars = true;
    snap.transport.bar = bar;
    snap.transport.beat = beat;
    snap.transport.sixteenth = static_cast<int>(sub) + 1;
    snap.transport.tick = static_cast<int>((sub - std::floor(sub)) * 120.0);
  }
  if (snap.page == surface::SurfacePage::MidiTracks && recorderView()) {
    // The master fader: the tape's master.
    const double mdb = recorder_.masterDb();
    snap.master = static_cast<float>(mdb <= -60.0 ? 0.0 : dbToFader(mdb));
    // The recorder's tracks, as its lanes show them: MIDI tracks keep their MIDI strip (volume,
    // encoder); audio tracks get their playback volume and pan. Mute and REC are the tape's.
    const auto midiStrips = midi_->surfaceStrips(unit.encoderMode());
    for (const auto& t : recorder_.surfaceTracks()) {
      surface::SurfaceStrip st;
      if (!t.audio)
        if (auto it = std::ranges::find(midiStrips, t.id, &surface::SurfaceStrip::id); it != midiStrips.end()) st = *it;
      st.id = t.id;
      st.name = t.name;
      st.color = t.color;
      st.mute = t.mute;
      st.solo = false;
      st.record = t.record;
      st.selected = t.selected;
      st.level = t.audio ? std::max(midi_->recorderAudio().level(t.id), midi_->recorderAudio().playLevel(t.id)) : midiMeter(t.id);
      if (t.audio) {
        st.fader = static_cast<float>(t.volumeDb <= -60.0 ? 0.0 : dbToFader(t.volumeDb));
        st.value = t.volumeDb <= -60.0 ? std::string("off") : std::format("{:+.1f}dB", t.volumeDb);
        st.detail = t.source;
        if (unit.encoderMode() == surface::EncoderMode::Pan) {
          const int pct = static_cast<int>(std::lround(t.pan * 100.0));
          st.knob = static_cast<float>((t.pan + 1.0) * 0.5);
          st.knobCentred = true;
          st.knobText = pct == 0 ? "C" : pct < 0 ? std::format("L{}", -pct) : std::format("R{}", pct);
        }
      }
      snap.strips.push_back(std::move(st));
    }
    return snap;
  }
  if (snap.page == surface::SurfacePage::MidiTracks) {
    snap.strips = midi_->surfaceStrips(unit.encoderMode());
    for (auto& st : snap.strips) {
      st.record = recorder_.recordMarked(st.id);
      st.level = midiMeter(st.id);
    }
    return snap;
  }
  if (!model) return snap;
  const auto& m = *model;
  for (const auto* ch : shownStrips(m, *layout)) {
    const int n = ch->number;
    surface::SurfaceStrip s;
    s.id = std::to_string(n);
    s.selected = n == selectedInput_;
    s.record = recorder_.recordMarked(recordId(m, n));
    const Channel* partner = nullptr;
    if (auto soft = layout->softPartner(m, n)) partner = m.input(*soft);
    else if (layout->mergeStereo && ch->stereoPartner && layout->isVisible(*ch->stereoPartner)) partner = m.input(*ch->stereoPartner);
    s.name = partner ? pairLabel(layout->labelFor(*ch), layout->labelFor(*partner)) : layout->labelFor(*ch);
    if (const auto c = channelColor(n)) {
      s.color = *c;
    } else {
      const ImU32 k = kindColor(ch->kind);  // ImGui colours are ABGR
      s.color = ((k & 0xFF) << 16) | (k & 0xFF00) | ((k >> 16) & 0xFF);
    }
    const std::string levelId = std::format("mix.{}.input.{}.level", layout->mix, n);
    if (const auto* p = session().param(levelId)) {
      s.fader = session().getFloat(levelId);
      s.value = formatValue(*p);
    }
    s.mute = on(session(), std::format("mix.main.input.{}.mute", n));
    s.solo = on(session(), std::format("mix.main.input.{}.solo", n));
    s.level = std::max(session().meter(ch->id).value_or(0.0f), partner ? session().meter(partner->id).value_or(0.0f) : 0.0f);
    s.detail = partner ? pairHardwareLabel(ch->hardwareLabel, partner->hardwareLabel) : ch->hardwareLabel;  // "In 5/6"
    // The encoder, in the current mode.
    switch (unit.encoderMode()) {
      case surface::EncoderMode::Pan: {
        const std::string panA = std::format("mix.main.input.{}.pan", n);
        if (partner) {
          const std::string panB = std::format("mix.main.input.{}.pan", partner->number);
          if (session().param(panA) && session().param(panB)) {
            const bool aFirst = n < partner->number;
            const float l = session().getFloat(aFirst ? panA : panB).value_or(0.0f);
            const float r = session().getFloat(aFirst ? panB : panA).value_or(1.0f);
            const float w = surface::widthFromPans(l, r);
            s.knob = w;
            s.knobText = std::format("W{:.0f}%", static_cast<double>(w * 100.0f));
          }
        } else if (session().param(panA)) {
          const float p = session().getFloat(panA).value_or(0.5f);
          const int pct = static_cast<int>(std::lround((p - 0.5f) * 200.0f));
          s.knob = p;
          s.knobCentred = true;
          s.knobText = pct == 0 ? "C" : pct < 0 ? std::format("L{}", -pct) : std::format("R{}", pct);
        }
        break;
      }
      case surface::EncoderMode::Track: {
        const std::string in = std::format("input.{}", n);
        if (const auto* gp = session().param(in + ".gain"); gp && hasPreamp(n, ch->kind)) {
          s.knob = session().getFloat(in + ".gain");
          s.knobText = formatValue(*gp);
        } else if (const auto* tp = session().param(in + ".trim"); tp && hasTrim(n, ch->kind)) {
          s.knob = session().getFloat(in + ".trim");
          s.knobCentred = true;
          s.knobText = formatValue(*tp);
        }
        break;
      }
      case surface::EncoderMode::Send:
        if (const auto* aux = sendAux(m, *layout)) {
          const std::string id = std::format("mix.{}.input.{}.level", aux->id, n);
          if (const auto* p = session().param(id)) {
            s.knob = session().getFloat(id);
            s.knobText = formatValue(*p);
          }
        }
        break;
      default: break;  // INST, PLUG-IN, EQ: nothing on a mixer channel
    }
    snap.strips.push_back(std::move(s));
  }
  return snap;
}

bool App::applyRecorderSurface(const surface::SurfaceAction& a) {
  // A strip in the recorder: true when handled here; false sends it on to the MIDI track (its
  // MIDI volume and encoder). The master fader is the tape's master.
  using K = surface::SurfaceAction::Kind;
  if (a.kind == K::Master) {
    recorder_.setMasterDb(a.value <= 0.0f ? -60.0 : std::clamp(faderToDb(a.value), -60.0, 6.0));
    return true;
  }
  if (a.kind == K::MasterTouch || a.kind == K::MasterRelease) return true;
  const auto tracks = recorder_.surfaceTracks();
  const auto it = std::ranges::find(tracks, a.strip, &RecorderView::SurfaceTrack::id);
  if (it == tracks.end()) return false;
  switch (a.kind) {
    case K::Mute: recorder_.toggleMute(a.strip); return true;
    case K::Solo: recorder_.note("The recorder has no solo: mute the others"); return true;
    case K::Select:
      recorder_.select(a.strip);
      return it->audio;  // a MIDI track is selected in the MIDI view too
    default: break;
  }
  if (!it->audio) return false;
  switch (a.kind) {
    case K::Fader: recorder_.setVolume(a.strip, a.value <= 0.0f ? -60.0 : std::max(-60.0, faderToDb(a.value))); break;
    case K::Encoder:
      if (a.mode == surface::EncoderMode::Pan) recorder_.setPan(a.strip, it->pan + 0.02 * a.delta);
      break;
    case K::EncoderPush:
      if (a.mode == surface::EncoderMode::Pan) recorder_.setPan(a.strip, 0.0);
      break;
    default: break;
  }
  return true;
}

void App::applySurface(const surface::SurfaceAction& a) {
  using K = surface::SurfaceAction::Kind;
  const auto& model = session().model();
  auto* layout = model ? &layouts_.forDevice(model->info.id) : nullptr;
  if (a.kind == K::Command) {
    run(a.command, model ? &*model : nullptr, layout);
    return;
  }
  if (a.kind == K::Record) {
    // A strip's REC: mark its track to record. Mixer channels as audio tracks come later.
    if (a.page == surface::SurfacePage::MidiTracks) recorder_.toggleRecordMark(a.strip);
    else if (model && layout) toggleChannelRecord(*model, *layout, std::stoi(a.strip));
    return;
  }
  if (a.kind == K::Scrub) {  // the jog wheel in the recorder: free, half a second a click; in bars, a beat (Shift: finer)
    recorder_.jog(a.delta, a.value > 0.5f);
    return;
  }
  if (a.kind == K::Zoom) {  // the jog wheel in zoom mode: around the playhead
    recorder_.zoomBy(std::pow(a.value > 0.5f ? 1.03 : 1.15, a.delta));
    return;
  }
  if (a.kind == K::JogZoom) {
    recorder_.note(a.value > 0.5f ? "Jog wheel: zoom (ZOOM or the jog's push again: the playhead)" : "Jog wheel: the playhead");
    return;
  }
  if (a.kind == K::SoundBrowse) {
    midi_->browseSelectedSound(a.delta);
    return;
  }
  if (a.kind == K::SoundLoad) {
    midi_->loadSelectedSound();
    return;
  }
  if (a.kind == K::AuxLevel) {
    if (!model || !layout) return;
    const auto aux = auxMix(*model, *layout);
    if (aux.empty()) return;
    const auto id = std::format("mix.{}.level", aux);
    if (!session().param(id)) return;
    const float v = std::clamp(session().getFloat(id).value_or(0.0f) + 0.01f * static_cast<float>(a.delta), 0.0f, 1.0f);
    (void)session().set(id, v);
    return;
  }
  if (a.kind == K::RecallPerformance) {
    midi_->recallFromSurface(a.delta);
    return;
  }
  if (a.kind == K::RecallSlot) {
    status_ = midi_->recallSoundSlot(a.delta);
    return;
  }
  if (a.kind == K::StoreSlot) {
    status_ = midi_->storeSoundSlot(a.delta);
    return;
  }
  if (a.kind == K::RecallScene) {
    const auto& scenes = session().scenes();
    if (!model || !model->caps.scenes) {
      status_ = std::format("F{}: {} has no scenes", a.delta + 1, model ? model->info.name : std::string("no mixer connected"));
    } else if (scenes.empty()) {
      (void)session().requestScenes();
      status_ = "Reading the mixer's scenes ... press again";
    } else if (a.delta < static_cast<int>(scenes.size())) {
      recallScene(*model, *layout, scenes[static_cast<std::size_t>(a.delta)]);
    }
    return;
  }
  if (a.page == surface::SurfacePage::MidiTracks && recorderView() && applyRecorderSurface(a)) return;
  if (!model) {
    if (a.page == surface::SurfacePage::MidiTracks) midi_->applySurface(a);
    return;
  }
  const auto& m = *model;
  // Begin/set/end an edit on these ids (with the software-linked partner).
  auto edit = [&](const std::string& id, K k, float v) {
    const auto ids = surface::linkedTargets(*layout, m, id);
    for (const auto& i : ids) {
      if (k == K::FaderTouch || k == K::MasterTouch) session().beginEdit(i);
      else if (k == K::FaderRelease || k == K::MasterRelease) session().endEdit(i);
      else (void)session().set(i, v);
    }
  };
  switch (a.kind) {
    case K::Master:
    case K::MasterTouch:
    case K::MasterRelease: edit(std::format("mix.{}.level", layout->mix), a.kind, a.value); return;
    default: break;
  }
  if (a.page == surface::SurfacePage::MidiTracks) {
    midi_->applySurface(a);
    return;
  }
  const std::string n = a.strip;
  switch (a.kind) {
    case K::Fader:
    case K::FaderTouch:
    case K::FaderRelease: edit(std::format("mix.{}.input.{}.level", layout->mix, n), a.kind, a.value); break;
    case K::Mute:
    case K::Solo: {
      const std::string id = std::format("mix.main.input.{}.{}", n, a.kind == K::Mute ? "mute" : "solo");
      edit(id, K::Fader, on(session(), id) ? 0.0f : 1.0f);
      break;
    }
    case K::Encoder:
    case K::EncoderPush: {
      const int ch = std::stoi(n);
      const auto* channel = m.input(ch);
      if (!channel) break;
      const bool push = a.kind == K::EncoderPush;
      auto nudge = [&](const std::string& id, float step, float pushTo) {
        if (!session().param(id)) return;
        const float v = push ? pushTo : std::clamp(session().getFloat(id).value_or(0.0f) + step * static_cast<float>(a.delta), 0.0f, 1.0f);
        for (const auto& i : surface::linkedTargets(*layout, m, id)) (void)session().set(i, v);
      };
      switch (a.mode) {
        case surface::EncoderMode::Pan: {
          // A pair linked on the device: the knob is its width. Linked only in Tormix: pan stays
          // per channel (as on screen), so the touched channel's own.
          const Channel* partner = nullptr;
          if (layout->mergeStereo && channel->stereoPartner && layout->isVisible(*channel->stereoPartner))
            partner = m.input(*channel->stereoPartner);
          const std::string panA = std::format("mix.main.input.{}.pan", ch);
          if (!partner) {
            if (session().param(panA)) {
              const float v = push ? 0.5f : std::clamp(session().getFloat(panA).value_or(0.5f) + 0.01f * static_cast<float>(a.delta), 0.0f, 1.0f);
              (void)session().set(panA, v);
            }
            break;
          }
          const int first = std::min(ch, partner->number), second = std::max(ch, partner->number);
          const auto panL = std::format("mix.main.input.{}.pan", first), panR = std::format("mix.main.input.{}.pan", second);
          if (!session().param(panL) || !session().param(panR)) break;
          const float w0 = surface::widthFromPans(session().getFloat(panL).value_or(0.0f), session().getFloat(panR).value_or(1.0f));
          const float w = push ? 1.0f : std::clamp(w0 + 0.02f * static_cast<float>(a.delta), 0.0f, 1.0f);
          const auto [l, r] = surface::pansForWidth(w);
          (void)session().set(panL, l);
          (void)session().set(panR, r);
          for (const int c : {first, second})
            if (const auto id = std::format("input.{}.x.stereopan", c); session().param(id)) (void)session().set(id, w);
          break;
        }
        case surface::EncoderMode::Track: {
          const std::string in = std::format("input.{}", ch);
          if (hasPreamp(ch, channel->kind)) {
            if (!push) (void)session().set(in + ".gain", std::clamp(session().getFloat(in + ".gain").value_or(0.0f) +
                                                                       static_cast<float>(a.delta) / 150.0f, 0.0f, 1.0f));
          } else if (hasTrim(ch, channel->kind)) {
            nudge(in + ".trim", 1.0f / 96.0f, 0.5f);  // trim: push = 0 dB
          }
          break;
        }
        case surface::EncoderMode::Send: {
          const auto routes = activeRoutes(m, *layout);
          if (push) {  // next aux
            if (routes.empty()) break;
            auto it = std::ranges::find_if(routes, [&](const Mix* x) { return x->id == sendAux_; });
            sendAux_ = (it == routes.end() || it + 1 == routes.end()) ? routes.front()->id : (*(it + 1))->id;
            status_ = std::format("X-Touch sends to {}", sendAux(m, *layout)->label);
            break;
          }
          if (const auto* aux = sendAux(m, *layout)) nudge(std::format("mix.{}.input.{}.level", aux->id, ch), 0.01f, 0.0f);
          break;
        }
        default: break;
      }
      break;
    }
    case K::Select: selectedInput_ = std::stoi(n); break;
    default: break;
  }
}

const Mix* App::sendAux(const DeviceModel& m, const surface::DeviceLayout& layout) {
  const auto routes = activeRoutes(m, layout);
  if (routes.empty()) return nullptr;
  for (const auto* r : routes)
    if (r->id == sendAux_) return r;
  // Not chosen yet (or no longer used): the aux last shown on the faders, else the first.
  for (const auto* r : routes)
    if (r->id == layout.lastAux) {
      sendAux_ = r->id;
      return r;
    }
  sendAux_ = routes.front()->id;
  return routes.front();
}

std::size_t App::controllerDevice() {
  auto hasMixer = [&](std::size_t i) {
    const auto& m = devices_[i].session->model();
    return m && !m->mixes.empty();
  };
  if (devices_.empty()) return 0;
  auto take = [&](std::size_t i) {
    surfaceDevice_ = devices_[i].backend;
    return i;
  };
  if (hasMixer(focus_)) return take(focus_);
  const auto last = deviceIndex(surfaceDevice_);
  if (last && hasMixer(*last)) return *last;
  for (std::size_t i = 0; i < devices_.size(); ++i)
    if (hasMixer(i)) return take(i);
  // None has a mixer right now (e.g. the mixer is reconnecting): keep the last one.
  return last.value_or(focus_);
}

void App::updateSurface() {
  // Everything below works on session(): point it at the controller's device meanwhile.
  const FocusOn focusOn(focus_, controllerDevice());
  // While a firmware update is sent (it may be the X-Touch's own), send it nothing.
  if (midi_ && midi_->updatingFirmware()) return;
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const auto appPage = midiView() || recorderView() ? surface::SurfacePage::MidiTracks : surface::SurfacePage::Inputs;
  surfaceRanges_.clear();
  std::vector<std::pair<int, int>> trackRanges;
  // The controllers bank together (the user's choice, 2026-12-04): the one that moved this
  // frame leads; else the first connected one.
  std::optional<std::array<int, 2>> banked, first;
  for (auto& sp : surfaces_) {
    auto& s = *sp;
    const auto banksBefore = s.unit.banks();
    if (s.link->poll()) {
      s.unit.setGreeting(std::format("TOR  {}", tormix::version()));
      s.unit.reset();
      status_ = std::format("{} connected", s.unit.model().name);
    }
    s.unit.setTime(now);
    s.unit.setAppPage(appPage);
    for (const auto& msg : s.link->take()) {
      if (helpOpen_) {  // the help: only what it would do (Shift and Option still count as held)
        if (auto h = surface::explainSurface(s.unit, msg)) {
          bool learned = false;
          if (h->free)  // a free button may have a command learned onto it
            if (const auto* t = midi_->triggerOn(s.link->portName(), msg))
              if (const auto* info = surface::commandInfo(t->command)) {
                h->title = std::string(info->label);
                h->text = std::string(info->description);
                h->command = info->command;
                h->free = false;
                learned = true;
              }
          std::string device(s.unit.model().name);
          if (const auto cut = device.find(" ("); cut != std::string::npos) device.resize(cut);
          addHelpCard({ui::Icon::Controller, device, h->control, h->title, h->text, h->other, h->views,
                       keyTextFor(h->command), h->free ? "free" : learned ? "learned" : "built-in"});
        }
        if (const auto e = surface::mackie::decode(msg); e && e->kind == surface::mackie::Event::Kind::Button)
          if (const auto meant = s.unit.model().button(e->index);
              meant && (*meant == surface::mackie::note::Shift || *meant == surface::mackie::note::Option))
            (void)s.unit.handle(msg);
        continue;
      }
      for (const auto& act : s.unit.handle(msg)) applySurface(act);
    }
    if (!s.link->connected()) continue;
    s.link->send(s.unit.update(surfaceSnapshot(s.unit)));
    if (s.unit.banks() != banksBefore) banked = s.unit.banks();
    if (!first) first = s.unit.banks();
    if (s.unit.page() == surface::SurfacePage::Inputs) surfaceRanges_.emplace_back(s.unit.bankStart(), s.unit.shownCount());
    else trackRanges.emplace_back(s.unit.bankStart(), s.unit.shownCount());
  }
  if (const auto to = banked ? banked : first)
    for (auto& sp : surfaces_) sp->unit.setBanks(*to);
  midi_->setSurfaceRanges(trackRanges);
}

bool App::anySurfaceConnected() const {
  return std::ranges::any_of(surfaces_, [](const auto& s) { return s->link->connected(); });
}

std::vector<std::string> App::connectedSurfaceUnits() const {
  std::vector<std::string> out;
  for (const auto& s : surfaces_)
    if (s->link->connected()) out.emplace_back(s->unit.model().id);
  return out;
}

void App::syncSurfaces() {
  const auto& cs = layouts_.controller;
  if (portProbe_) portProbe_->poll();  // the port list in the settings follows units coming and going
  // One surface per setting (a removed one is blanked and let go).
  while (surfaces_.size() > cs.surfaces.size()) {
    auto& s = *surfaces_.back();
    if (s.link->connected()) s.link->send(s.unit.blank());
    surfaces_.pop_back();
  }
  while (surfaces_.size() < cs.surfaces.size()) {
    auto s = std::make_unique<Surface>();
    s->link = std::make_unique<XTouchLink>(midiAllowed_, cs.surfaces[surfaces_.size()].port);
    surfaces_.push_back(std::move(s));
  }
  for (std::size_t i = 0; i < surfaces_.size(); ++i) {
    auto& s = *surfaces_[i];
    const auto& set = cs.surfaces[i];
    const auto* model = surface::surfaceModel(set.unit);
    if (model && model->id != s.unit.model().id) {
      if (s.link->connected()) s.link->send(s.unit.blank());
      s.unit.setModel(*model);
    }
    // The same port twice: only the first one opens it.
    const bool dup = std::ranges::any_of(cs.surfaces.begin(), cs.surfaces.begin() + static_cast<std::ptrdiff_t>(i),
                                         [&](const surface::SurfaceSettings& o) { return o.enabled && o.port == set.port; });
    const bool use = set.enabled && model && !dup && !(cs.releaseForDaw && dawHolds());
    if (s.link->inUse() && !use && s.link->connected()) s.link->send(s.unit.blank());
    s.link->configure(use, set.port);
  }
}

// ---- Controller and DAW --------------------------------------------------------------

constexpr ImU32 kControllerOn = theme::kStateOn;  // controller connected / switched on

bool App::dawHolds() const { return !dawWatch_.running().empty() && dawOverride_ != dawWatch_.running(); }

float App::controllerButtonsWidth() const {
  float w = ui::iconSegmentWidth();  // the controller
  if (const auto p = deviceProblems(); !p.empty())
    w += ImGui::CalcTextSize(p.front().c_str()).x + ImGui::GetStyle().ItemSpacing.x;
  const auto& cs = layouts_.controller;
  const bool anyOn = std::ranges::any_of(cs.surfaces, &surface::SurfaceSettings::enabled);
  if (dawHolds() && ((anyOn && cs.releaseForDaw) || cs.pauseMidiForDaw))
    w += ImGui::CalcTextSize(std::format("Paused for {}", dawWatch_.running()).c_str()).x +
         ImGui::CalcTextSize("Take over").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x * 2;
  return w;
}

void App::drawControllerButtons() {
  const auto& cs = layouts_.controller;
  const bool anyOn = std::ranges::any_of(cs.surfaces, &surface::SurfaceSettings::enabled);
  if (dawHolds() && ((anyOn && cs.releaseForDaw) || cs.pauseMidiForDaw)) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Paused for %s", dawWatch_.running().c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s is running and uses the same devices, so this app has let go of%s%s.\nIt takes over again when %s quits.",
                        dawWatch_.running().c_str(), anyOn && cs.releaseForDaw ? " the controller" : "",
                        cs.pauseMidiForDaw ? (anyOn && cs.releaseForDaw ? " and paused its MIDI routing" : " (paused its MIDI routing)") : "",
                        dawWatch_.running().c_str());
    ImGui::SameLine();
    if (ImGui::Button("Take over")) dawOverride_ = dawWatch_.running();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Use the controller and MIDI routing anyway, while %s runs.\nNotes may then sound twice (from both programs).",
                        dawWatch_.running().c_str());
    ImGui::SameLine();
  }
  if (const auto problems = deviceProblems(); !problems.empty()) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", problems.front().c_str());
    if (ImGui::IsItemHovered()) {
      std::string all;
      for (const auto& p : problems) all += (all.empty() ? "" : "\n") + p;
      ImGui::SetTooltip("%s", all.c_str());
    }
    ImGui::SameLine();
  }
  const bool active = anySurfaceConnected();
  if (ui::iconSegment("##controller", ui::Icon::Controller, false, active ? kControllerOn : kNeutralOn, ui::Seg::Only))
    openPrefs(Prefs::Controller);
  if (ImGui::IsItemHovered()) {
    std::string text;
    for (std::size_t i = 0; i < cs.surfaces.size(); ++i) {
      const auto* m = surface::surfaceModel(cs.surfaces[i].unit);
      const bool on = i < surfaces_.size() && surfaces_[i]->link->connected();
      const char* state = !cs.surfaces[i].enabled              ? "off"
                          : on                                 ? "connected"
                          : dawHolds() && cs.releaseForDaw     ? "paused while a DAW runs"
                                                               : "not found";
      text += std::format("\n{}: {}", m ? m->name : "?", state);
    }
    ImGui::SetTooltip("Control surfaces%s", text.empty() ? ": none (click to add one)" : text.c_str());
  }
}

namespace {
using Row = std::pair<const char*, const char*>;
constexpr auto kKeyLab = std::to_array<Row>({
    {"Faders 1-8, select buttons, Solo, Mute", "the strips"},
    {"Select button held a second", "MIDI and recorder: the select buttons become the track's 8 sound slots, and back"},
    {"Save, then a slot", "store the track's sound in that slot (the same again empties it)"},
    {"Encoders 1-8", "the strips"},
    {"< > below the display", "what the encoders do: Pan, Track, Send, Plug-in, EQ"},
    {"Part 1 / Part 2", "move the faders along"},
    {"Jog wheel", "the selected track's sound (push: load it); in the recorder the playhead (push: zoom)"},
    {"Rewind / Forward", "wind back / forward"},
    {"Stop, Play, Record", "the recorder: stop, play / pause, record"},
    {"Loop", "loop between the markers"},
    {"Punch In / Punch Out", "punch in / out"},
    {"Save", "save the performance (in slot mode: store a sound)"},
    {"Fader 9", "the level of the mix the faders control"},
    {"Encoder 9", "the aux mix's level"},
    {"Display", "what you move; else the performance and track"},
    {"Metro, Undo", "free"},
});
constexpr auto kMap = std::to_array<Row>({
    {"Faders, Mute, Solo, Select, REC, encoders", "the strips (REC: record on its track)"},
    {"Bank / Channel", "move the faders along"},
    {"Pan, Track, Send, Inst, Plug-in, EQ", "what the encoders do"},
    {"Inputs, MIDI Tracks, Global View", "what the faders show"},
    {"F1 - F8", "mixer: scenes 1-8; MIDI: performances 1-8; recorder: nothing"},
    {"Rewind / Forward", "wind back / forward (with Shift: previous / next performance)"},
    {"Stop, Play, Record", "the recorder (Shift+Stop: panic, Shift+Record: ARMED)"},
    {"Marker", "the left marker (with Shift: the right one)"},
    {"Cycle", "loop between the markers"},
    {"Drop", "punch in / out"},
    {"Jog wheel, Enter, Cancel", "browse the setlist; in the recorder the playhead (Zoom: zoom)"},
    {"Flip", "faders: Main L/R or the last aux mix"},
    {"Save", "save the performance (in slot mode: store a sound)"},
    {"Name/Value", "what the scribble strips show"},
    {"Master fader", "the level of the mix the faders control"},
});
}  // namespace

void App::drawControllerPrefs() {
  auto& cs = layouts_.controller;
  const auto before = cs;
  const float lw = 90.0f, w = 300.0f;
  auto row = [&](const char* label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(lw);
    ImGui::SetNextItemWidth(w);
  };
  caption("CONNECTED CONTROLLERS");
  ImGui::SameLine();
  if (ui::iconSegment("##ctlhelp", ui::Icon::Help, false, theme::kControlOn, ui::Seg::Only)) openControllerHelp();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("What does a button do? Press any control on a controller to see");
  midi_->drawSupportedControllers(connectedSurfaceUnits());
  ImGui::Dummy(ImVec2(0, 10));
  caption("CONTROL SURFACES");
  ImGui::TextDisabled("Mackie Control units for the mixer, the MIDI tracks and the recorder. Several can work at\n"
                      "once (an X-Touch and a KeyLab, say): each has its own faders, bank and modes; the\n"
                      "transport is the same on all of them.");
  ImGui::Dummy(ImVec2(0, 4));
  const auto ports = portProbe_ ? portProbe_->portChoices() : std::vector<std::string>{};
  std::optional<std::size_t> remove;
  for (std::size_t i = 0; i < cs.surfaces.size(); ++i) {
    auto& set = cs.surfaces[i];
    ImGui::PushID(static_cast<int>(i));
    const auto* model = surface::surfaceModel(set.unit);
    row("Unit");
    if (ImGui::BeginCombo("##unit", model ? std::string(model->name).c_str() : "Choose ...")) {
      for (const auto& m : surface::kSurfaceModels)
        if (ImGui::Selectable(std::string(m.name).c_str(), model && model->id == m.id)) {
          set.unit = m.id;
          if (!m.defaultPort.empty()) set.port = m.defaultPort;
        }
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
      const std::string_view id = model ? model->id : "";
      ImGui::SetTooltip("%s", id == "xtouch"       ? "In MC mode over USB\n(hold SELECT 1 while switching it on to choose)"
                              : id == "keylab-mk2" ? "Its DAW port, with the DAW mode set to Cubase\n(works in Cubase and Tormix without switching)"
                                                   : "Any unit that speaks Mackie Control (MCU): faders, buttons,\nencoders and its display");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Remove")) remove = i;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop using this control surface (it goes dark)");
    row("Port");
    if (ImGui::BeginCombo("##port", set.port.c_str())) {
      for (const auto& name : ports)
        if (ImGui::Selectable(name.c_str(), name == set.port)) set.port = name;
      ImGui::EndCombo();
    }
    row("Use it");
    if (ui::segment("On##ctl", set.enabled, kControllerOn, ui::Seg::First)) set.enabled = true;
    ImGui::SameLine(0, 1);
    if (ui::segment("Off##ctl", !set.enabled, kNeutralOn, ui::Seg::Last)) set.enabled = false;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Status");
    ImGui::SameLine(lw);
    const bool connected = i < surfaces_.size() && surfaces_[i]->link->connected();
    const bool dup = std::ranges::any_of(cs.surfaces.begin(), cs.surfaces.begin() + static_cast<std::ptrdiff_t>(i),
                                         [&](const surface::SurfaceSettings& o) { return o.enabled && o.port == set.port; });
    const auto warn = ImGui::ColorConvertU32ToFloat4(theme::kStateWarning);
    if (!set.enabled) ImGui::TextDisabled("off");
    else if (dup) ImGui::TextColored(warn, "that port is used above already");
    else if (connected) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "connected");
    else if (dawHolds() && cs.releaseForDaw) ImGui::TextColored(warn, "paused: %s is running", dawWatch_.running().c_str());
    else ImGui::TextColored(warn, "%s", set.unit == "xtouch"       ? "not found (switched on, in MC mode, USB?)"
                                        : set.unit == "keylab-mk2" ? "not found (switched on, USB, DAW mode Cubase?)"
                                                                   : "not found (switched on, USB, Mackie Control mode?)");
    const bool keylab = model && model->id == "keylab-mk2";
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + lw);
    if (ImGui::TreeNode("What its buttons do")) {
      if (ImGui::BeginTable("##map", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        const std::span<const Row> rows = keylab ? std::span<const Row>(kKeyLab) : std::span<const Row>(kMap);
        for (const auto& [button, what] : rows) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(button);
          ImGui::TableNextColumn();
          ImGui::TextDisabled("%s", what);
        }
        ImGui::EndTable();
      }
      ImGui::TreePop();
    }
    ImGui::Separator();
    ImGui::PopID();
  }
  if (remove) cs.surfaces.erase(cs.surfaces.begin() + static_cast<std::ptrdiff_t>(*remove));
  if (ImGui::Button("+ Add a control surface")) {
    // The first known unit whose port is there and not used yet; else an X-Touch to set up.
    surface::SurfaceSettings add{"xtouch", "X-Touch INT", true};
    for (const auto& m : surface::kSurfaceModels)
      if (!m.defaultPort.empty() && std::ranges::contains(ports, std::string(m.defaultPort)) &&
          std::ranges::none_of(cs.surfaces, [&](const auto& o) { return o.port == m.defaultPort; })) {
        add = {std::string(m.id), std::string(m.defaultPort), true};
        break;
      }
    cs.surfaces.push_back(add);
  }
  ImGui::Dummy(ImVec2(0, 8));
  if (std::ranges::any_of(cs.surfaces, [](const auto& s) { return s.unit != "keylab-mk2"; })) {
    caption("ENCODERS");  // the KeyLab's jog wheel loads sounds: no Sound mode on its encoders
    midi_->drawControllerOptions();
    ImGui::Dummy(ImVec2(0, 8));
  }
  caption("BUTTONS");
  ImGui::TextDisabled("Free buttons (Marker, Nudge, Click, Punch In ...) can run commands: Settings > Commands > MIDI.");
  ImGui::Dummy(ImVec2(0, 10));
  caption("OTHER CONTROLLERS");
  midi_->drawControllerProfiles();
  if (cs != before) markLayoutDirty();
}

void App::drawDawPrefs() {
  auto& cs = layouts_.controller;
  const auto before = cs;
  caption("WHEN A DAW IS RUNNING");
  ImGui::TextDisabled("Cubase, Nuendo, Logic, Live, Bitwig, Studio One, Reaper, Pro Tools ...");
  ImGui::Dummy(ImVec2(0, 4));
  ImGui::Checkbox("Let go of the control surfaces", &cs.releaseForDaw);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The DAW drives the X-Touch, KeyLab ... while it runs; Tormix takes them back when the DAW quits");
  ImGui::Checkbox("Pause MIDI routing and the software instruments", &cs.pauseMidiForDaw);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("So notes don't sound twice (from Tormix and the DAW), and the DAW gets the audio interface\n"
                      "to itself. When the DAW quits, every track's sound is sent again and the instruments play.");
  ImGui::Dummy(ImVec2(0, 4));
  if (!dawWatch_.running().empty())
    ImGui::TextDisabled("Running now: %s%s", dawWatch_.running().c_str(), dawHolds() ? "" : " (you took over)");
  else
    ImGui::TextDisabled("No DAW is running now");
  if (cs != before) markLayoutDirty();
}

void App::drawGeneralPrefs() {
  caption("TORMIX");
  if (ImGui::Checkbox("Keep running in the menu bar when the window is closed", &layouts_.keepRunning)) markLayoutDirty();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Routing, instruments and the controller go on; the icon in the menu bar opens it again");
#ifdef __APPLE__
  bool login = startsAtLogin();
  if (ImGui::Checkbox("Start at login", &login)) {
    const auto error = setStartAtLogin(login);
    status_ = !error.empty() ? error : login ? "Tormix starts at login" : "Tormix no longer starts at login";
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("With \"Keep running\" on, it starts in the menu bar");
#endif
  ImGui::Dummy(ImVec2(0, 8));
  caption("PROJECTS");
  {
    const auto folder = recorder_.reelsFolderRoot().empty() ? projectsFolder() : recorder_.reelsFolderRoot();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Reels are kept in");
    ImGui::SameLine(140);
    auto shown = folder.string();
    if (const char* home = std::getenv("HOME"); home && shown.starts_with(home)) shown = "~" + shown.substr(std::strlen(home));
    ImGui::TextUnformatted(shown.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every reel is a folder here: its tape, its takes' audio files");
    auto moveTo = [&](const std::filesystem::path& to) {
      const auto e = recorder_.moveReels(to);
      if (!e.empty()) {
        status_ = std::format("Reels not moved: {}", e);
        return;
      }
      layouts_.projectsFolder = to == defaultProjectsFolder() ? std::string{} : to.string();
      markLayoutDirty();
      status_ = std::format("Reels are kept in {} now", to.string());
    };
    ImGui::SameLine();
#ifdef __APPLE__
    if (ui::iconSegment("##projects", ui::Icon::File, false, theme::kControlOn, ui::Seg::Only))
      if (const auto p = chooseFolder("Where Tormix keeps its reels (they move there)", folder.string()); !p.empty()) moveTo(p);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose another folder: the reels move there");
#endif
    if (!layouts_.projectsFolder.empty()) {
      ImGui::SameLine(0, 2);
      if (ui::iconSegment("##projectsdefault", ui::Icon::Undo, false, theme::kControlOn, ui::Seg::Only)) moveTo(defaultProjectsFolder());
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to %s: the reels move there", defaultProjectsFolder().string().c_str());
    }
  }
  ImGui::Dummy(ImVec2(0, 8));
  caption("LOOKS");
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("Track panel text");
  ImGui::SameLine(140);
  const float scale = midi_->textScale();
  int i = 0;
  for (auto [label, value] : {std::pair{"Small", 0.8f}, {"Medium", 0.9f}, {"Large", 1.0f}}) {
    if (i) ImGui::SameLine(0, 1);
    if (ui::segment(label, std::abs(scale - value) < 0.01f, kNeutralOn, segPos(static_cast<std::size_t>(i), 3))) midi_->setTextScale(value);
    ++i;
  }
  if (ImGui::Checkbox("Show the frame rate (fps) in the status bar", &layouts_.showFps)) markLayoutDirty();
}

void App::drawPrefsWindow() {
  const auto* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(980, 600), ImGuiCond_Appearing);
  if (!ImGui::Begin("Settings", &showPrefs_, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  struct Page {
    Prefs page;
    ui::Icon icon;
    const char* title;
  };
  static constexpr std::array kPages{Page{Prefs::General, ui::Icon::Gear, "General"},
                                     Page{Prefs::Devices, ui::Icon::Interface, "Devices"},
                                     Page{Prefs::Midi, ui::Icon::Midi, "MIDI"},
                                     Page{Prefs::Audio, ui::Icon::Wave, "Audio"},
                                     Page{Prefs::Calibration, ui::Icon::Calibrate, "Calibration"},
                                     Page{Prefs::Controller, ui::Icon::Controller, "Controller"},
                                     Page{Prefs::Daw, ui::Icon::Mixer, "When a DAW runs"},
                                     Page{Prefs::Shortcuts, ui::Icon::Keyboard, "Commands"}};
  // Left: the pages, an icon (the logo's colours) and a name each; the current one lit.
  ImGui::BeginChild("##prefpages", ImVec2(200, 0));
  auto* dl = ImGui::GetWindowDrawList();
  // One row: icon (or none, indented, for a device under Devices) and name; lit when current.
  auto pageRow = [&](const char* id, std::optional<ui::Icon> icon, const std::string& title, bool cur, float indent) {
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight() + (icon ? 8.0f : 2.0f), w = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hot = ImGui::IsItemHovered();
    if (cur || hot) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), cur ? theme::kControlHover : theme::kSurfaceCardHover, theme::kRadiusFrame);
    if (cur) dl->AddRectFilled(ImVec2(a.x, a.y + 5), ImVec2(a.x + 3, a.y + h - 5), theme::kBrandElectric, 1.5f);
    const float is = ImGui::GetFrameHeight() * 0.85f;
    if (icon) ui::drawIcon(dl, *icon, ImVec2(a.x + 12 + is * 0.5f, a.y + h * 0.5f), is, theme::kBrandElectric, theme::kBrandSpark);
    dl->AddText(ImVec2(a.x + 20 + is + indent, a.y + (h - ImGui::GetTextLineHeight()) * 0.5f),
                cur ? theme::kText : icon ? ImGui::GetColorU32(ImGuiCol_Text) : theme::kTextMuted, title.c_str());
    return clicked;
  };
  for (const auto& p : kPages) {
    if (pageRow(p.title, p.icon, p.title, prefsPage_ == p.page, 0.0f)) prefsPage_ = p.page;
    if (p.page != Prefs::Devices) continue;
    // Each device with settings of its own, under Devices.
    for (std::size_t i = 0; i < devices_.size(); ++i) {
      const auto& m = devices_[i].session->model();
      if (!m || settingRows(*m).empty()) continue;
      if (pageRow(std::format("##hw{}", i).c_str(), std::nullopt, deviceName(devices_[i]),
                  prefsPage_ == Prefs::Hardware && prefsDevice_ == devices_[i].backend, 0.0f)) {
        prefsPage_ = Prefs::Hardware;
        prefsDevice_ = devices_[i].backend;
      }
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  // Right: the page.
  ImGui::BeginChild("##prefpage", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
  switch (prefsPage_) {
    case Prefs::General: drawGeneralPrefs(); break;
    case Prefs::Devices: drawDevicesPopup(); break;
    case Prefs::Hardware: drawHardwarePrefs(deviceIndex(prefsDevice_).value_or(devices_.size())); break;
    case Prefs::Midi: midi_->drawMidiSettings(); break;
    case Prefs::Audio:
      caption("SOFTWARE INSTRUMENTS");
      midi_->drawAudioSettings();
      break;
    case Prefs::Calibration: drawCalibrationPrefs(); break;
    case Prefs::Controller: drawControllerPrefs(); break;
    case Prefs::Daw: drawDawPrefs(); break;
    case Prefs::Shortcuts: drawShortcutsTable(); break;
  }
  ImGui::EndChild();
  ImGui::End();
}

void App::drawViewSwitch(Toolbar& tb) {
  tb.beginGroup("PAGE", ui::iconSegmentWidth() * 3 + 2);
  const std::array items{std::tuple{"##mixer", "mixer", ui::Icon::Mixer}, std::tuple{"##midi", "midi", ui::Icon::Midi},
                         std::tuple{"##recorder", "recorder", ui::Icon::Tape}};
  for (std::size_t i = 0; i < items.size(); ++i) {
    auto [label, id, icon] = items[i];
    if (i) ImGui::SameLine(0, 1);
    if (ui::iconSegment(label, icon, layouts_.view == id, kNeutralOn, segPos(i, items.size())) && layouts_.view != id) {
      layouts_.view = id;
      markLayoutDirty();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", i == 0   ? "Mixer\nYour devices: mixer, routing, levels (V switches)"
                              : i == 1 ? "MIDI\nMIDI tracks: keyboards to sound modules (V switches)"
                                       : "Recorder\nA tape machine for your MIDI tracks and audio inputs");
  }
  tb.endGroup();
}

void App::drawPageSwitch(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout) {
  const std::array pages{std::pair{"mixer", "Mixer"}, std::pair{"routing", "Routing"}};
  std::vector<std::string> labels{"Mixer", "Routing"};
  tb.beginGroup("", segmentsWidth(labels));
  const auto current = pageOf(m, layout);
  for (std::size_t i = 0; i < pages.size(); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const auto [id, label] = pages[i];
    if (ui::segment(std::format("{}##page", label).c_str(), current == id, kNeutralOn, segPos(i, pages.size())) &&
        current != id) {
      layout.page = id;
      markLayoutDirty();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(i == 0 ? "Mixer: the %s's channel strips and mixes" : "Routing: what feeds each output of the %s",
                        m.info.name.c_str());
  }
  tb.endGroup();
}

void App::drawToolbar(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout) {
  auto beginGroup = [&](const char* title, float width) { tb.beginGroup(title, width); };
  auto popupBelowItem = [] { Toolbar::popupBelowItem(); };

  // FADERS: what the faders control, Main L/R or one of the chosen aux mixes.
  auto mixTitle = [&layout](const Mix& mix) {
    const auto name = layout.mixLabelFor(mix);
    return name == mix.hardwareLabel || mix.hardwareLabel.empty() ? name : std::format("{} ({})", name, mix.hardwareLabel);
  };
  std::vector<const Mix*> faderMixes;
  const bool hasMixes = !m.mixes.empty();  // a device without a mixer (an interface's routing only)
  for (const auto& mix : m.mixes)  // main, the chosen aux mixes, and whatever is shown right now
    if (mix.id == "main" || layout.activeRoutes.contains(mix.id) || mix.id == layout.mix) faderMixes.push_back(&mix);
  if (hasMixes) {
    // One dropdown: the mix the faders control, then the aux mixes you use; the list of
    // aux mixes to use is in it too.
    const float w = std::round(ImGui::GetFrameHeight() * 7.0f);
    beginGroup("", w);
    const auto curIt = std::ranges::find(m.mixes, layout.mix, &Mix::id);
    const Mix* cur = curIt != m.mixes.end() ? &*curIt : faderMixes.front();
    auto swatchOf = [&](const Mix& mix) { return mix.id == "main" ? theme::kControlOn : mixColor(mix.id); };
    if (ui::dropButton("##mixdrop", cur->label, w, {ui::Icon::Fader, 0, swatchOf(*cur), 0}) || std::exchange(openRoutes_, false))
      ImGui::OpenPopup("##mixlist");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(cur->id == "main" ? "Faders control the main mix" : "Faders control the sends to %s  (G toggles)",
                        mixTitle(*cur).c_str());
    popupBelowItem();
    if (ImGui::BeginPopup("##mixlist")) {
      caption("FADERS CONTROL");
      for (const auto* mix : faderMixes)
        if (ui::dropItem(std::format("##fm{}", mix->id).c_str(), layout.mixLabelFor(*mix),
                         mix->hardwareLabel == layout.mixLabelFor(*mix) ? std::string{} : mix->hardwareLabel, mix->id == layout.mix, 0,
                         swatchOf(*mix))) {
          showMix(layout, mix->id);
          ImGui::CloseCurrentPopup();
        }
      ImGui::Separator();
      if (ImGui::BeginMenu("Aux mixes you use")) {
        ImGui::TextDisabled("Each gets a place here, a send knob on every channel and an aux master strip");
        ImGui::Separator();
        for (const auto& mix : m.mixes) {
          if (mix.id == "main") continue;
          bool use = layout.activeRoutes.contains(mix.id);
          if (ImGui::Checkbox(std::format("{}##{}", mixTitle(mix), mix.id).c_str(), &use)) {
            if (use) layout.activeRoutes.insert(mix.id);
            else layout.activeRoutes.erase(mix.id);
            markLayoutDirty();
          }
        }
        ImGui::EndMenu();
      }
      ImGui::EndPopup();
    }
    tb.endGroup();
  }

  // SCENE: the device's mix (stored on the device) and the channels shown with it, then the
  // channel options. Beside it "All channels": everything on screen for a moment, recalls nothing.
  {
    const bool hasScenes = m.caps.scenes;
    const float w = std::round(ImGui::GetFrameHeight() * 6.5f);
    beginGroup("", w + 1.0f + ui::iconSegmentWidth());
    const std::string current = !hasScenes                ? std::string("Channels")
                                : layout.activeScene.empty() ? std::string("No scene")
                                                             : layout.activeScene + (layout.sceneModified ? " *" : "");
    if (ui::dropButton("##scenedrop", current, w, {ui::Icon::Scenes})) {
      ImGui::OpenPopup("##scenelist");
      if (hasScenes) (void)session().requestScenes();
    }
    anchorWindow(&showChannels_);
    if (ImGui::IsItemHovered()) {
      if (!hasScenes) ImGui::SetTooltip("Which channels are shown (the %s has no scenes)", m.info.name.c_str());
      else if (layout.sceneModified)
        ImGui::SetTooltip("Scene: the %s's mix and the channels shown\n* channels shown or hidden since it was stored",
                          m.info.name.c_str());
      else ImGui::SetTooltip("Scene: the %s's mix and the channels shown", m.info.name.c_str());
    }
    popupBelowItem();
    if (ImGui::BeginPopup("##scenelist")) {
      if (hasScenes) {
        caption("SCENES");
        const auto& scenes = session().scenes();
        if (scenes.empty()) ImGui::TextDisabled("No scenes on the %s yet (or it has not answered)", m.info.name.c_str());
        for (std::size_t i = 0; i < scenes.size(); ++i) {
          const auto& name = scenes[i];
          const auto it = layout.sceneChannels.find(name);
          std::string shown = it == layout.sceneChannels.end()
                                  ? std::string("all channels")
                                  : std::format("{} channel{}", it->second.size(), it->second.size() == 1 ? "" : "s");
          if (i < 8) shown = std::format("F{}  {}", i + 1, shown);
          if (ui::dropItem(std::format("##scene{}", name).c_str(), name, shown, name == layout.activeScene)) {
            recallScene(m, layout, name);
            ImGui::CloseCurrentPopup();
          }
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("Recall: the mix on the %s and its channels", m.info.name.c_str());
        }
        ImGui::Separator();
        const bool onDevice = std::ranges::find(scenes, layout.activeScene) != scenes.end();
        if (ImGui::MenuItem(std::format("Store \"{}\"", layout.activeScene).c_str(), nullptr, false, onDevice))
          storeScene(m, layout, layout.activeScene);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
          ImGui::SetTooltip("Stores the mix as it is now and the channels shown");
        if (ImGui::MenuItem("Store as a new scene...")) showNewScene_ = true;
        if (ImGui::MenuItem(std::format("Delete \"{}\"...", layout.activeScene).c_str(), nullptr, false, onDevice))
          showDeleteScene_ = true;
        ImGui::Separator();
      }
      if (ImGui::MenuItem("Choose channels...", nullptr, showChannels_)) showChannels_ = !showChannels_;
      if (ImGui::MenuItem("Stereo pairs as one strip", nullptr, layout.mergeStereo)) {
        layout.mergeStereo = !layout.mergeStereo;
        markLayoutDirty();
      }
      if (ImGui::MenuItem("Color whole strips", nullptr, layout.colorStrips)) {
        layout.colorStrips = !layout.colorStrips;
        markLayoutDirty();
      }
      ImGui::EndPopup();
    }
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##allchannels", ui::Icon::Eye, layout.showAll, kNeutralOn, ui::Seg::Only))
      layout.showAll = !layout.showAll;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(layout.showAll ? "All channels: on. Click to show the scene's channels again"
                                       : "All channels: show every channel for a moment (changes and recalls nothing)");
    ImGui::EndGroup();
  }

  if (showNewScene_) {
    ImGui::OpenPopup("New scene");
    showNewScene_ = false;
    sceneName_.fill('\0');
  }
  if (ImGui::BeginPopupModal("New scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextDisabled("Stores the %s's mix as it is now and the channels shown.", m.info.name.c_str());
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("Name", sceneName_.data(), sceneName_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string n = sceneName_.data();
    const bool valid = !n.empty() && n.find('/') == std::string::npos;
    const bool taken = std::ranges::find(session().scenes(), n) != session().scenes().end();
    if (taken) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Replaces the scene of that name");
    ImGui::BeginDisabled(!valid);
    if (ImGui::Button(taken ? "Replace" : "Store") || (enter && valid)) {
      storeScene(m, layout, n);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  if (showDeleteScene_) {
    ImGui::OpenPopup("Delete scene?");
    showDeleteScene_ = false;
  }
  if (ImGui::BeginPopupModal("Delete scene?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Delete \"%s\" from the %s?", layout.activeScene.c_str(), m.info.name.c_str());
    if (ImGui::Button("Delete", ImVec2(120, 0))) {
      if (auto r = session().deleteScene(layout.activeScene); r) {
        status_ = std::format("Scene deleted: {}", layout.activeScene);
        layout.sceneDeleted(layout.activeScene);
        markLayoutDirty();
      } else {
        status_ = "Deleting the scene failed: " + r.error().message;
      }
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  // SHOW: optional strip sections.
  if (hasMixes) {
    beginGroup("", ui::jackSegmentWidth() * 2.0f + 1.0f);
    const std::array items{std::tuple{"Aux sends##show", &layout.showSends, "Aux sends: a knob per aux mix on every channel strip"},
                           std::tuple{"Aux masters##show", &layout.showReturns,
                                      "Aux masters: a strip per aux mix beside Main L/R, its output level"}};
    for (std::size_t i = 0; i < items.size(); ++i) {
      auto [label, flag, tip] = items[i];
      if (i) ImGui::SameLine(0, 1);
      if (ui::jackSegment(label, i == 0, *flag, kNeutralOn, segPos(i, items.size()))) {
        *flag = !*flag;
        markLayoutDirty();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    }
    ImGui::EndGroup();
  }

}

void App::drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto returns = layout.showReturns ? activeRoutes(m, layout) : std::vector<const Mix*>{};
  // A device without a mixer (an interface's routing) has no mix strip; no monitor section, no monitor strip.
  const bool hasMix = m.find(std::format("mix.{}.level", layout.mix)) != nullptr;  // a master to show (the Scarlett's mixes have none)
  const bool hasMonitor = m.find("device.mainOutVolume") || m.find("device.phones1_volume") || m.find("output.1.volume") ||
                          m.info.backend == "system";
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float mixW = sp + (hasMix ? kMixStripWidth + sp : 0.0f) + (hasMonitor ? kMonitorStripWidth + sp : 0.0f) +
                     static_cast<float>(returns.size()) * (kReturnStripWidth + sp);
  ImGui::BeginChild("##strips", ImVec2(ImGui::GetContentRegionAvail().x - mixW, height), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  int shown = 0;
  for (const auto* ch : shownStrips(m, layout)) {
    if (shown > 0) ImGui::SameLine();
    markStrip_ = devices_[focus_].backend == surfaceDevice_ && std::ranges::any_of(surfaceRanges_, [&](const auto& r) {
                   return shown >= r.first && shown < r.first + r.second;
                 });
    drawInputStrip(m, layout, *ch, stripH);
    markStrip_ = false;
    ++shown;
  }
  if (shown == 0) ImGui::TextDisabled("No channels visible. Recall a scene, show all channels (the eye), or choose channels.");
  ImGui::EndChild();

  for (const auto* mix : returns) {
    ImGui::SameLine();
    drawReturnStrip(layout, *mix, height);
  }
  if (hasMix) {
    ImGui::SameLine();
    drawMixStrip(m, layout, height);
  }
  if (hasMonitor) {
    ImGui::SameLine();
    drawMonitorStrip(height);
  }
}

void App::linkedFloat(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, bool changed,
                      float value) {
  const auto ids = surface::linkedTargets(layout, m, id);
  if (ImGui::IsItemActivated())
    for (const auto& i : ids) session().beginEdit(i);
  if (changed)
    for (const auto& i : ids) (void)session().set(i, value);
  if (ImGui::IsItemDeactivated())
    for (const auto& i : ids) session().endEdit(i);
}

void App::linkedToggle(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id,
                       const char* label, float width, unsigned int color, std::optional<ui::Icon> icon) {
  if (!session().param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const bool isOn = on(session(), id);
  ImGui::PushID(id.c_str());
  const ImVec2 size(width, ImGui::GetFrameHeight());
  if (icon ? ui::iconToggle("##t", *icon, isOn, size, color) : ui::toggle(label, isOn, size, color))
    for (const auto& i : surface::linkedTargets(layout, m, id)) (void)session().set(i, isOn ? 0.0f : 1.0f);
  if (icon && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label);
  ImGui::PopID();
}

std::optional<std::uint32_t> App::channelColor(int channel) const {
  return colorOf(session().param(std::format("input.{}.color", channel)));
}

ImU32 App::mixColor(const std::string& mixId) const {
  if (auto c = colorOf(session().param(std::format("mix.{}.color", mixId)))) return fromRgb(*c);
  return theme::kMixDefault;  // green, like Universal Control's flipped faders
}

std::vector<const Mix*> App::activeRoutes(const DeviceModel& m, const surface::DeviceLayout& layout) const {
  std::vector<const Mix*> out;
  for (const auto& mix : m.mixes)  // device order
    if (layout.activeRoutes.contains(mix.id)) out.push_back(&mix);
  return out;
}

void App::drawSends(const DeviceModel& m, const surface::DeviceLayout& layout, int firstChannel, float w) {
  const auto routes = activeRoutes(m, layout);
  ImGui::Dummy(ImVec2(0, 4));
  Inset panel(w);
  caption("SENDS", w);
  if (routes.empty()) {
    ImGui::PushID("pickroutes");
    if (ImGui::Button("Choose...", ImVec2(w, 0))) openRoutes_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose the aux mixes you use; they get a send knob here");
    ImGui::PopID();
    panel.end();
    return;
  }
  const auto& style = ImGui::GetStyle();
  const float col = (w - style.ItemSpacing.x) * 0.5f;
  const float d = std::min(col - 4.0f, 30.0f);
  ImGui::PushID("sends");
  for (std::size_t i = 0; i < routes.size(); ++i) {
    const Mix& mix = *routes[i];
    const std::string id = std::format("mix.{}.input.{}.level", mix.id, firstChannel);
    if (i % 2) ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushID(mix.id.c_str());
    if (const auto* p = session().param(id)) {
      float v = session().getFloat(id).value_or(0.0f);
      const float x0 = ImGui::GetCursorPosX();
      ImGui::SetCursorPosX(x0 + (col - d) * 0.5f);
      const ImVec2 kp = ImGui::GetCursorScreenPos();
      bool changed = ui::knob("send", &v, d, "", mixColor(mix.id), false, unityDetent(p));
      {  // aux name under the knob, small so most names fit
        std::string name = layout.mixLabelFor(mix);
        auto width = [&](const std::string& t) { return captionWidth(t.c_str()); };
        if (width(name) > col) {
          while (!name.empty() && width(name + "..") > col) name.pop_back();
          name += "..";
        }
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), captionSize(),
                                            ImVec2(kp.x + (d - width(name)) * 0.5f, kp.y + d + 1.0f),
                                            theme::kSendLabel, name.c_str());
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        v = 0.0f;  // double-click: send off (-inf)
        changed = true;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s send: %s  (double-click = off)", layout.mixLabelFor(mix).c_str(), formatValue(*p).c_str());
      linkedFloat(m, layout, id, changed, v);
    } else {
      ImGui::Dummy(ImVec2(col, d + ImGui::GetTextLineHeight()));
    }
    ImGui::PopID();
    ImGui::EndGroup();
  }
  ImGui::PopID();
  panel.end();
}

void App::drawReturnStrip(surface::DeviceLayout& layout, const Mix& mix, float height) {
  const auto colors = stripColors(colorOf(session().param(std::format("mix.{}.color", mix.id))), theme::kHeaderMix,
                                  layout.colorStrips);
  ImGui::PushID(mix.id.c_str());
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##return", ImVec2(kReturnStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  if (layout.mix == mix.id) ImGui::GetWindowDrawList()->AddRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()), theme::kSelectPrimary, theme::kRadiusFrame, 0, 2.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(layout.mixLabelFor(mix), w, colors.text);
  centeredText(mix.hardwareLabel != layout.mixLabelFor(mix) ? mix.hardwareLabel : "return", w, colors.subText);
  // Left-click the header: show this mix on all faders (like the Mix menu). Right-click: rename/color.
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()))) {
    ImGui::SetTooltip("Click: show %s on all faders  |  right-click: name and color", layout.mixLabelFor(mix).c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) showMix(layout, layout.mix == mix.id ? std::string("main") : mix.id);
  }
  headerMenu("##retmenu", hp, w, mix.hardwareLabel, {"mix." + mix.id + ".name"}, {"mix." + mix.id + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + mix.id;
  toggleControl(base + ".mute", "Mute this mix", w, kMuteColor, ui::Icon::Mute);
  toggleControl(base + ".mono", "MONO", w, kLinkColor);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session().param(base + ".level")) {
    float v = session().getFloat(base + ".level").value_or(0.0f);
    const auto meters = meterViews({base + ".l", base + ".r"});
    const bool changed = ui::fader("retlevel", &v, ImVec2(w, faderH), colors.header, meters, unityDetent(lp));
    floatControl(base + ".level", changed, v);
    centeredText(formatValue(*lp), w);
  }
  ImGui::EndChild();
  ImGui::PopID();
}

std::string App::keyFor(const surface::CommandInfo& info) const {
  if (auto it = layouts_.shortcuts.find(std::string(info.id)); it != layouts_.shortcuts.end()) return it->second;
  return std::string(info.defaultKey);
}

void App::handleShortcuts(const DeviceModel* m, surface::DeviceLayout* layout) {
  const auto& io = ImGui::GetIO();
  if (!capturingCommand_.empty() || io.WantTextInput) return;
  if (chordsFrom_ != layouts_.shortcuts) {
    chordsFrom_ = layouts_.shortcuts;
    chords_.clear();
    for (const auto& info : surface::kCommands) {
      // "Cmd+Opt+L": exactly those modifiers held; a plain key: none.
      std::string name = keyFor(info);
      Chord c{.command = info.command};
      for (bool again = true; again;) {
        again = false;
        for (auto [prefix, flag] : {std::pair{"Cmd+", &c.cmd}, {"Ctrl+", &c.ctrl}, {"Opt+", &c.opt}, {"Shift+", &c.shift}})
          if (name.starts_with(prefix)) {
            name.erase(0, std::string_view(prefix).size());
            *flag = again = true;
          }
      }
      c.key = keyFromName(name);
      if (c.key != ImGuiKey_None) chords_.push_back(c);
    }
  }
  for (const auto& c : chords_)
    if (c.cmd == io.KeySuper && c.ctrl == io.KeyCtrl && c.opt == io.KeyAlt && c.shift == io.KeyShift &&
        ImGui::IsKeyPressed(c.key, false))
      run(c.command, m, layout);
}

namespace {
// A key as the table shows it: "Page Up", "Up", "Cmd + Opt + L".
std::string keyText(std::string name) {
  std::string out;
  for (bool again = true; again;) {
    again = false;
    for (const char* prefix : {"Cmd+", "Ctrl+", "Opt+", "Shift+"})
      if (name.starts_with(prefix)) {
        const std::string_view p(prefix);
        out += std::string(p.substr(0, p.size() - 1)) + " + ";
        name.erase(0, p.size());
        again = true;
      }
  }
  static const std::map<std::string, std::string, std::less<>> kNice{
      {"PageUp", "Page Up"}, {"PageDown", "Page Down"}, {"LeftArrow", "Left"}, {"RightArrow", "Right"}, {"UpArrow", "Up"},
      {"DownArrow", "Down"}, {"Minus", "-"},       {"Equal", "="},        {"Period", "."},     {"Comma", ","},
      {"Slash", "/"},       {"Space", "Space"},      {"LeftBracket", "["},  {"RightBracket", "]"}};
  const auto it = kNice.find(name);
  return out + (it != kNice.end() ? it->second : name);
}
}  // namespace

void App::drawShortcutsTable() {
  caption("COMMANDS");
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled("Click a key or MIDI cell, then press the key, or a button or pedal on any MIDI device. Backspace clears, Esc cancels.");
  ImGui::PopTextWrapPos();
  if (ImGui::BeginTable("##shortcuts", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
    ImGui::TableSetupColumn("Command");
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableSetupColumn("MIDI", ImGuiTableColumnFlags_WidthFixed, 170);
    ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, 60);
    ImGui::TableHeadersRow();
    for (const auto& info : surface::kCommands) {
      const std::string id(info.id);
      ImGui::PushID(id.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(std::string(info.label).c_str());
      ImGui::TableNextColumn();
      const bool capturing = capturingCommand_ == id;
      const std::string key = keyFor(info);
      const std::string shown = keyText(key);
      if (ui::toggle(capturing ? "press a key..." : key.empty() ? "none" : shown.c_str(), capturing, ImVec2(-1, 0), theme::kStateDim)) {
        capturingCommand_ = capturing ? std::string{} : id;
        if (!learningCommand_.empty()) {
          midi_->stopLearn();
          learningCommand_.clear();
        }
      }
      if (capturing) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
          capturingCommand_.clear();
        } else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
          layouts_.shortcuts[id] = "";
          capturingCommand_.clear();
          markLayoutDirty();
        } else {
          for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
            const auto ik = static_cast<ImGuiKey>(k);
            if (!bindable(ik) || !ImGui::IsKeyPressed(ik, false)) continue;
            const auto& kio = ImGui::GetIO();
            const std::string name = std::string(kio.KeySuper ? "Cmd+" : "") + (kio.KeyCtrl ? "Ctrl+" : "") + (kio.KeyAlt ? "Opt+" : "") +
                                     (kio.KeyShift ? "Shift+" : "") + ImGui::GetKeyName(ik);
            for (const auto& other : surface::kCommands)  // one key, one command
              if (other.id != info.id && keyFor(other) == name) layouts_.shortcuts[std::string(other.id)] = "";
            layouts_.shortcuts[id] = name;
            capturingCommand_.clear();
            markLayoutDirty();
            break;
          }
        }
      }
      // MIDI learn: the next button, pad or pedal pressed on any MIDI input.
      ImGui::TableNextColumn();
      {
        const bool learning = learningCommand_ == id;
        const auto* t = midi_->trigger(id);
        // Short in the cell (the message and channel); the port in the tooltip.
        const std::string label = t ? midi_->triggerShort(*t) : std::string("learn");
        const std::string full = t ? midi_->triggerLabel(*t) : std::string{};
        std::string use;  // what the X-Touch's own layout does with that button
        if (t && t->port.name.starts_with("X-Touch") && t->kind == midi::MidiTrigger::Kind::Note)
          use = std::string(surface::xtouchButtonUse(t->number));
        if (ui::toggle(learning ? "press a button..." : fitText(label, 160).c_str(), learning, ImVec2(-1, 0), theme::kStateDim)) {
          if (learning) {
            midi_->stopLearn();
            learningCommand_.clear();
          } else {
            capturingCommand_.clear();
            learningCommand_ = id;
            midi_->startLearn();
          }
        }
        if (ImGui::IsItemHovered()) {
          if (!use.empty()) ImGui::SetTooltip("%s\nThe X-Touch also uses this button for %s", full.c_str(), use.c_str());
          else if (t) ImGui::SetTooltip("%s\nOnly from this input and channel; it doesn't reach your tracks", full.c_str());
          else ImGui::SetTooltip("Click, then press a button, pad or pedal on any MIDI device");
        }
        if (!use.empty() && !learning) {
          const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
          ImGui::GetWindowDrawList()->AddRect(a, b, theme::kStateWarning, theme::kRadiusFrame);
        }
        if (learning) {
          if (auto got = midi_->takeLearned()) {
            if (got->kind == midi::MidiTrigger::Kind::Control && got->number == 64)
              status_ = "Learned the sustain pedal (CC 64): it runs the command now and no longer sustains. "
                        "A second footswitch is better";
            midi_->setTrigger(id, std::move(*got));
            learningCommand_.clear();
          } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            midi_->stopLearn();
            learningCommand_.clear();
          } else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
            midi_->stopLearn();
            midi_->setTrigger(id, std::nullopt);
            learningCommand_.clear();
          }
        }
      }
      ImGui::TableNextColumn();
      if (ImGui::SmallButton("Reset")) {  // its default key, and no MIDI trigger
        layouts_.shortcuts.erase(id);
        midi_->setTrigger(id, std::nullopt);
        markLayoutDirty();
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
}

void App::showMix(surface::DeviceLayout& layout, const std::string& mixId) {
  layout.mix = mixId;
  if (mixId != "main") layout.lastAux = mixId;
  markLayoutDirty();
}

void App::run(surface::Command command, const DeviceModel* mp, surface::DeviceLayout* lp) {
  switch (command) {
    case surface::Command::ToggleView:
      layouts_.view = midiView() ? "mixer" : "midi";
      markLayoutDirty();
      break;
    case surface::Command::ControllerHelp: openControllerHelp(); break;
    case surface::Command::ShowMidi:
    case surface::Command::ShowRecorder:
      layouts_.view = command == surface::Command::ShowMidi ? "midi" : "recorder";
      markLayoutDirty();
      break;
    case surface::Command::ShowMixer:
    case surface::Command::ShowAux: {
      layouts_.view = "mixer";
      markLayoutDirty();
      if (!mp || !lp) break;
      if (command == surface::Command::ShowMixer) {
        if (lp->mix != "main") showMix(*lp, "main");
      } else if (const auto target = auxMix(*mp, *lp); !target.empty() && target != lp->mix) {
        showMix(*lp, target);
      }
      break;
    }
    case surface::Command::MidiPanic: midi_->panic(); break;
    case surface::Command::TransportPlay: recorder_.playStop(); break;
    case surface::Command::TransportRecord: recorder_.record(); break;
    case surface::Command::TransportArmed: recorder_.toggleArmed(); break;
    case surface::Command::TransportStop: recorder_.stop(); break;
    case surface::Command::TransportHome: recorder_.home(); break;
    case surface::Command::TransportRewind: recorder_.windStep(-1); break;
    case surface::Command::TransportForward: recorder_.windStep(1); break;
    case surface::Command::TransportPunch: recorder_.punch(); break;
    case surface::Command::TransportPunchIn: recorder_.punchIn(); break;
    case surface::Command::TransportPunchOut: recorder_.punchOut(); break;
    case surface::Command::TransportMarkerLeft: recorder_.setLeft(); break;
    case surface::Command::TransportMarkerRight: recorder_.setRight(); break;
    case surface::Command::TransportLoop: recorder_.toggleLoop(); break;
    case surface::Command::TransportGotoLeft: recorder_.gotoLeft(); break;
    case surface::Command::TransportGotoRight: recorder_.gotoRight(); break;
    case surface::Command::TransportClick: recorder_.toggleClick(); break;
    case surface::Command::TransportTapTempo: recorder_.tapTempo(); break;
    case surface::Command::TransportUndo: recorder_.undo(); break;
    case surface::Command::TransportTimeBase: recorder_.toggleBars(); break;
    case surface::Command::PerformancePrev: midi_->stepPerformance(-1); break;
    case surface::Command::PerformanceNext: midi_->stepPerformance(1); break;
    case surface::Command::PerformanceSave: midi_->savePerformance(); break;
    // In the mixer view, the track commands work on the selected channel.
    case surface::Command::TrackPrev:
    case surface::Command::TrackNext: {
      const int by = command == surface::Command::TrackNext ? 1 : -1;
      if (midiView()) midi_->stepTrack(by);
      else if (mp && lp) stepInput(*mp, *lp, by);
      break;
    }
    case surface::Command::PlayModeToggle: midi_->togglePlayMode(); break;
    case surface::Command::TrackMute:
      if (midiView()) midi_->toggleMuteSelected();
      else if (mp && lp) toggleSelectedInput(*mp, *lp, "mute");
      break;
    case surface::Command::TrackSolo:
      if (midiView()) midi_->toggleSoloSelected();
      else if (mp && lp) toggleSelectedInput(*mp, *lp, "solo");
      break;
    case surface::Command::TrackOctaveDown: midi_->transposeSelected(-12); break;
    case surface::Command::TrackOctaveUp: midi_->transposeSelected(12); break;
    case surface::Command::OpenInstrument: midi_->openSelectedInstrument(); break;
    case surface::Command::MixNext:
    case surface::Command::MixPrev: {
      // Main L/R, then the aux mixes in use, round.
      if (!mp || !lp) break;
      std::vector<std::string> order{"main"};
      for (const auto& mix : mp->mixes)
        if (mix.id != "main" && lp->activeRoutes.contains(mix.id)) order.push_back(mix.id);
      const auto it = std::ranges::find(order, lp->mix);
      const auto i = it == order.end() ? 0 : static_cast<int>(it - order.begin());
      const int n = static_cast<int>(order.size());
      showMix(*lp, order[static_cast<std::size_t>((i + (command == surface::Command::MixNext ? 1 : n - 1)) % n)]);
      break;
    }
    case surface::Command::MainMute:
    case surface::Command::Dim: {
      const char* id = command == surface::Command::MainMute ? "device.mute" : "device.dim";
      if (session().param(id)) (void)session().set(id, session().getFloat(id).value_or(0.0f) >= 0.5f ? 0.0f : 1.0f);
      break;
    }
    case surface::Command::ClearSolos:
      if (midiView()) midi_->clearSolos();
      else if (mp)
        for (const auto& [id, p] : mp->params)
          if (id.ends_with(".solo") && session().getFloat(id).value_or(0.0f) >= 0.5f) (void)session().set(id, 0.0f);
      break;
    case surface::Command::ViewNext:
    case surface::Command::ViewPrev: {
      const auto& names = session().scenes();
      if (!lp || !mp || !mp->caps.scenes || names.empty()) break;
      const auto it = std::ranges::find(names, lp->activeScene);
      const int n = static_cast<int>(names.size());
      const int i = it == names.end() ? (command == surface::Command::ViewNext ? n - 1 : 0) : static_cast<int>(it - names.begin());
      recallScene(*mp, *lp, names[static_cast<std::size_t>((i + (command == surface::Command::ViewNext ? 1 : n - 1)) % n)]);
      break;
    }
    case surface::Command::DeviceNext:
      focusDevice(kNextDevice);  // after the screen's focus is back (focus_ is the controller's device here)
      break;
    case surface::Command::ToggleTrackPanel: midi_->toggleTrackPanel(); break;
    case surface::Command::ToggleRack: midi_->toggleRack(); break;
    case surface::Command::ToggleKeyboard: midi_->toggleKeyboard(); break;
    case surface::Command::FullScreen: windowRequest_ = WindowRequest::FullScreen; break;
    case surface::Command::CloseWindow: windowRequest_ = WindowRequest::Close; break;
    case surface::Command::ToggleMainAux: {
      if (!mp || !lp || midiView()) break;
      const auto& m = *mp;
      auto& layout = *lp;
      if (layout.mix != "main") {
        showMix(layout, "main");
        break;
      }
      if (const auto target = auxMix(m, layout); !target.empty()) showMix(layout, target);
      break;
    }
  }
}

std::optional<ui::MeterView> App::meterView(const std::string& id) {
  const auto level = session().meter(id);
  if (!level) return std::nullopt;
  const auto& m = session().model();
  return smoothMeter((m ? m->info.id : std::string{}) + "/" + id, *level);  // per device
}

ui::MeterView App::smoothMeter(const std::string& id, float level) {
  constexpr float kFallDbPerSec = 26.0f;
  constexpr float kPeakFallDbPerSec = 15.0f;
  constexpr double kPeakHoldSec = 1.5;
  const float db = level > 0.0f ? 20.0f * std::log10(level) : -120.0f;
  const float dt = ImGui::GetIO().DeltaTime;
  const double now = ImGui::GetTime();
  auto& st = meters_[id];
  st.db = std::max(db, st.db - kFallDbPerSec * dt);
  if (db >= st.peakDb) {
    st.peakDb = db;
    st.peakAt = now;
  } else if (now - st.peakAt > kPeakHoldSec) {
    st.peakDb = std::max(st.db, st.peakDb - kPeakFallDbPerSec * dt);
  }
  return ui::MeterView{st.db, st.peakDb};
}

std::vector<ui::MeterView> App::meterViews(std::initializer_list<std::string> ids) {
  std::vector<ui::MeterView> out;
  for (const auto& id : ids)
    if (auto m = meterView(id)) out.push_back(*m);
  return out;
}

bool App::hasPreamp(int number, ChannelKind kind) {
  if (kind != ChannelKind::Analog || !session().param(std::format("input.{}.gain", number))) return false;
  const auto id = std::format("input.{}.x.preampactive", number);
  return !session().param(id) || session().getFloat(id).value_or(1.0f) > 0.5f;
}

bool App::hasTrim(int number, ChannelKind kind) {
  return kind == ChannelKind::Analog && session().param(std::format("input.{}.trim", number));
}

void App::drawPreamp(const Channel& ch, float w, const Channel* partner) {
  const std::string in = std::format("input.{}", ch.number);
  const float d = std::min(w, 46.0f);
  if (const auto& m = session().model(); m && !m->caps.preamps && !session().param(in + ".trim")) return;  // nothing to show
  ImGui::BeginGroup();
  ImGui::PushID(ch.number);
  if (hasPreamp(ch.number, ch.kind)) {
    float g = session().getFloat(in + ".gain").value_or(0.0f);
    const auto text = formatValue(*session().param(in + ".gain"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    const bool changed = ui::knob("gain", &g, d, text.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preamp gain, 0 to +75 dB");
    floatControl(in + ".gain", changed, g);
    const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    toggleControl(in + ".phantom", "48V", half, kPhantomColor);
    ImGui::SameLine();
    toggleControl(in + ".pad", "PAD", half, kPadColor);
  } else if (const auto* tp = session().param(in + ".trim"); tp && hasTrim(ch.number, ch.kind)) {
    // Line inputs without a preamp: trim, -12..+12 dB around 0 dB.
    float t = session().getFloat(in + ".trim").value_or(0.5f);
    const auto text = formatValue(*tp);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    bool changed = ui::knob("trim", &t, d, text.c_str(), 0, true, 0.5f);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
      t = 0.5f;
      changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Trim, -12 to +12 dB  (double-click = 0 dB)");
    floatControl(in + ".trim", changed, t);
    drawLinkMeters(ch, partner, w);
  } else {
    // No working trim (digital inputs): the knob's room, then the meters of the device that
    // feeds it (the Scarlett behind ADAT), lined up with the preamps.
    ImGui::Dummy(ImVec2(w, d + ImGui::GetTextLineHeight()));
    drawLinkMeters(ch, partner, w);
  }
  ImGui::PopID();
  ImGui::EndGroup();
}

void App::drawPan(const Channel& ch, float w, bool enabled) {
  // One pan per channel on the Quantum; it applies to every mix (PROTOCOL.md "Aux mixes").
  const std::string id = std::format("mix.main.input.{}.pan", ch.number);
  ImGui::PushID(ch.number);
  if (enabled && session().param(id)) {
    float p = session().getFloat(id).value_or(0.5f);
    const bool changed = ui::pan("pan", &p, w);
    floatControl(id, changed, p);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pan %s: %.0f%%  (double-click = centre)", ch.hardwareLabel.c_str(),
                                                  static_cast<double>((p - 0.5f) * 200.0f));
  } else {
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight() * 0.6f));
  }
  ImGui::PopID();
}

void App::drawWidth(const Channel& ch, float w, bool enabled) {
  const int first = std::min(ch.number, *ch.stereoPartner);
  const int second = std::max(ch.number, *ch.stereoPartner);
  const auto panL = std::format("mix.main.input.{}.pan", first);
  const auto panR = std::format("mix.main.input.{}.pan", second);
  ImGui::PushID("width");
  if (enabled && session().param(panL) && session().param(panR)) {
    float width = surface::widthFromPans(session().getFloat(panL).value_or(0.0f), session().getFloat(panR).value_or(1.0f));
    const bool changed = ui::stereoWidth("w", &width, w);
    if (ImGui::IsItemActivated()) {
      session().beginEdit(panL);
      session().beginEdit(panR);
    }
    if (changed) {
      const auto [l, r] = surface::pansForWidth(width);
      (void)session().set(panL, l);
      (void)session().set(panR, r);
      // Universal Control also sends the width itself, as stereopan on both channels.
      for (const int n : {first, second})
        if (const auto id = std::format("input.{}.x.stereopan", n); session().param(id)) (void)session().set(id, width);
    }
    if (ImGui::IsItemDeactivated()) {
      session().endEdit(panL);
      session().endEdit(panR);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Stereo width %.0f%%  (0 = mono, double-click = full)", static_cast<double>(width * 100.0f));
  } else {
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight() * 0.6f));
  }
  ImGui::PopID();
}

void App::drawLinkButton(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float size) {
  const int first = ch.number % 2 == 1 ? ch.number : ch.number - 1;
  const int second = first + 1;
  const bool pairExists = m.input(first) && m.input(second);
  const std::string linkId = std::format("input.{}.link", first);
  const bool canHardware = pairExists && session().param(linkId);
  const bool hw = ch.stereoPartner.has_value();
  const bool sw = layout.softPartner(m, ch.number).has_value();

  if (ui::linkIcon("##link", hw || sw, size, sw ? kSoftLinkColor : kLinkColor) && pairExists)
    ImGui::OpenPopup("##linkmenu");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(hw ? "Stereo pair, linked on the device: everything follows, the knob sets stereo width"
                    : sw ? "Stereo pair, linked in this app: levels, sends, mute and solo follow;\npan and preamp stay per channel"
                         : "Not linked. Click to link with the neighbouring channel");

  if (ImGui::BeginPopup("##linkmenu")) {
    const auto* a = m.input(first);
    const auto* b = m.input(second);
    ImGui::TextDisabled("%s", pairHardwareLabel(a->hardwareLabel, b->hardwareLabel).c_str());
    ImGui::Separator();
    if (ImGui::MenuItem("Hardware link", "device", hw, canHardware && !hw)) {
      layout.setSoftLink(first, false);
      (void)session().set(linkId, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Software link", "this app", sw, !sw)) {
      if (hw) (void)session().set(linkId, 0.0f);  // device unlinks; pans become free
      layout.setSoftLink(first, true);
      // Start from a normal stereo image; each pan can then be moved freely.
      const auto panA = std::format("mix.main.input.{}.pan", first);
      const auto panB = std::format("mix.main.input.{}.pan", second);
      if (session().param(panA)) (void)session().set(panA, 0.0f);
      if (session().param(panB)) (void)session().set(panB, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Unlink", nullptr, false, hw || sw)) {
      layout.setSoftLink(first, false);
      if (hw) (void)session().set(linkId, 0.0f);
      markLayoutDirty();
    }
    ImGui::EndPopup();
  }
}

namespace {
// Why the device won't let a channel be heard ("" = it will): its read-only input.N.blocked.
std::string blockedWhy(const MixerSession& ses, std::initializer_list<int> channels) {
  for (const int n : channels)
    if (const auto* p = n > 0 ? ses.param(std::format("input.{}.blocked", n)) : nullptr)
      if (const auto* s = std::get_if<std::string>(&p->value); s && !s->empty()) return *s;
  return {};
}
// A warning triangle at the right of a strip's header, the reason on hover.
void blockedMark(ImVec2 headerPos, float width, const std::string& why) {
  auto* dl = ImGui::GetWindowDrawList();
  const float r = 6.0f;
  const ImVec2 c(headerPos.x + width - r - 4.0f, headerPos.y + r + 4.0f);
  dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x - r, c.y + r * 0.8f), ImVec2(c.x + r, c.y + r * 0.8f), theme::kStateWarning);
  dl->AddLine(ImVec2(c.x, c.y - r * 0.35f), ImVec2(c.x, c.y + r * 0.25f), theme::kSurfaceWell, 1.6f);
  dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.55f), 1.0f, theme::kSurfaceWell);
  if (ImGui::IsMouseHoveringRect(ImVec2(c.x - r - 2, c.y - r - 2), ImVec2(c.x + r + 2, c.y + r + 2))) ImGui::SetTooltip("%s", why.c_str());
}
}  // namespace

void App::drawInputStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float height) {
  const int n = ch.number;
  if (auto soft = layout.softPartner(m, n)) {
    const auto* a = m.input(std::min(n, *soft));
    const auto* b = m.input(std::max(n, *soft));
    if (a && b) {
      drawSoftLinkedStrip(m, layout, *a, *b, height);
      return;
    }
  }
  const bool merged = layout.mergeStereo && ch.stereoPartner && *ch.stereoPartner > n && layout.isVisible(*ch.stereoPartner);
  const Channel* partner = merged ? m.input(*ch.stereoPartner) : nullptr;

  const auto colors = stripColors(channelColor(n), kindColor(ch.kind), layout.colorStrips);
  ImGui::PushID(n);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##strip", ImVec2(kStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;

  // Header: label, in the channel color (or by channel kind when none is set)
  const std::string label = partner ? pairLabel(layout.labelFor(ch), layout.labelFor(*partner)) : layout.labelFor(ch);
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, colors.text);
  const auto hw = partner ? pairHardwareLabel(ch.hardwareLabel, partner->hardwareLabel) : ch.hardwareLabel;
  centeredText(hw == label ? std::string{} : hw, w, colors.subText);  // no name of its own: once is enough
  {
    std::vector<std::string> ids{ch.id};
    if (const int pn = partner ? partner->number : ch.stereoPartner.value_or(0); pn > 0) ids.push_back(std::format("input.{}", pn));
    std::vector<std::string> names, cols;
    for (const auto& i : ids) {
      names.push_back(i + ".name");
      cols.push_back(i + ".color");
    }
    headerMenu("##hdrmenu", hp, w, hw, names, cols, [&] { recordMenuItem(m, layout, n); });
  }
  if (recorder_.onTape(recordId(m, n))) recorder_.renameAudio(recordId(m, n), label);
  const auto blocked = blockedWhy(session(), {n, partner ? partner->number : 0});
  if (!blocked.empty()) blockedMark(hp, w, blocked);
  ImGui::Dummy(ImVec2(0, 4));

  drawPreamp(ch, w, partner);
  // Link icon + pan; a hardware-linked pair has a stereo width instead (its two pans move symmetrically).
  const float icon = ImGui::GetFrameHeight();
  const float panW = w - icon - ImGui::GetStyle().ItemSpacing.x;
  drawLinkButton(m, layout, ch, icon);
  ImGui::SameLine();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + icon * 0.2f);
  if (ch.stereoPartner) drawWidth(ch, panW, true);
  else drawPan(ch, panW, true);

  if (layout.showSends) drawSends(m, layout, n, w);

  // Fader section: mute / solo (channel-wide on the Quantum, stored under the main mix), fader, value
  ImGui::Dummy(ImVec2(0, 4));
  Inset faderPanel(w);
  const std::string mainSend = std::format("mix.main.input.{}", n);
  // Mute, Solo and Record (the recorder), a third each, as M S R on a console.
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float third = (w - 2.0f * sp) / 3.0f;
  const std::string inMixer = std::format("input.{}.mixer", n);
  if (!session().param(mainSend + ".mute") && session().param(inMixer)) {
    // A mixer without mute/solo whose inputs are routed into it (Scarlett): in it or not.
    linkedToggle(m, layout, inMixer, "In mix", w - third - sp, kNeutralOn);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(on(session(), inMixer) ? "In the mixer. Click to take it out (frees its mixer input)"
                                               : "Not in the mixer. Click (or move the fader) to add it");
  } else {
    linkedToggle(m, layout, mainSend + ".mute", "Mute", third, kMuteColor, ui::Icon::Mute);
    ImGui::SameLine();
    linkedToggle(m, layout, mainSend + ".solo", kSoloTip, third, kSoloColor, ui::Icon::Solo);
  }
  ImGui::SameLine();
  recordButton(m, layout, n, third);

  const std::string levelId = std::format("mix.{}.input.{}.level", layout.mix, n);
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session().param(levelId)) {
    float v = session().getFloat(levelId).value_or(0.0f);
    const auto meters = partner ? meterViews({std::format("input.{}", n), std::format("input.{}", partner->number)})
                                : meterViews({std::format("input.{}", n)});
    ImGui::BeginDisabled(!blocked.empty());
    const bool changed = ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters, unityDetent(lp),
                                   recorder_.recordMarked(recordId(m, n)));
    ImGui::EndDisabled();
    linkedFloat(m, layout, levelId, changed && blocked.empty(), v);
    const bool outOfMixer = session().param(inMixer) && !on(session(), inMixer);
    if (!blocked.empty()) {
      centeredText("blocked", w, theme::kStateWarning);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", blocked.c_str());
    } else {
      centeredText(outOfMixer ? std::string("not in mix") : formatValue(*lp), w, outOfMixer ? theme::kTextMuted : 0u);
      if (outOfMixer && ImGui::IsItemHovered()) ImGui::SetTooltip("Not in the mixer: moving the fader adds it");
    }
  } else {
    ImGui::Dummy(ImVec2(w, faderH));
    centeredText("-", w);
  }
  faderPanel.end();
  markOnSurface();
  stripSelection(n);

  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                              float height) {
  const auto& style = ImGui::GetStyle();
  const auto colors = stripColors(channelColor(a.number), kindColor(a.kind), layout.colorStrips);
  // Double width only when each side has controls of its own (preamp, trim, pan); otherwise
  // (a Scarlett) the pair is one ordinary strip.
  auto ownControls = [&](const Channel& c) {
    const auto in = std::format("input.{}", c.number);
    return session().param(in + ".gain") || session().param(in + ".trim") ||
           session().param(std::format("mix.main.input.{}.pan", c.number));
  };
  const bool perChannel = ownControls(a) || ownControls(b);
  ImGui::PushID(a.number);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##softstrip", ImVec2(perChannel ? kStripWidth * 2 + style.ItemSpacing.x : kStripWidth, height),
                    ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const float col = (w - style.ItemSpacing.x) * 0.5f;

  // Header spans both channels; a dashed outline marks "linked in software".
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  dl->AddRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()), kSoftLinkColor, 3.0f, 0, 2.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(pairLabel(layout.labelFor(a), layout.labelFor(b)), w, colors.text);
  centeredText(pairHardwareLabel(a.hardwareLabel, b.hardwareLabel), w, colors.subText);
  headerMenu("##hdrmenu", hp, w, pairHardwareLabel(a.hardwareLabel, b.hardwareLabel), {a.id + ".name", b.id + ".name"},
             {a.id + ".color", b.id + ".color"}, [&] { recordMenuItem(m, layout, a.number); });
  const auto blocked = blockedWhy(session(), {a.number, b.number});
  if (!blocked.empty()) blockedMark(hp, w, blocked);
  ImGui::Dummy(ImVec2(0, 4));

  const float icon = ImGui::GetFrameHeight();
  if (perChannel) {
    // Per channel: preamps
    drawPreamp(a, col);
    ImGui::SameLine();
    drawPreamp(b, col);

    // Link icon + per-channel pans (main mix), so L/R can be placed or swapped freely
    const float panW = (w - icon - style.ItemSpacing.x * 2) * 0.5f;
    drawLinkButton(m, layout, a, icon);
    ImGui::SameLine();
    const float panY = ImGui::GetCursorPosY() + icon * 0.2f;
    ImGui::SetCursorPosY(panY);
    drawPan(a, panW, true);
    ImGui::SameLine();
    ImGui::SetCursorPosY(panY);
    drawPan(b, panW, true);
  } else {
    // As a single strip lays out its link icon and pan line, so the rows line up.
    drawLinkButton(m, layout, a, icon);
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + icon * 0.2f);
    drawPan(a, w - icon - style.ItemSpacing.x, true);
  }

  if (layout.showSends) drawSends(m, layout, a.number, w);

  // Fader section: shared mute / solo, shared fader for the selected mix (sets both channels)
  ImGui::Dummy(ImVec2(0, 4));
  Inset faderPanel(w);
  const std::string mainSend = std::format("mix.main.input.{}", a.number);
  const float sp = style.ItemSpacing.x, third = (w - 2.0f * sp) / 3.0f;  // Mute, Solo, Record
  const std::string inMixA = std::format("input.{}.mixer", a.number), inMixB = std::format("input.{}.mixer", b.number);
  if (!session().param(mainSend + ".mute") && session().param(inMixA)) {
    // In the mixer or not, for both (Scarlett).
    const bool in = on(session(), inMixA) && on(session(), inMixB);
    if (ui::toggle("In mix", in, ImVec2(w - third - sp, ImGui::GetFrameHeight()), kNeutralOn)) {
      (void)session().set(inMixA, in ? 0.0f : 1.0f);
      (void)session().set(inMixB, in ? 0.0f : 1.0f);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(in ? "Both in the mixer. Click to take them out" : "Not both in the mixer. Click to add them");
  } else {
    linkedToggle(m, layout, mainSend + ".mute", "Mute", third, kMuteColor, ui::Icon::Mute);
    ImGui::SameLine();
    linkedToggle(m, layout, mainSend + ".solo", kSoloTip, third, kSoloColor, ui::Icon::Solo);
  }
  ImGui::SameLine();
  recordButton(m, layout, a.number, third);

  const std::string levelA = std::format("mix.{}.input.{}.level", layout.mix, a.number);
  const std::string levelB = std::format("mix.{}.input.{}.level", layout.mix, b.number);
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session().param(levelA)) {
    float v = session().getFloat(levelA).value_or(0.0f);
    const auto meters = meterViews({std::format("input.{}", a.number), std::format("input.{}", b.number)});
    ImGui::BeginDisabled(!blocked.empty());
    const bool changed = ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters, unityDetent(lp),
                                   recorder_.recordMarked(recordId(m, a.number)));
    ImGui::EndDisabled();
    linkedFloat(m, layout, levelA, changed && blocked.empty(), v);
    const float vb = session().getFloat(levelB).value_or(v);
    if (!blocked.empty()) {
      centeredText("blocked", w, theme::kStateWarning);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", blocked.c_str());
    } else if (std::abs(vb - v) > 0.002f) {
      centeredText(std::format("{} | {:.3f}", formatValue(*lp), vb), w, theme::kValueMismatch);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("L and R levels differ; moving the fader sets both");
    } else {
      centeredText(formatValue(*lp), w);
    }
  }
  faderPanel.end();
  markOnSurface();
  stripSelection(a.number);
  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto colors = stripColors(colorOf(session().param(std::format("mix.{}.color", layout.mix))),
                                  theme::kHeaderMix, layout.colorStrips);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##mixstrip", ImVec2(kMixStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string label = mix == m.mixes.end() ? layout.mix : layout.mixLabelFor(*mix);
  // Second line: the physical outputs when the mix has its own name, else "mix out".
  const std::string sub =
      mix != m.mixes.end() && !mix->hardwareLabel.empty() && mix->hardwareLabel != label ? mix->hardwareLabel : "mix out";
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, colors.text);
  centeredText(sub, w, colors.subText);
  headerMenu("##mixmenu", hp, w, mix != m.mixes.end() ? mix->hardwareLabel : layout.mix, {"mix." + layout.mix + ".name"},
             {"mix." + layout.mix + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + layout.mix;
  toggleControl(base + ".mute", "Mute this mix", w, kMuteColor, ui::Icon::Mute);
  if (layout.mix != "main") {  // aux mixes only
    toggleControl(base + ".mono", "MONO", w, kLinkColor);
  }
  const std::string levelId = base + ".level";
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session().param(levelId)) {
    float v = session().getFloat(levelId).value_or(0.0f);
    const auto meters = meterViews({base + ".l", base + ".r"});
    const bool changed = ui::fader("mixlevel", &v, ImVec2(w, faderH), theme::kMasterText, meters, unityDetent(lp));
    floatControl(levelId, changed, v);
    centeredText(formatValue(*lp), w);
  }
  ImGui::EndChild();
}

void App::enumCombo(const std::string& id, float width) {
  const auto* p = session().param(id);
  if (!p || p->info.enumLabels.empty()) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const auto& labels = p->info.enumLabels;
  const auto n = labels.size();
  const float v = session().getFloat(id).value_or(0.0f);
  const auto current = std::min(n - 1, static_cast<std::size_t>(v * static_cast<float>(n - 1) + 0.5f));
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(std::format("##{}", id).c_str(), labels[current].c_str())) {
    for (std::size_t i = 0; i < n; ++i)
      if (ImGui::Selectable(labels[i].c_str(), i == current) && i != current && n > 1)
        (void)session().set(id, enumValue(i, n));
    ImGui::EndCombo();
  }
}

void App::volumeKnob(const std::string& id, const char* label, float w) {
  const auto* p = session().param(id);
  if (!p) return;
  centeredText(label, w, theme::kMasterText);
  float v = session().getFloat(id).value_or(0.0f);
  const float d = std::min(w, 44.0f);
  const auto text = formatValue(*p);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
  const bool changed = ui::knob(id.c_str(), &v, d, text.c_str());
  floatControl(id, changed, v);
}

// A device's outputs as numbered pairs ("output.<p>.volume/.mute/.knob", Scarlett): monitor
// mute/dim, then per pair a volume knob with mute and "follows the knob" under it.
void App::drawOutputsSection(float w) {
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  const bool soft = session().model() && session().model()->info.backend == "system";
  toggleControl("device.mute", soft ? "Mute every mix (in Tormix)" : "Mute the outputs that follow the monitor knob", half,
                kMuteColor, ui::Icon::Mute);
  ImGui::SameLine();
  toggleControl("device.dim", "DIM", half, kDimColor);
  if (soft && ImGui::IsItemHovered()) ImGui::SetTooltip("Dim every mix by 20 dB (in Tormix)");
  // Per output pair: a volume and/or a mute, as the device has them (a plain interface's
  // driver may offer only a mute).
  for (int pair = 1; session().param(std::format("output.{}.volume", pair)) || session().param(std::format("output.{}.mute", pair));
       ++pair) {
    const auto base = std::format("output.{}", pair);
    const auto* vp = session().param(base + ".volume");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::PushID(pair);
    if (vp) {
      const bool knob = on(session(), base + ".knob");
      ImGui::BeginDisabled(knob);
      volumeKnob(base + ".volume", vp->info.label.c_str(), w);
      ImGui::EndDisabled();
      if (knob && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s follows the front-panel monitor knob", vp->info.label.c_str());
    }
    toggleControl(base + ".mute", "Mute (the interface's own)", half, kMuteColor, ui::Icon::Mute);
    if (session().param(base + ".knob")) {
      ImGui::SameLine();
      toggleControl(base + ".knob", "KNOB", half, kNeutralOn);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Follow the front-panel monitor knob");
    }
    ImGui::PopID();
  }
}

void App::drawMonitorStrip(float height) {
  ImGui::BeginChild("##monitor", ImVec2(kMonitorStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), theme::kHeaderMonitor, theme::kRadiusFrame);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText("Monitor", w, theme::kText);
  centeredText("interface", w, theme::kHeaderSubtext);
  ImGui::Dummy(ImVec2(0, 4));

  if (!session().param("device.mainOutVolume")) {
    drawOutputsSection(w);
    ImGui::EndChild();
    return;
  }
  volumeKnob("device.mainOutVolume", "Main Out", w);
  toggleControl("device.mute", "Mute the monitor outputs", half, kMuteColor, ui::Icon::Mute);
  ImGui::SameLine();
  toggleControl("device.dim", "DIM", half, kDimColor);
  ImGui::PushID("spk");
  toggleControl("device.speakerA", "SPK A", half, kSpeakerColor);
  ImGui::SameLine();
  toggleControl("device.speakerB", "SPK B", half, kSpeakerColor);
  ImGui::PopID();

  for (int ph : {1, 2}) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const auto base = std::format("device.phones{}", ph);
    volumeKnob(base + "_volume", ph == 1 ? "Phones 1" : "Phones 2", w);
    enumCombo(base + "_src", w);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("What Phones %d plays", ph);
  }

  ImGui::EndChild();
}

void App::drawHardwarePrefs(std::size_t device) {
  if (device >= devices_.size()) return;
  // The controls below work on the focused device's session: point it at this one meanwhile.
  const FocusOn focusOn(focus_, device);
  const auto& model = session().model();
  if (!model) {
    caption(deviceName(devices_[device]).c_str());
    ImGui::TextDisabled("Not connected");
    return;
  }
  std::string title = std::format("{} settings", model->info.name);
  for (auto& c : title) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  caption(title.c_str());
  // A plain interface (the system backend) stores nothing itself: Tormix keeps its settings.
  if (model->info.backend == "system") ImGui::TextDisabled("Kept by Tormix for the %s", model->info.name.c_str());
  else ImGui::TextDisabled("Stored in the %s itself", model->info.name.c_str());
  ImGui::Dummy(ImVec2(0, 4));
  if (ImGui::BeginTable("##settings", 2, ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthFixed, 200);
    ImGui::TableSetupColumn("Value");
    for (const auto& [id, label] : settingRows(*model)) {
      const auto* p = session().param(id);
      if (!p) continue;
      ImGui::PushID(id.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(label.c_str());
      ImGui::TableNextColumn();
      if (p->info.readOnly) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(formatValue(*p).c_str());
      } else if (p->info.kind == ParamKind::Enum) {
        enumCombo(id, -1);
      } else if (p->info.kind == ParamKind::Toggle) {
        bool b = session().getFloat(id).value_or(0.0f) >= 0.5f;
        if (ImGui::Checkbox("##v", &b)) (void)session().set(id, b ? 1.0f : 0.0f);
      } else {
        float v = session().getFloat(id).value_or(0.0f);
        std::string text = formatValue(*p);  // shown on the slider; '%' must be doubled for ImGui
        for (std::size_t i = text.find('%'); i != std::string::npos; i = text.find('%', i + 2)) text.insert(i, "%");
        ImGui::SetNextItemWidth(-1);
        const bool changed = ImGui::SliderFloat("##v", &v, 0.0f, 1.0f, text.c_str());
        floatControl(id, changed, v);
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
}

void App::headerMenu(const char* popupId, ImVec2 hp, float w, const std::string& title,
                     const std::vector<std::string>& nameIds, const std::vector<std::string>& colorIds,
                     const std::function<void()>& extra) {
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
      ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight())) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    for (std::size_t i = 0; i < nameEdit_.size(); ++i) {
      nameEdit_[i].fill('\0');
      const auto* p = i < nameIds.size() ? session().param(nameIds[i]) : nullptr;
      if (const auto* s = p ? std::get_if<std::string>(&p->value) : nullptr) {
        std::string clean;
        for (char c : *s)
          if (!(c == ' ' && (clean.empty() || clean.back() == ' '))) clean.push_back(c);
        std::copy_n(clean.begin(), std::min(clean.size(), nameEdit_[i].size() - 1), nameEdit_[i].begin());
      }
    }
    ImGui::OpenPopup(popupId);
  }
  if (!ImGui::BeginPopup(popupId)) return;
  ImGui::TextDisabled("%s  (stored on the device)", title.c_str());
  for (std::size_t i = 0; i < nameIds.size() && i < nameEdit_.size(); ++i) {
    if (!session().param(nameIds[i])) continue;
    ImGui::PushID(static_cast<int>(i));
    ImGui::SetNextItemWidth(200);
    const bool enter = ImGui::InputText(nameIds.size() > 1 ? (i == 0 ? "L name" : "R name") : "Name", nameEdit_[i].data(),
                                        nameEdit_[i].size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter || ImGui::IsItemDeactivatedAfterEdit()) (void)session().set(nameIds[i], std::string(nameEdit_[i].data()));
    ImGui::PopID();
  }
  if (!colorIds.empty() && session().param(colorIds.front())) {
    ImGui::Separator();
    ImGui::TextUnformatted("Color");
    std::uint32_t rgb = 0;
    if (colorPalette(colorOf(session().param(colorIds.front())), &rgb))
      for (const auto& id : colorIds) (void)session().set(id, std::format("#{:06X}", rgb));
    if (ImGui::Button("No color"))
      for (const auto& id : colorIds) (void)session().set(id, std::string{});
  }
  if (extra) extra();
  ImGui::EndPopup();
}

MixerSession* App::sessionOf(const std::string& modelId) {
  for (auto& d : devices_)
    if (d.session && d.session->model() && d.session->model()->info.id == modelId) return d.session.get();
  return nullptr;
}

MixerSession* App::sceneSession() {
  for (auto& d : devices_)
    if (d.session && d.session->model() && d.session->model()->caps.scenes) return d.session.get();
  return nullptr;
}

// ---------- links: what a reel was recorded with ----------

void App::noteRecordedWith(const std::filesystem::path& reelDir) {
  if (reelDir.empty()) return;
  midi::RecordedWith w;
  const auto& rig = midi_->rig();
  if (rig.currentPerformance >= 0 && rig.currentPerformance < static_cast<int>(rig.performances.size()))
    w.performance = rig.performances[static_cast<std::size_t>(rig.currentPerformance)].name;
  w.tracks = rig.tracks;
  if (auto* s = sceneSession()) {
    const auto& m = *s->model();
    w.scene = layouts_.forDevice(m.info.id).activeScene;
    w.mixDevice = m.info.id;
    for (const auto& [id, p] : m.params)
      if (id.starts_with("mix."))
        if (const auto v = s->getFloat(id)) w.mix[id] = *v;
  }
  // The software instruments' sounds, as they are now (only those a track plays).
  std::error_code ec;
  std::filesystem::create_directories(reelDir / midi::kRecordedSounds, ec);
  for (const auto& si : rig.instruments) {
    if (std::ranges::none_of(rig.tracks, [&](const midi::Track& t) { return !t.out.isPort() && t.out.instrument == si.id; })) continue;
    const std::string file = std::format("{}/{}.vstpreset", midi::kRecordedSounds, si.id);
    if (midi_->saveInstrumentSound(si.id, reelDir / file)) w.sounds[si.id] = file;
  }
  // The tracks' stored slot sounds: the rig tidies away the ones it no longer uses, the reel
  // keeps its own copy (As recorded puts them back).
  for (const auto& t : w.tracks)
    for (const auto& slot : t.slots)
      if (slot.stored && !slot.state.empty()) {
        const auto from = midi_->settingsDir() / slot.state;
        const auto to = reelDir / midi::kRecordedSounds / std::filesystem::path(slot.state).filename();
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::skip_existing, ec);
      }
  if (auto r = midi::saveRecordedWith(w, reelDir); !r) status_ = r.error();
}

void App::openedReel(const std::filesystem::path& reelDir) {
  reelLink_.reset();
  auto w = midi::loadRecordedWith(reelDir);
  if (!w) return;  // recorded before there were links
  ReelLink l{.dir = reelDir, .with = std::move(*w)};
  const bool found = !l.with.performance.empty() && midi_->recallByName(l.with.performance);
  l.checkAt = ImGui::GetTime() + (found ? 1.5 : 0.2);  // its scene answers first
  reelLink_ = std::move(l);
}

std::vector<std::string> App::reelChanges(const midi::RecordedWith& w) {
  std::vector<std::string> out;
  const auto& rig = midi_->rig();
  const bool exists = std::ranges::contains(rig.performances, w.performance, &midi::Performance::name);
  if (!w.performance.empty() && !exists) out.push_back(std::format("Performance \"{}\" no longer exists", w.performance));
  for (const auto& t : w.tracks) {
    const auto it = std::ranges::find(rig.tracks, t.id, &midi::Track::id);
    if (it == rig.tracks.end()) {
      out.push_back(std::format("{}: not in the rig now", t.name));
      continue;
    }
    std::vector<std::string> what;
    if (it->program != t.program || it->bankMsb != t.bankMsb || it->bankLsb != t.bankLsb || it->scene != t.scene) what.emplace_back("sound");
    if (it->volume != t.volume) what.emplace_back("volume");
    if (it->pan != t.pan) what.emplace_back("pan");
    if (it->transpose != t.transpose) what.emplace_back("transpose");
    if (it->out != t.out || it->outChannel != t.outChannel) what.emplace_back("output");
    if (it->lowNote != t.lowNote || it->highNote != t.highNote) what.emplace_back("key range");
    if (!what.empty()) {
      std::string list;
      for (const auto& x : what) list += (list.empty() ? "" : ", ") + x;
      out.push_back(std::format("{}: {}", t.name, list));
    }
  }
  for (const auto& t : rig.tracks)
    if (!std::ranges::contains(w.tracks, t.id, &midi::Track::id)) out.push_back(std::format("{}: added since", t.name));
  if (auto* s = sessionOf(w.mixDevice)) {
    const auto& now = layouts_.forDevice(w.mixDevice).activeScene;
    if (now != w.scene)
      out.push_back(std::format("Mixer scene: \"{}\" then, \"{}\" now", w.scene.empty() ? "none" : w.scene, now.empty() ? "none" : now));
    int differ = 0;
    for (const auto& [id, v] : w.mix)
      if (const auto cur = s->getFloat(id); cur && std::abs(*cur - v) > 0.005f) ++differ;
    if (differ > 0) out.push_back(std::format("Mixer: {} setting{} (levels, pans, mutes, sends) differ", differ, differ == 1 ? "" : "s"));
  }
  return out;
}

void App::applyRecorded(const std::filesystem::path& reelDir, const midi::RecordedWith& w) {
  // Slot sounds the rig has tidied away since: back from the reel's copy.
  std::error_code ec;
  for (const auto& t : w.tracks)
    for (const auto& slot : t.slots)
      if (slot.stored && !slot.state.empty()) {
        const auto to = midi_->settingsDir() / slot.state;
        const auto from = reelDir / midi::kRecordedSounds / std::filesystem::path(slot.state).filename();
        if (!std::filesystem::exists(to, ec) && std::filesystem::exists(from, ec)) {
          std::filesystem::create_directories(to.parent_path(), ec);
          std::filesystem::copy_file(from, to, ec);
        }
      }
  midi_->applyTracks(w.tracks);
  std::string problems;
  for (const auto& [id, file] : w.sounds)
    if (midi_->instrumentLoaded(id))
      if (auto r = midi_->loadInstrumentSound(id, reelDir / file); !r) problems += std::format(" {}: {}.", id, r.error());
  if (auto* s = sessionOf(w.mixDevice))
    for (const auto& [id, v] : w.mix)
      if (const auto cur = s->getFloat(id); cur && std::abs(*cur - v) > 0.005f) (void)s->set(id, v);
  status_ = problems.empty() ? std::string("As recorded: the tracks, sounds and mix of the recording (the performance shows *)")
                             : "As recorded, but:" + problems;
}

void App::drawReelLink() {
  if (!reelLink_) return;
  auto& l = *reelLink_;
  if (!l.ask) {
    if (ImGui::GetTime() < l.checkAt || midi_->recallPending()) return;
    l.changes = reelChanges(l.with);
    if (l.changes.empty()) {
      status_ = l.with.performance.empty() ? std::string("Reel: everything as it was recorded")
                                           : std::format("Reel: \"{}\", as it was recorded", l.with.performance);
      reelLink_.reset();
      return;
    }
    l.ask = true;
    ImGui::OpenPopup("Recorded with");
  }
  if (!ImGui::IsPopupOpen("Recorded with")) ImGui::OpenPopup("Recorded with");
  if (ImGui::BeginPopupModal("Recorded with", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(l.with.performance.empty() ? "Changed since this reel was recorded:"
                                                       : std::format("Changed since this reel was recorded with \"{}\":", l.with.performance).c_str());
    for (const auto& c : l.changes) ImGui::BulletText("%s", c.c_str());
    if (!l.with.sounds.empty()) ImGui::TextDisabled("Software instruments' sounds can't be compared; As recorded loads them too.");
    ImGui::Spacing();
    bool done = false;
    if (ImGui::Button("As recorded")) {
      applyRecorded(l.dir, l.with);
      done = true;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The tracks, sounds and mixer as they were when it was recorded.\nThe performance shows as changed (*): update it, or load it again to go back.");
    ImGui::SameLine();
    if (ImGui::Button("As now") || ImGui::IsKeyPressed(ImGuiKey_Escape)) done = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the rig and the mixer as they are now");
    if (done) {
      ImGui::CloseCurrentPopup();
      reelLink_.reset();
    }
    ImGui::EndPopup();
  }
}

void App::recallScene(const DeviceModel& m, surface::DeviceLayout& layout, const std::string& name) {
  auto* s = sessionOf(m.info.id);
  if (!s) return;
  if (auto r = s->recallScene(name); !r) {
    status_ = "Scene recall failed: " + r.error().message;
    return;
  }
  layout.sceneRecalled(name, m);
  layout.showAll = false;
  markLayoutDirty();
  status_ = std::format("Scene: {}", name);
}

void App::storeScene(const DeviceModel& m, surface::DeviceLayout& layout, const std::string& name) {
  auto* s = sessionOf(m.info.id);
  if (!s) return;
  if (auto r = s->storeScene(name); !r) {
    status_ = "Storing the scene failed: " + r.error().message;
    return;
  }
  layout.sceneStored(name, m);
  markLayoutDirty();
  status_ = std::format("Scene stored: {}", name);
}

void App::drawChannelWindow(const DeviceModel& m, surface::DeviceLayout& layout) {
  ImGui::SetNextWindowSize(ImVec2(420, 520), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Channels", &showChannels_)) {
    ImGui::End();
    return;
  }
  if (ImGui::Button("Show all")) {
    for (const auto& ch : m.inputs) layout.setVisible(ch.number, true);
    markLayoutDirty();
  }
  ImGui::SameLine();
  if (ImGui::Button("Hide all")) {
    for (const auto& ch : m.inputs) layout.setVisible(ch.number, false);
    markLayoutDirty();
  }
  ImGui::SameLine();
  ImGui::TextDisabled("Labels here only change this app.");

  constexpr auto tableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH;
  if (ImGui::BeginTable("##channels", 4, tableFlags)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Show", ImGuiTableColumnFlags_WidthFixed, 40);
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 26);
    ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn("Label");
    ImGui::TableHeadersRow();
    for (const auto& ch : m.inputs) {
      ImGui::PushID(ch.number);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      bool visible = layout.isChosen(ch.number);
      if (ImGui::Checkbox("##vis", &visible)) {
        layout.setVisible(ch.number, visible);
        markLayoutDirty();
      }
      ImGui::TableNextColumn();
      ImGui::Text("%d", ch.number);
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(ch.hardwareLabel.c_str());
      ImGui::TableNextColumn();
      std::array<char, 64> buf{};
      const auto& custom = layout.channels[ch.number].label;
      std::copy_n(custom.begin(), std::min(custom.size(), buf.size() - 1), buf.begin());
      ImGui::SetNextItemWidth(-1);
      const std::string hint = ch.userLabel.empty() ? ch.hardwareLabel : ch.userLabel;
      if (ImGui::InputTextWithHint("##label", hint.c_str(), buf.data(), buf.size())) {
        layout.channels[ch.number].label = buf.data();
        markLayoutDirty();
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void App::drawStatusBar() {
  const auto& log = session().log();
  std::string text = status_;
  if (midiView()) text = midi_->status();
  if (recorderView()) {
    text = recorder_.info();
    if (!recorder_.status().empty()) text += (text.empty() ? "" : "     ") + recorder_.status();
  } else if (text.empty() && !log.empty()) {
    text = log.back().text;
  }
  ImGui::TextDisabled("%s", text.c_str());
  auto hint = std::string("Shift = fine  |  wheel adjusts");
  if (const auto audio = midi_->audioStatus(); !audio.empty()) hint += "  |  " + audio;
  if (layouts_.showFps) hint += std::format("  |  {:.0f} fps", ImGui::GetIO().Framerate);
  ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(hint.c_str()).x);
  ImGui::TextDisabled("%s", hint.c_str());
}

// ---- Devices: switcher, links, problems ----------------------------------------------------

void App::drawDeviceSwitcher(Toolbar& tb) {
  // One dropdown, however many devices: the one shown, its connection light, the X-Touch's
  // mark when it controls it.
  const float w = std::round(ImGui::GetFrameHeight() * 7.5f);
  tb.beginGroup("", w);
  auto dotOf = [](const Device& d) {
    return d.session->connected() ? theme::kStateOn : d.wasConnected ? theme::kStateWarning : theme::kStateDim;
  };
  auto statusOf = [](const Device& d) {
    return std::string(d.session->connected() ? "connected" : d.wasConnected ? "lost" : "not connected");
  };
  auto onController = [&](std::size_t i) { return anySurfaceConnected() && devices_[i].backend == surfaceDevice_; };
  const auto& cur = devices_[focus_];
  if (ui::dropButton("##devdrop", deviceName(cur), w,
                     {ui::Icon::Interface, dotOf(cur), 0, onController(focus_) ? theme::kSurfaceMark : 0}))
    ImGui::OpenPopup("##devlist");
  if (ImGui::IsItemHovered()) {
    const auto* desc = backends::findBackend(cur.backend);
    std::string tip = std::format("{}: {}", desc ? desc->displayName : cur.backend, statusOf(cur));
    if (!cur.session->log().empty()) tip += "\n" + cur.session->log().back().text;
    if (onController(focus_)) tip += "\nThe X-Touch controls this device";
    ImGui::SetTooltip("%s", tip.c_str());
  }
  Toolbar::popupBelowItem();
  if (ImGui::BeginPopup("##devlist")) {
    caption("DEVICES");
    for (std::size_t i = 0; i < devices_.size(); ++i) {
      const auto& d = devices_[i];
      if (ui::dropItem(std::format("##dev{}", i).c_str(), deviceName(d), statusOf(d), i == focus_, dotOf(d), 0,
                       onController(i) ? theme::kSurfaceMark : 0)) {
        focusDevice(i);
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Devices and their connections...")) openPrefs(Prefs::Devices);
    ImGui::EndPopup();
  }
  tb.endGroup();
}

void App::drawDevicesPopup() {
  caption("DEVICES");
  ImGui::BeginDisabled(fixedDevices_);
  for (const auto& desc : backends::builtinBackends()) {
    if (!desc.create || desc.id == "system") continue;
    bool use = std::ranges::contains(layouts_.devices, desc.id);
    const bool last = use && layouts_.devices.size() == 1;
    ImGui::BeginDisabled(last);
    if (ImGui::Checkbox(std::format("{}##use{}", desc.displayName, desc.id).c_str(), &use)) {
      if (use) layouts_.devices.push_back(desc.id);
      else std::erase(layouts_.devices, desc.id);
      devicesChanged_ = true;  // at the next update(): this frame still draws with the sessions it began with
      markLayoutDirty();
    }
    ImGui::EndDisabled();
  }
  // Any other audio interface (docs/AUDIO_DEVICES_PLAN.md): every device of the system,
  // speakers and HDMI included, except the ones a native backend drives. Each one ticked
  // gets Tormix's software mixer.
  {
    const auto now = ImGui::GetTime();
    if (now - systemDevicesAt_ > 3.0) {
      systemDevicesAt_ = now;
      systemDevices_.clear();
      for (auto& d : audio::systemDevices())
        if (d.outputs() > 0 && !backends::nativeAudioDevice(d.name)) systemDevices_.push_back(std::move(d));
    }
    // Chosen ones that aren't connected now stay listed, so they can be switched off.
    std::vector<std::pair<std::string, std::string>> rows;  // device name, what it has
    for (const auto& d : systemDevices_)
      rows.emplace_back(d.name, std::format("{} in, {} out", d.inputs(), d.outputs()));
    for (const auto& id : layouts_.devices)
      if (backends::kindOf(id) == "system") {
        const auto name = backends::optionsFor(id, {}).device;
        if (std::ranges::none_of(rows, [&](const auto& r) { return r.first == name; })) rows.emplace_back(name, "not connected");
      }
    if (!rows.empty()) {
      ImGui::Dummy(ImVec2(0, 6));
      caption("OTHER AUDIO INTERFACES");
      ImGui::TextDisabled("Tormix mixes their inputs and what it plays in software (Settings > Audio for the latency).");
    }
    for (const auto& [name, what] : rows) {
      const auto id = backends::systemId(name);
      bool use = std::ranges::contains(layouts_.devices, id);
      const bool last = use && layouts_.devices.size() == 1;
      ImGui::BeginDisabled(last);
      if (ImGui::Checkbox(std::format("{}##use{}", name, id).c_str(), &use)) {
        if (use) layouts_.devices.push_back(id);
        else std::erase(layouts_.devices, id);
        devicesChanged_ = true;
        markLayoutDirty();
      }
      ImGui::EndDisabled();
      ImGui::SameLine();
      ImGui::TextDisabled("%s", what.c_str());
    }
  }
  ImGui::EndDisabled();
  if (fixedDevices_) ImGui::TextDisabled("Chosen on the command line (--backend) for this run.");

  // CABLED TOGETHER: only with two devices or more. A picture: each device a box, its output
  // groups as jacks on the right edge, its input groups on the left; a cable for each link.
  // Drag from an output to an input to connect; click a cable to change or remove it.
  std::vector<std::size_t> shown;
  for (std::size_t i = 0; i < devices_.size(); ++i)
    if (devices_[i].session->model()) shown.push_back(i);
  if (shown.empty()) return;
  ImGui::Dummy(ImVec2(0, 10));
  caption("CABLED TOGETHER");
  const bool picture = shown.size() + layouts_.gear.size() >= 2;
  ImGui::TextDisabled(picture ? "Is one device cabled into another (e.g. by ADAT)? Drag from its outputs to the other's inputs."
                              : "Gear cabled into your interface that Tormix can't talk to (an ADAT preamp, a converter)?");
  ImGui::Dummy(ImVec2(0, 4));
  drawAddGear();
  if (!picture) return;

  auto shortName = [](const std::string& id) {
    const auto* d = backends::findBackend(id);
    return d && !d->shortName.empty() ? d->shortName : id;
  };
  struct Jack {
    std::string key;    // outputs: param prefix ("route.adat."); inputs: first input's label
    std::string label;  // "ADAT out 1-8", "ADAT 1-16"
    int count = 0;
    ImVec2 pos;         // where cables attach
  };
  struct Box {
    std::size_t device;
    std::string backend;  // a device's backend id, or "gear:<id>"
    std::vector<Jack> outs, ins;
    ImVec2 a, b;
    std::string title;
    bool gear = false;
    // Its channels by name, in sections that fold out (inputs, outputs, from the computer).
    struct Row {
      std::string hw, name;
      std::vector<std::string> nameIds;  // the device's name params ("input.1.name", ...)
      std::vector<int> channels;         // its channel numbers (names kept by Tormix when it can't)
      std::string mixId;                 // or its mix
    };
    struct Section {
      std::string title;
      std::vector<Row> rows;
    };
    std::vector<Section> sections;
    float jacksBottom = 0.0f;
  };
  std::vector<Box> boxes;
  for (const auto i : shown) {
    const auto& d = devices_[i];
    const auto& m = *d.session->model();
    Box box{i, d.backend, {}, {}, {}, {}, deviceName(d), false, {}, 0.0f};
    // Outputs: groups of numbered routing outputs ("route.adat.1".."route.adat.8").
    std::map<std::string, std::vector<std::string>> groups;
    // Only sockets a cable plugs into: not the routes to an internal mixer or to the computer.
    for (const auto& [id, prm] : m.params)
      if (id.starts_with("route.") && !id.starts_with("route.mixer.") && !id.starts_with("route.usb.") && !prm.info.group.empty() &&
          trailingNumber(id) > 0)
        groups[id.substr(0, id.find_last_of('.') + 1)].push_back(id);
    // "Line out 1 (Monitor L)" -> "Line out 1": the jack, not what the user calls it.
    auto plain = [](std::string label) {
      if (const auto paren = label.find(" ("); paren != std::string::npos) label.resize(paren);
      return label;
    };
    for (auto& [prefix, ids] : groups) {
      std::ranges::sort(ids, {}, [](const std::string& x) { return trailingNumber(x); });
      const auto* f = m.find(ids.front());
      const auto* l = m.find(ids.back());
      box.outs.push_back({prefix, f && l && !f->info.label.empty() ? rangeLabel(plain(f->info.label), plain(l->info.label)) : prefix,
                          static_cast<int>(ids.size()), {}});
    }
    // Inputs: hardware inputs grouped by name without the number ("ADAT 1".."ADAT 16").
    std::vector<std::pair<std::string, std::vector<const Channel*>>> ins;
    for (const auto& ch : m.inputs) {
      if (ch.kind == ChannelKind::Playback) continue;
      auto stem = ch.hardwareLabel;
      while (!stem.empty() && (std::isdigit(static_cast<unsigned char>(stem.back())) || stem.back() == ' ')) stem.pop_back();
      if (ins.empty() || ins.back().first != stem) ins.push_back({stem, {}});
      ins.back().second.push_back(&ch);
    }
    // A group split where cables land on it (Scarlett into ADAT 1-8, a preamp into 9-16): a jack each.
    for (const auto& [stem, chans] : ins) {
      std::set<std::size_t> cuts{0, chans.size()};
      for (const auto& l : layouts_.links) {
        if (l.to != d.backend) continue;
        const auto at = std::ranges::find(chans, l.toFirst, &Channel::hardwareLabel);
        if (at == chans.end()) continue;
        const auto k = static_cast<std::size_t>(at - chans.begin());
        cuts.insert(k);
        cuts.insert(std::min(chans.size(), k + static_cast<std::size_t>(l.count)));
      }
      for (auto it = cuts.begin(); std::next(it) != cuts.end(); ++it) {
        const auto* f = chans[*it];
        const auto* last = chans[*std::next(it) - 1];
        box.ins.push_back({f->hardwareLabel, rangeLabel(f->hardwareLabel, last->hardwareLabel), static_cast<int>(*std::next(it) - *it), {}});
      }
    }
    // Its channels by name: pairs as one row ("In 1/2 · D-05"), the mixes, the computer's.
    const auto& devLayout = layouts_.forDevice(m.info.id);
    auto pairRows = [&](auto keep) {
      std::vector<Box::Row> rows;
      for (const auto& ch : m.inputs) {
        if (!keep(ch)) continue;
        const Channel* partner = ch.stereoPartner ? m.input(*ch.stereoPartner) : nullptr;
        if (partner && partner->number < ch.number) continue;  // shown with its left side
        // The device's own name, else the one Tormix keeps for it.
        std::string name = ch.userLabel;
        if (name.empty())
          if (auto it = devLayout.channels.find(ch.number); it != devLayout.channels.end()) name = it->second.label;
        if (partner && name.size() > 2 && (name.ends_with(" L") || name.ends_with(" l"))) name.resize(name.size() - 2);
        Box::Row r{partner ? pairHardwareLabel(ch.hardwareLabel, partner->hardwareLabel) : ch.hardwareLabel, name, {ch.id + ".name"}, {ch.number}, {}};
        if (partner) {
          r.nameIds.push_back(partner->id + ".name");
          r.channels.push_back(partner->number);
        }
        rows.push_back(std::move(r));
      }
      return rows;
    };
    box.sections.push_back({"Inputs", pairRows([](const Channel& c) { return c.kind == ChannelKind::Analog || c.kind == ChannelKind::Digital; })});
    {
      Box::Section outs{"Outputs", {}};
      for (const auto& mix : m.mixes) {
        const auto name = devLayout.mixLabelFor(mix);
        outs.rows.push_back({mix.hardwareLabel.empty() ? mix.label : mix.hardwareLabel, name == mix.hardwareLabel ? std::string{} : name,
                             {"mix." + mix.id + ".name"}, {}, mix.id});
      }
      box.sections.push_back(std::move(outs));
    }
    box.sections.push_back({"From the computer", pairRows([](const Channel& c) { return c.kind == ChannelKind::Playback; })});
    std::erase_if(box.sections, [](const Box::Section& sec) { return sec.rows.empty(); });
    boxes.push_back(std::move(box));
  }

  // Other gear: outputs only.
  for (const auto& g : layouts_.gear) {
    Box box{0, std::string(surface::kGearPrefix) + g.id, {}, {}, {}, {}, g.name, true, {}, 0.0f};
    for (const auto& o : g.outputs) box.outs.push_back({o.name, std::format("{} 1-{}", o.name, o.count), o.count, {}});
    boxes.push_back(std::move(box));
  }
  // Senders on the left, receivers on the right: cables run left to right through the gap.
  std::ranges::stable_sort(boxes, [&](const Box& x, const Box& y) {
    auto sends = [&](const Box& b) { return std::ranges::any_of(layouts_.links, [&](const auto& l) { return l.from == b.backend; }); };
    return sends(x) && !sends(y);
  });
  // Layout: senders stacked in a left column, the others in a right one; cables cross the gap.
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float gap = 120.0f, rowH = ImGui::GetFrameHeight() + 4.0f, headH = ImGui::GetFrameHeight() + 10.0f;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float boxW = std::min(360.0f, (avail - gap) * 0.5f);
  auto sendsAny = [&](const Box& b) { return std::ranges::any_of(layouts_.links, [&](const auto& l) { return l.from == b.backend; }); };
  float colY[2] = {origin.y, origin.y};
  for (auto& b : boxes) {
    const int col = sendsAny(b) ? 0 : 1;
    float h = headH + rowH * static_cast<float>(std::max(b.outs.size(), b.ins.size())) + 8.0f;
    b.jacksBottom = h;
    const float secH = ImGui::GetTextLineHeight() + 8.0f, lineH = ImGui::GetFrameHeight() + 3.0f;  // a row: a name field
    for (const auto& sec : b.sections)
      h += secH + (unfoldRigSections || openRigSections_.contains(b.backend + "/" + sec.title)
                       ? lineH * static_cast<float>(sec.rows.size()) + 4.0f
                       : 0.0f);
    if (!b.sections.empty()) h += 6.0f;
    b.a = ImVec2(origin.x + static_cast<float>(col) * (boxW + gap), colY[col]);
    b.b = ImVec2(b.a.x + boxW, b.a.y + h);
    colY[col] += h + 10.0f;
    for (std::size_t r = 0; r < b.ins.size(); ++r) b.ins[r].pos = ImVec2(b.a.x, b.a.y + headH + rowH * (static_cast<float>(r) + 0.5f));
    for (std::size_t r = 0; r < b.outs.size(); ++r) b.outs[r].pos = ImVec2(b.b.x, b.a.y + headH + rowH * (static_cast<float>(r) + 0.5f));
  }
  const float maxH = std::max(colY[0], colY[1]) - origin.y;
  // The boxes.
  for (const auto& b : boxes) {
    dl->AddRectFilled(b.a, b.b, theme::kSurfaceCard, theme::kRadiusCard);
    dl->AddRect(b.a, b.b, theme::kBorder, theme::kRadiusCard);
    const float is = ImGui::GetFrameHeight() * 0.8f;
    // Other gear: the icon dimmed (Tormix doesn't talk to it); click its name for rename/remove.
    ui::drawIcon(dl, ui::Icon::Interface, ImVec2(b.a.x + 10 + is * 0.5f, b.a.y + headH * 0.5f), is,
                 b.gear ? theme::kTextMuted : theme::kBrandElectric, b.gear ? theme::kTextMuted : theme::kBrandSpark);
    dl->AddText(ImVec2(b.a.x + 18 + is, b.a.y + (headH - ImGui::GetTextLineHeight()) * 0.5f), theme::kText, b.title.c_str());
    if (b.gear) {
      ImGui::SetCursorScreenPos(b.a);
      ImGui::InvisibleButton(std::format("##gearhead{}", b.backend).c_str(), ImVec2(b.b.x - b.a.x, headH));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s: gear Tormix has no connection to\nClick to rename or remove it", b.title.c_str());
      if (ImGui::IsItemClicked()) {
        gearEditing_ = b.backend.substr(surface::kGearPrefix.size());
        gearName_.fill('\0');
        std::copy_n(b.title.begin(), std::min(b.title.size(), gearName_.size() - 1), gearName_.begin());
        ImGui::OpenPopup("##gearedit");
      }
    }
    for (const auto& j : b.ins) {
      dl->AddCircleFilled(j.pos, 5.0f, theme::kSurfaceWell);
      dl->AddCircle(j.pos, 5.0f, theme::kTextMuted, 12, 1.5f);
      dl->AddText(ImVec2(j.pos.x + 10, j.pos.y - ImGui::GetTextLineHeight() * 0.5f), theme::kTextCaption, j.label.c_str());
    }
    for (const auto& j : b.outs) {
      dl->AddCircleFilled(j.pos, 5.0f, theme::kSurfaceWell);
      dl->AddCircle(j.pos, 5.0f, theme::kBrandSpark, 12, 1.5f);
      const float tw = ImGui::CalcTextSize(j.label.c_str()).x;
      dl->AddText(ImVec2(j.pos.x - 10 - tw, j.pos.y - ImGui::GetTextLineHeight() * 0.5f), theme::kTextCaption, j.label.c_str());
    }
    // Its channels by name, in sections that fold out; click a name to rename it.
    if (!b.sections.empty()) {
      float y = b.a.y + b.jacksBottom;
      dl->AddLine(ImVec2(b.a.x + 8, y), ImVec2(b.b.x - 8, y), theme::kBorderDivider);
      y += 4.0f;
      const float secH = ImGui::GetTextLineHeight() + 8.0f, lineH = ImGui::GetFrameHeight() + 3.0f;  // a row: a name field
      float portColumn = 0.0f;  // as wide as the box's longest port name: names line up in every section
      for (const auto& sec : b.sections)
        for (const auto& r : sec.rows) portColumn = std::max(portColumn, ImGui::CalcTextSize(r.hw.c_str()).x);
      portColumn += 16.0f;
      for (const auto& sec : b.sections) {
        const std::string key = b.backend + "/" + sec.title;
        if (unfoldRigSections) openRigSections_.insert(key);
        const bool open = openRigSections_.contains(key);
        ImGui::SetCursorScreenPos(ImVec2(b.a.x + 4, y));
        if (ImGui::InvisibleButton(("##sec" + key).c_str(), ImVec2(b.b.x - b.a.x - 8, secH))) {
          if (open) openRigSections_.erase(key);
          else openRigSections_.insert(key);
        }
        const bool hot = ImGui::IsItemHovered();
        if (hot) dl->AddRectFilled(ImVec2(b.a.x + 4, y), ImVec2(b.b.x - 4, y + secH), theme::kSurfaceCardHover, theme::kRadiusFrame);
        const float cy = y + secH * 0.5f, t = 4.0f, cx = b.a.x + 16;
        if (open) dl->AddTriangleFilled(ImVec2(cx - t, cy - t * 0.5f), ImVec2(cx + t, cy - t * 0.5f), ImVec2(cx, cy + t * 0.6f), theme::kTextMuted);
        else dl->AddTriangleFilled(ImVec2(cx - t * 0.5f, cy - t), ImVec2(cx - t * 0.5f, cy + t), ImVec2(cx + t * 0.6f, cy), theme::kTextMuted);
        dl->AddText(ImVec2(b.a.x + 28, cy - ImGui::GetTextLineHeight() * 0.5f), theme::kText, sec.title.c_str());
        const auto count = std::format("{}", sec.rows.size());
        dl->AddText(ImVec2(b.b.x - 12 - ImGui::CalcTextSize(count.c_str()).x, cy - ImGui::GetTextLineHeight() * 0.5f), theme::kTextMuted,
                    count.c_str());
        y += secH;
        if (!open) continue;
        for (const auto& r : sec.rows) {
          // The port (grey), and a field with the user's name for it: click and type, Enter saves.
          const float nx = b.a.x + 28, namesX = nx + portColumn;
          const float fh = ImGui::GetFrameHeight();
          dl->AddText(ImVec2(nx, y + (fh - ImGui::GetTextLineHeight()) * 0.5f), theme::kTextMuted, r.hw.c_str());
          const std::string id = b.backend + "/" + r.hw;
          auto& buf = rigNameBufs_[id];
          ImGui::SetCursorScreenPos(ImVec2(namesX, y));
          ImGui::SetNextItemWidth(b.b.x - namesX - 10);
          ImGui::PushID(id.c_str());
          const bool editing = ImGui::GetActiveID() == ImGui::GetID("##name");
          if (!editing) {  // follow the device's name while not typing; the port's own when it has none
            buf.fill('\0');
            const std::string& current = r.name.empty() ? r.hw : r.name;
            std::copy_n(current.begin(), std::min(current.size(), buf.size() - 1), buf.begin());
          }
          ImGui::InputText("##name", buf.data(), buf.size());
          if (ImGui::IsItemDeactivatedAfterEdit() && b.device < devices_.size()) {
            // Into the device when it stores names (a pair gets "Name L" and "Name R", like the
            // strips write it); else Tormix keeps the name (the Scarlett 2nd gen stores none).
            // The port's own name (or nothing) means no name of its own.
            const std::string typed = buf.data();
            const std::string name = typed == r.hw ? std::string{} : typed;
            auto& ses = *devices_[b.device].session;
            const bool onDevice = !r.nameIds.empty() && ses.param(r.nameIds.front()) && !ses.param(r.nameIds.front())->info.readOnly;
            const bool pair = r.nameIds.size() == 2 || r.channels.size() == 2;
            auto named = [&](std::size_t i) { return pair && !name.empty() ? name + (i == 0 ? " L" : " R") : name; };
            if (onDevice) {
              for (std::size_t i = 0; i < r.nameIds.size(); ++i) (void)ses.set(r.nameIds[i], named(i));
            } else if (const auto& md = ses.model()) {
              auto& lay = layouts_.forDevice(md->info.id);
              if (!r.mixId.empty()) lay.mixLabels[r.mixId] = name;
              for (std::size_t i = 0; i < r.channels.size(); ++i) lay.channels[r.channels[i]].label = named(i);
              markLayoutDirty();
            }
          }
          if (ImGui::IsItemHovered() && !editing) ImGui::SetTooltip("%s: its name in the mixer (stored in the device)", r.hw.c_str());
          ImGui::PopID();
          y += lineH;
        }
        y += 4.0f;
      }
    }
  }
  auto findBox = [&](const std::string& backend) -> Box* {
    for (auto& b : boxes)
      if (b.backend == backend) return &b;
    return nullptr;
  };
  auto cable = [&](ImVec2 p, ImVec2 q, ImU32 col, float thick) {
    const float dx = std::max(40.0f, std::abs(q.x - p.x) * 0.5f);
    dl->AddBezierCubic(p, ImVec2(p.x + dx, p.y), ImVec2(q.x - dx, q.y), q, col, thick, 24);
  };
  auto nearCable = [&](ImVec2 p, ImVec2 q, ImVec2 m) {
    const float dx = std::max(40.0f, std::abs(q.x - p.x) * 0.5f);
    for (int i = 0; i <= 24; ++i) {
      const float t = static_cast<float>(i) / 24.0f, u = 1.0f - t;
      const ImVec2 c(u * u * u * p.x + 3 * u * u * t * (p.x + dx) + 3 * u * t * t * (q.x - dx) + t * t * t * q.x,
                     u * u * u * p.y + 3 * u * u * t * p.y + 3 * u * t * t * q.y + t * t * t * q.y);
      if ((c.x - m.x) * (c.x - m.x) + (c.y - m.y) * (c.y - m.y) < 49.0f) return true;
    }
    return false;
  };
  // The cables, and where the input they land on starts.
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  std::optional<std::size_t> hotCable;
  for (std::size_t i = 0; i < layouts_.links.size(); ++i) {
    const auto& l = layouts_.links[i];
    auto* fb = findBox(l.from);
    auto* tb = findBox(l.to);
    if (!fb || !tb) continue;
    const auto o = std::ranges::find(fb->outs, l.fromPrefix, &Jack::key);
    if (o == fb->outs.end()) continue;
    // The input group that holds its first input.
    const Jack* in = nullptr;
    for (const auto& j : tb->ins)
      if (j.key == l.toFirst) in = &j;
    if (!in) continue;
    const bool hot = ImGui::IsWindowHovered() && nearCable(o->pos, in->pos, mouse);
    if (hot) hotCable = i;
    cable(o->pos, in->pos, hot ? theme::kBrandSpark : theme::kBrandElectric, hot ? 4.0f : 3.0f);
    dl->AddCircleFilled(o->pos, 4.0f, theme::kBrandSpark);
    dl->AddCircleFilled(in->pos, 4.0f, theme::kBrandElectric);
  }
  // Dragging a new cable from an output.
  auto& dragging = cableDrag_;
  for (auto& b : boxes)
    for (const auto& j : b.outs) {
      ImGui::SetCursorScreenPos(ImVec2(j.pos.x - 9, j.pos.y - 9));
      ImGui::InvisibleButton(std::format("##out{}{}", b.backend, j.key).c_str(), ImVec2(18, 18));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nDrag to the inputs it's cabled into", j.label.c_str());
      if (ImGui::IsItemActivated()) dragging = std::pair{b.backend, j.key};
    }
  if (dragging && !findBox(dragging->first)) dragging.reset();  // its device went meanwhile
  if (dragging) {
    if (auto* fb = findBox(dragging->first)) {
      const auto o = std::ranges::find(fb->outs, dragging->second, &Jack::key);
      if (o != fb->outs.end()) cable(o->pos, mouse, theme::kBrandSpark, 3.0f);
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        // Dropped: on an input jack of another device?
        for (auto& tb : boxes)
          for (const auto& j : tb.ins)
            if (tb.backend != dragging->first && std::abs(mouse.x - j.pos.x) < 14 && std::abs(mouse.y - j.pos.y) < 12 && o != fb->outs.end()) {
              std::erase_if(layouts_.links, [&](const surface::DeviceLink& l) { return l.from == fb->backend && l.fromPrefix == o->key; });
              layouts_.links.push_back({.from = fb->backend, .fromPrefix = o->key, .count = o->count, .to = tb.backend, .toFirst = j.key});
              markLayoutDirty();
            }
        dragging.reset();
      }
    }
  }
  // Click a cable: where it starts on the inputs, or remove it.
  auto& editing = cableEditing_;
  if (hotCable && !dragging) {
    const auto& l = layouts_.links[*hotCable];
    ImGui::SetTooltip("%s into %s, from %s\nClick to change or remove", l.fromPrefix.c_str(), shortName(l.to).c_str(), l.toFirst.c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      editing = *hotCable;
      ImGui::OpenPopup("##cable");
    }
  }
  if (ImGui::BeginPopup("##gearedit")) {
    auto it = std::ranges::find(layouts_.gear, gearEditing_, &surface::OtherGear::id);
    if (it != layouts_.gear.end()) {
      ImGui::SetNextItemWidth(200);
      if (ImGui::InputText("Name", gearName_.data(), gearName_.size()) && gearName_[0]) {
        it->name = gearName_.data();
        markLayoutDirty();
      }
      ImGui::Separator();
      if (ImGui::MenuItem(std::format("Remove {}", it->name).c_str())) {
        const auto from = std::string(surface::kGearPrefix) + it->id;
        std::erase_if(layouts_.links, [&](const surface::DeviceLink& l) { return l.from == from; });
        layouts_.gear.erase(it);
        markLayoutDirty();
      }
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("##cable")) {
    if (editing < layouts_.links.size()) {
      auto& l = layouts_.links[editing];
      ImGui::TextDisabled("%s: %d outputs into %s", shortName(l.from).c_str(), l.count, shortName(l.to).c_str());
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted("Starting at");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(140);
      if (const auto* dst = sessionFor(l.to); dst && dst->model() && ImGui::BeginCombo("##first", l.toFirst.c_str())) {
        for (const auto& ch : dst->model()->inputs)
          if (ch.kind != ChannelKind::Playback && ImGui::Selectable(ch.hardwareLabel.c_str(), ch.hardwareLabel == l.toFirst)) {
            l.toFirst = ch.hardwareLabel;
            markLayoutDirty();
          }
        ImGui::EndCombo();
      }
      ImGui::Separator();
      if (ImGui::MenuItem("Remove this cable")) {
        layouts_.links.erase(layouts_.links.begin() + static_cast<std::ptrdiff_t>(editing));
        markLayoutDirty();
      }
    }
    ImGui::EndPopup();
  }
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + maxH + 6.0f));
  ImGui::Dummy(ImVec2(0, 0));
}

void App::drawAddGear() {
  if (ImGui::Button("+  Other gear...")) {
    gearName_.fill('\0');
    gearOutput_ = 0;
    gearCount_ = 8;
    ImGui::OpenPopup("##addgear");
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Gear Tormix can't talk to but that's cabled into a device (an ADAT preamp, a converter):\n"
                      "shown here with its cable, and on the strips it feeds");
  if (ImGui::BeginPopup("##addgear")) {
    caption("OTHER GEAR");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##gearname", "Its name, e.g. Ultragain", gearName_.data(), gearName_.size());
    static constexpr std::array<std::pair<const char*, int>, 4> kOuts{{{"ADAT out", 8}, {"S/PDIF out", 2}, {"AES out", 2}, {"Line out", 8}}};
    ImGui::SetNextItemWidth(140);
    if (ImGui::BeginCombo("##gearout", kOuts[static_cast<std::size_t>(gearOutput_)].first)) {
      for (int i = 0; i < static_cast<int>(kOuts.size()); ++i)
        if (ImGui::Selectable(kOuts[static_cast<std::size_t>(i)].first, i == gearOutput_)) {
          gearOutput_ = i;
          gearCount_ = kOuts[static_cast<std::size_t>(i)].second;
        }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::InputInt("##gearcount", &gearCount_);
    gearCount_ = std::clamp(gearCount_, 1, 64);
    ImGui::SameLine();
    ImGui::TextDisabled("outputs");
    const std::string name = gearName_.data();
    ImGui::BeginDisabled(name.empty());
    if (ImGui::Button("Add", ImVec2(120, 0))) {
      std::string id;
      for (const char c : name) id += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '-';
      for (int n = 2; std::ranges::any_of(layouts_.gear, [&](const auto& g) { return g.id == id; }); ++n) id += std::to_string(n);
      layouts_.gear.push_back({id, name, {{kOuts[static_cast<std::size_t>(gearOutput_)].first, gearCount_}}});
      markLayoutDirty();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Then drag a cable from it.");
    ImGui::EndPopup();
  }
}

void App::drawRightGroup(Toolbar& tb, const DeviceModel* m) {
  struct Item {
    const char* id;
    ui::Icon icon;
    bool* flag;
    std::string tip;
  };
  std::vector<Item> items;
  if (m && !midiView()) {
    const std::string name = m->info.name;
    if (!settingRows(*m).empty())
      items.push_back({"##settings", ui::Icon::Gear, &deviceSettings_, std::format("{} settings (stored in the interface)", name)});
  }
  items.push_back({"##tools", ui::Icon::Tools, &toolsMenu_, "Tools: settings, instruments per device, SysEx (backups, firmware)"});
  items.push_back({"##help", ui::Icon::Help, &helpMenu_, "Help: keyboard shortcuts, about Tormix"});
  tb.beginRightGroup(controllerButtonsWidth() + ImGui::GetStyle().ItemSpacing.x +
                     ui::iconSegmentWidth() * static_cast<float>(items.size()) + static_cast<float>(items.size() - 1));
  drawControllerButtons();
  ImGui::SameLine();
  for (std::size_t i = 0; i < items.size(); ++i) {
    auto& it = items[i];
    if (i) ImGui::SameLine(0, 1);
    const bool lit = it.flag == &helpMenu_ ? showAbout_ : it.flag == &toolsMenu_ ? false : *it.flag;
    if (ui::iconSegment(it.id, it.icon, lit, kNeutralOn, segPos(i, items.size()))) {
      *it.flag = !*it.flag;
      anchorWindow(it.flag);
      if (std::exchange(deviceSettings_, false)) {  // the shown device's own settings
        prefsDevice_ = devices_[focus_].backend;
        openPrefs(Prefs::Hardware);
      }
    }
    if (it.flag == &toolsMenu_) {
      if (std::exchange(toolsMenu_, false)) ImGui::OpenPopup("##toolsmenu");
      Toolbar::popupBelowItem();
      if (ImGui::BeginPopup("##toolsmenu")) {
        if (ImGui::MenuItem("Settings...", "Cmd+,")) openPrefs(Prefs::General);
        ImGui::Separator();
        if (ImGui::MenuItem("Instruments: sound lists per device...")) midi_->showInstruments();
        if (ImGui::MenuItem("SysEx: back up, restore, update firmware...")) midi_->showSysex();
        ImGui::EndPopup();
      }
    }
    if (it.flag == &helpMenu_) {
      if (std::exchange(helpMenu_, false)) ImGui::OpenPopup("##helpmenu");
      anchorWindow(&showAbout_);
      Toolbar::popupBelowItem();
      if (ImGui::BeginPopup("##helpmenu")) {
        if (ImGui::MenuItem("What does a button do?")) openControllerHelp();
        if (ImGui::MenuItem("Commands and their keys")) openPrefs(Prefs::Shortcuts);
        if (ImGui::MenuItem("About Tormix", nullptr, showAbout_)) showAbout_ = !showAbout_;
        ImGui::EndPopup();
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", it.tip.c_str());
  }
  tb.endGroup();
}

std::vector<std::string> App::deviceProblems() const {
  std::vector<std::string> out;
  for (const auto& d : devices_) {
    const auto& m = d.session->model();
    if (!m) {
      if (d.wasConnected) out.push_back(std::format("{} lost", deviceName(d)));
      continue;
    }
    if (const auto* p = m->find("device.clock.locked"); p && std::get<float>(p->value) < 0.5f)
      out.push_back(std::format("{}: clock not locked", m->info.name));
    // A software mixer whose inputs are too slow to hear (docs/AUDIO_DEVICES_PLAN.md).
    if (const auto* p = m->find("device.inputsHeard"); p && std::get<float>(p->value) < 0.5f && on(*d.session, "device.mixInTormix")) {
      const auto* lat = m->find("device.latency");
      out.push_back(std::format("{}: inputs not heard, input to output takes {} (Settings > Audio: latency limit)", m->info.name,
                                lat ? std::get<std::string>(lat->value) : std::string("too long")));
    }
  }
  // A linked output with nothing routed to it cuts the receiving channel off.
  for (const auto& l : layouts_.links) {
    const auto* src = sessionFor(l.from);
    if (!src || !src->model() || !sessionFor(l.to)) continue;
    for (int k = 1; k <= l.count; ++k) {
      const auto* p = src->param(l.fromPrefix + std::to_string(k));
      if (p && enumIndex(*p) == 0)
        out.push_back(std::format("{}: {} gets nothing", src->model()->info.name, p->info.label.empty() ? p->info.id : p->info.label));
    }
  }
  return out;
}

std::optional<App::LinkedSource> App::linkedSource(const Channel& ch) const {
  const auto& model = session().model();
  if (!model) return std::nullopt;
  const auto& ins = model->inputs;
  for (const auto& l : layouts_.links) {
    if (l.to != devices_[focus_].backend) continue;
    const auto first = std::ranges::find(ins, l.toFirst, &Channel::hardwareLabel);
    const auto self = std::ranges::find(ins, ch.number, &Channel::number);
    if (first == ins.end() || self == ins.end()) continue;
    const auto k = self - first;
    if (k < 0 || k >= l.count) continue;
    if (const auto* g = layouts_.gearFor(l.from))  // gear Tormix can't read: just where it comes from
      return LinkedSource{nullptr, std::format("{} {}", l.fromPrefix, k + 1), g->name};
    const auto* src = sessionFor(l.from);
    if (!src || !src->model()) continue;
    return LinkedSource{src, l.fromPrefix + std::to_string(k + 1), src->model()->info.name};
  }
  return std::nullopt;
}

void App::drawLinkMeters(const Channel& ch, const Channel* partner, float w) {
  const float h = ImGui::GetFrameHeight();
  std::vector<LinkedSource> sources;
  for (const Channel* c : {&ch, partner})
    if (c)
      if (auto l = linkedSource(*c)) sources.push_back(std::move(*l));
  if (sources.empty()) {
    ImGui::Dummy(ImVec2(w, h));
    return;
  }
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  // The link mark: two chain links, so the borrowed meter never passes for this device's own.
  const float markW = 14.0f;
  {
    const float cy = p0.y + h * 0.5f, x = p0.x + 2.0f;
    dl->AddRect(ImVec2(x, cy - 3.5f), ImVec2(x + 7.0f, cy + 1.5f), theme::kStateLink, 2.5f, 0, 1.5f);
    dl->AddRect(ImVec2(x + 4.0f, cy - 1.5f), ImVec2(x + 11.0f, cy + 3.5f), theme::kStateLink, 2.5f, 0, 1.5f);
  }
  const ImVec2 p(p0.x + markW, p0.y);
  w -= markW;
  if (!sources.front().session) {
    // Other gear: no level to show, just where it comes from.
    const std::string text = fitText(std::format("from {}", sources.front().device), w - 4);
    dl->AddText(ImVec2(p.x + 2, p.y + (h - ImGui::GetTextLineHeight()) * 0.5f), theme::kTextMuted, text.c_str());
    ImGui::InvisibleButton("##linkmeter", ImVec2(w + markW, h));
    if (ImGui::IsItemHovered()) {
      std::string outs;
      for (const auto& l : sources) outs += (outs.empty() ? "" : ", ") + l.paramId;
      ImGui::SetTooltip("Cabled from %s (%s).\nTormix can't read its level: it has no connection to it.\n\nSet up under Settings > Devices.",
                        sources.front().device.c_str(), outs.c_str());
    }
    return;
  }
  const float barH = 5.0f, gap = 2.0f;
  const auto n = static_cast<float>(sources.size());
  float y = p.y + (h - (n * barH + (n - 1) * gap)) * 0.5f;
  std::string tip = std::format("Linked: cabled from the {}.\nIts level there, before it arrives here:", sources.front().device);
  for (const auto& l : sources) {
    const auto* param = l.session->param(l.paramId);
    const bool off = !param || enumIndex(*param) == 0;
    const auto v = smoothMeter(l.session->model()->info.id + "/" + l.paramId, l.session->meter(l.paramId).value_or(0.0f));
    hMeter(dl, ImVec2(p.x + 2, y), ImVec2(p.x + w - 2, y + barH), off ? ui::MeterView{} : v);
    y += barH + gap;
    const std::string out = param && !param->info.label.empty() ? param->info.label : l.paramId;
    tip += off ? std::format("\n  {}: nothing routed to it", out)
               : std::format("\n  {} -> {}: {}", formatValue(*param), out,
                             v.db <= ui::kMeterFloorDb ? std::string("silent") : std::format("{:.0f} dBFS", v.db));
  }
  ImGui::InvisibleButton("##linkmeter", ImVec2(w + markW, h));
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n\nSet up under Settings > Devices.", tip.c_str());
}

std::optional<App::Arrival> App::linkArrival(const std::string& id) {
  const std::string& self = devices_[focus_].backend;
  for (const auto& l : layouts_.links) {
    if (l.from != self || !id.starts_with(l.fromPrefix)) continue;
    const int k = trailingNumber(id);
    if (k < 1 || k > l.count) continue;
    const auto* dst = sessionFor(l.to);
    if (!dst || !dst->model()) return std::nullopt;
    const auto& ins = dst->model()->inputs;
    const auto first = std::ranges::find(ins, l.toFirst, &Channel::hardwareLabel);
    if (first == ins.end() || std::distance(first, ins.end()) < k) return std::nullopt;
    const Channel& ch = *(first + (k - 1));
    const auto* desc = backends::findBackend(l.to);
    return Arrival{desc && !desc->shortName.empty() ? desc->shortName : l.to,
                   layouts_.forDevice(dst->model()->info.id).labelFor(ch), ch.hardwareLabel};
  }
  return std::nullopt;
}

void App::drawRouterView(const DeviceModel& m, float height) {
  auto& layout = layouts_.forDevice(m.info.id);
  // Rows: routing params by group; groups with a linked output first.
  std::map<std::string, std::vector<const Param*>> groups;
  for (const auto& [id, p] : m.params)
    if (p.info.kind == ParamKind::Enum && !p.info.group.empty() && p.info.group != "Device") groups[p.info.group].push_back(&p);
  if (groups.empty()) {
    ImGui::TextDisabled("This device has nothing to route.");
    return;
  }
  for (auto& [g, ps] : groups) std::ranges::sort(ps, {}, [](const Param* p) { return trailingNumber(p->info.id); });
  std::vector<std::pair<std::string, bool>> order;  // group, linked
  for (const auto& [g, ps] : groups)
    order.emplace_back(g, std::ranges::any_of(ps, [&](const Param* p) { return linkArrival(p->info.id).has_value(); }));
  std::ranges::stable_sort(order, [](const auto& a, const auto& b) { return a.second && !b.second; });

  // Columns: the sources every routing param offers (its enum labels; 0 = Off). Physical inputs
  // always; other families (computer playback, mixes) when switched on.
  const auto& labels = groups.begin()->second.front()->info.enumLabels;
  const auto nLabels = labels.size();
  auto inputFor = [&](const std::string& label) -> const Channel* {
    const auto it = std::ranges::find(m.inputs, label, &Channel::hardwareLabel);
    return it == m.inputs.end() ? nullptr : &*it;
  };
  // Always shown: the physical inputs. The rest (the computer's playback, the mixes) by family, when switched on.
  auto alwaysShown = [&](const std::string& label) {
    const auto* ch = inputFor(label);
    return ch && ch->kind != ChannelKind::Playback;
  };
  std::vector<std::string> families;  // other families, in order
  for (std::size_t i = 1; i < nLabels; ++i)
    if (!alwaysShown(labels[i]) && std::ranges::find(families, sourceFamily(labels[i])) == families.end())
      families.push_back(sourceFamily(labels[i]));
  struct Col {
    int source = -1;  // -1: a gap between families
  };
  std::vector<Col> cols;
  std::string prevFamily;
  for (std::size_t i = 1; i < nLabels; ++i) {
    const bool input = alwaysShown(labels[i]);
    const auto fam = sourceFamily(labels[i]);
    if (!input && !matrixShown_.contains(fam)) continue;
    if (!prevFamily.empty() && fam != prevFamily) cols.push_back({});
    cols.push_back({static_cast<int>(i)});
    prevFamily = fam;
  }
  auto sourceName = [&](int src) {
    if (const auto* ch = inputFor(labels[static_cast<std::size_t>(src)])) return layout.labelFor(*ch);
    return labels[static_cast<std::size_t>(src)];
  };
  auto sourceTitle = [&](int src) {  // "TD-25 L (In 3)"
    const auto name = sourceName(src);
    const auto& hw = labels[static_cast<std::size_t>(src)];
    return name == hw ? name : std::format("{} ({})", name, hw);
  };

  // Header line: what the view is, what else can be shown.
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("Click a cell to send that source to that output. Each output takes one source; a source can feed any number.");
  for (const auto& fam : families) {
    ImGui::SameLine();
    bool on = matrixShown_.contains(fam);
    const auto label = fam == "Playback" ? std::string("From the computer") : fam == "Mix" ? std::string("Internal mixes") : fam;
    if (ImGui::Checkbox(std::format("{}##fam", label).c_str(), &on)) {
      if (on) matrixShown_.insert(fam);
      else matrixShown_.erase(fam);
    }
  }

  const float cellW = 22.0f, gapW = 8.0f, rowH = ImGui::GetFrameHeight();
  const float nameLen = 96.0f, meterLen = 48.0f;
  const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit |
                                ImGuiTableFlags_NoPadInnerX | ImGuiTableFlags_BordersOuter;
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
  if (!ImGui::BeginTable("##matrix", static_cast<int>(cols.size()) + 2, flags, ImVec2(0, height - ImGui::GetFrameHeightWithSpacing()))) {
    ImGui::PopStyleVar();
    return;
  }
  ImGui::TableSetupScrollFreeze(1, 1);
  ImGui::TableSetupColumn("out", ImGuiTableColumnFlags_WidthFixed, 230.0f);
  for (std::size_t c = 0; c < cols.size(); ++c)
    ImGui::TableSetupColumn(std::format("##c{}", c).c_str(), ImGuiTableColumnFlags_WidthFixed, cols[c].source < 0 ? gapW : cellW);
  ImGui::TableSetupColumn("level", ImGuiTableColumnFlags_WidthFixed, 220.0f);

  auto* dl = ImGui::GetWindowDrawList();
  std::pair<int, int> hover{-1, -1};
  const auto [hoverRow, hoverSrc] = matrixHover_;

  // Header row: source names (standing up) and their levels.
  ImGui::TableNextRow(ImGuiTableRowFlags_Headers, nameLen + meterLen + 14.0f);
  ImGui::TableNextColumn();
  {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(ImVec2(p.x + 8, p.y + nameLen + meterLen - ImGui::GetTextLineHeight()), theme::kTextCaption, "Outputs");
    dl->AddText(ImVec2(p.x + 8, p.y + 4), theme::kTextCaption, "Sources");
  }
  for (const auto& col : cols) {
    ImGui::TableNextColumn();
    if (col.source < 0) continue;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (col.source == hoverSrc) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, theme::kSurfaceCardHover);
    const auto* ch = inputFor(labels[static_cast<std::size_t>(col.source)]);
    bool used = false;
    for (const auto& [g, ps] : groups)
      used = used || std::ranges::any_of(ps, [&](const Param* q) { return enumIndex(*q) == static_cast<std::size_t>(col.source); });
    const float lineH = ImGui::GetTextLineHeight();
    verticalText(dl, ImVec2(p.x + (cellW - lineH) * 0.5f, p.y + nameLen), sourceName(col.source),
                 used ? theme::kText : theme::kTextMuted, nameLen - 4.0f);
    if (ch) {
      const float mx = p.x + cellW * 0.5f - 3.0f;
      vMeter(dl, ImVec2(mx, p.y + nameLen + 6), ImVec2(mx + 6, p.y + nameLen + 6 + meterLen),
             meterView(ch->id).value_or(ui::MeterView{}));
    }
    ImGui::PushID(col.source);
    ImGui::InvisibleButton("##src", ImVec2(cellW, nameLen + meterLen + 10));
    auto& rename = sourceRename_;
    if (ch && (ImGui::IsItemClicked(ImGuiMouseButton_Right) ||
               (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)))) {
      rename.fill('\0');
      const auto cur = layout.labelFor(*ch);
      if (cur != ch->hardwareLabel) std::copy_n(cur.begin(), std::min(cur.size(), rename.size() - 1), rename.begin());
      ImGui::OpenPopup("##rename");
    }
    if (ch && ImGui::BeginPopup("##rename")) {
      ImGui::TextDisabled("Name for %s on this device (empty: %s)", ch->hardwareLabel.c_str(), ch->hardwareLabel.c_str());
      if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
      ImGui::SetNextItemWidth(220);
      if (ImGui::InputText("##name", rename.data(), rename.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        layout.channels[ch->number].label = rename.data();
        markLayoutDirty();
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
    if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
      const auto v = ch ? meterView(ch->id) : std::nullopt;
      ImGui::SetTooltip("%s%s%s", sourceTitle(col.source).c_str(),
                        !ch ? "" : !used ? "\nNot sent anywhere" : v && v->peakDb > ui::kMeterFloorDb ? std::format("\nPeak {:.0f} dBFS", v->peakDb).c_str() : "\nSilent",
                        ch ? "\nDouble-click to name it" : "");
      hover = {-1, col.source};
    }
  }
  ImGui::TableNextColumn();

  // Rows: per group, a header (fold, link hint), then one row per output.
  int row = 0;
  for (const auto& [g, linked] : order) {
    const auto& ps = groups[g];
    ImGui::TableNextRow(0, rowH + (linked ? ImGui::GetTextLineHeight() : 0.0f) + 6.0f);
    ImGui::TableNextColumn();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f);
    const auto fed = std::ranges::count_if(ps, [](const Param* q) { return enumIndex(*q) != 0; });
    ImGui::SetNextItemOpen(ps.size() <= 10, ImGuiCond_FirstUseEver);
    const bool open = ImGui::TreeNodeEx(std::format("{}##grp", g).c_str(), ImGuiTreeNodeFlags_NoTreePushOnOpen);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%zd of %zu fed", fed, ps.size());
    if (linked) {
      // Where these outputs are cabled to (a rig link), as a hint: the device, not its channels.
      std::string dev, first, last;
      for (const auto* q : ps)
        if (auto a = linkArrival(q->info.id)) {
          if (dev.empty()) dev = a->device, first = q->info.label;
          last = q->info.label;
        }
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetTreeNodeToLabelSpacing());
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateLink), "Linked to %s", dev.c_str());
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s to %s are cabled to the %s.\nSet up under Devices (the ... in the device switcher).",
                          first.c_str(), last.c_str(), dev.c_str());
    }
    for (std::size_t c = 0; c < cols.size() + 1; ++c) ImGui::TableNextColumn();
    if (!open) {
      row += static_cast<int>(ps.size());
      continue;
    }

    for (const auto* p : ps) {
      const int r = row++;
      const std::string& id = p->info.id;
      const auto cur = static_cast<int>(enumIndex(*p).value_or(0));
      const auto to = linkArrival(id);
      ImGui::PushID(id.c_str());
      ImGui::TableNextRow(0, rowH);
      if (r == hoverRow) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, theme::kSurfaceCardHover);
      ImGui::TableNextColumn();
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetTreeNodeToLabelSpacing());
      ImGui::AlignTextToFramePadding();
      const auto& label = p->info.label.empty() ? id : p->info.label;
      if (cur == 0 && to) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", label.c_str());
      else ImGui::TextUnformatted(label.c_str());
      if (ImGui::IsItemHovered()) {
        hover = {r, -1};
        if (to) ImGui::SetTooltip("%s\nCabled to the %s (%s)%s", label.c_str(), to->device.c_str(), to->hardware.c_str(),
                                  cur == 0 ? "\nNothing feeds it: that input gets silence" : "");
      }

      for (const auto& col : cols) {
        ImGui::TableNextColumn();
        if (col.source < 0) continue;
        const auto si = static_cast<std::size_t>(col.source);
        const std::string& why = si < p->info.enumBlocked.size() ? p->info.enumBlocked[si] : std::string{};
        const bool lit = cur == col.source;
        if (col.source == hoverSrc && r != hoverRow) ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, theme::kSurfaceCardHover);
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton(std::format("##{}", col.source).c_str(), ImVec2(cellW, rowH));
        const bool hov = ImGui::IsItemHovered();
        const ImVec2 c(a.x + cellW * 0.5f, a.y + rowH * 0.5f);
        if (hov) {
          hover = {r, col.source};
          dl->AddRectFilled(ImVec2(a.x + 1, a.y + 1), ImVec2(a.x + cellW - 1, a.y + rowH - 1), theme::kControlHover, 3.0f);
        }
        if (lit) {
          dl->AddCircleFilled(c, 6.5f, theme::kStateCheck);
        } else if (!why.empty()) {
          const float k = 3.0f;
          dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), theme::kControl, 1.5f);
          dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), theme::kControl, 1.5f);
        } else {
          dl->AddCircleFilled(c, 2.5f, hov ? theme::kTextMuted : theme::kControlActive);
        }
        if (hov) {
          const auto src = sourceTitle(col.source);
          if (!why.empty()) ImGui::SetTooltip("%s can't take %s:\n%s", label.c_str(), src.c_str(), why.c_str());
          else if (lit) ImGui::SetTooltip("%s gets %s.\nClick: turn it off", label.c_str(), src.c_str());
          else ImGui::SetTooltip("Click: %s gets %s\n(now: %s)", label.c_str(), src.c_str(), cur == 0 ? "nothing" : sourceTitle(cur).c_str());
        }
        if (ImGui::IsItemClicked() && why.empty())
          (void)session().set(id, enumValue(lit ? 0 : si, nLabels));
      }

      // Its level, and its source when that column is hidden.
      ImGui::TableNextColumn();
      {
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const auto v = cur == 0 ? std::nullopt : meterView(id);
        hMeter(dl, ImVec2(a.x + 10, a.y + rowH * 0.5f - 3), ImVec2(a.x + 80, a.y + rowH * 0.5f + 3), v.value_or(ui::MeterView{}));
        ImGui::Dummy(ImVec2(84, rowH));
        const bool shown = std::ranges::any_of(cols, [&](const Col& c) { return c.source == cur; });
        if (cur != 0 && !shown) {
          ImGui::SameLine();
          ImGui::AlignTextToFramePadding();
          ImGui::TextDisabled("<- %s", sourceTitle(cur).c_str());
        }
      }
      ImGui::PopID();
    }
  }
  ImGui::EndTable();
  ImGui::PopStyleVar();
  matrixHover_ = hover;
}

// ---------- the controller help (docs/CONTROLLER_HELP_PLAN.md) ----------

void App::openControllerHelp() {
  if (helpOpen_) return;
  helpOpen_ = helpOpenNow_ = true;
  helpShown_ = -1;
  midi_->setInspecting(true);
}

void App::closeControllerHelp() {
  if (!helpOpen_) return;
  helpOpen_ = false;
  midi_->setInspecting(false);
}

std::string App::keyTextFor(std::optional<surface::Command> c) const {
  if (!c) return {};
  const auto* info = surface::commandInfo(*c);
  if (!info) return {};
  const auto key = keyFor(*info);
  return key.empty() ? std::string() : keyText(key);
}

void App::addHelpCard(HelpCard card) {
  // A fader or knob moving: one card that follows it.
  if (!helpCards_.empty() && helpCards_.back().device == card.device && helpCards_.back().control == card.control)
    helpCards_.pop_back();
  helpCards_.push_back(std::move(card));
  if (helpCards_.size() > 9) helpCards_.erase(helpCards_.begin());
  helpShown_ = -1;
}

void App::controllerHelpKeys() {
  // The keys are the help's while it is open: each says what it does, and nothing else sees it.
  const auto& io = ImGui::GetIO();
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    ImGui::SetKeyOwner(ImGuiKey_Escape, ImGuiKeyOwner_Any, ImGuiInputFlags_LockUntilRelease);
    closeControllerHelp();
    return;
  }
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
    const auto key = static_cast<ImGuiKey>(k);
    if (!bindable(key) || !ImGui::IsKeyPressed(key, false)) continue;
    ImGui::SetKeyOwner(key, ImGuiKeyOwner_Any, ImGuiInputFlags_LockUntilRelease);
    const std::string chord = std::string(io.KeySuper ? "Cmd+" : "") + (io.KeyCtrl ? "Ctrl+" : "") + (io.KeyAlt ? "Opt+" : "") +
                              (io.KeyShift ? "Shift+" : "") + ImGui::GetKeyName(key);
    HelpCard c{ui::Icon::Keyboard, "Computer keyboard", keyText(chord), {}, {}, {}, {}, {}, "key"};
    const auto it = std::ranges::find_if(surface::kCommands, [&](const surface::CommandInfo& i) { return keyFor(i) == chord; });
    if (it != surface::kCommands.end()) {
      c.title = std::string(it->label);
      c.text = std::string(it->description);
    } else {
      c.title = "No command";
      c.text = "No command has this key here. Settings > Commands gives keys to commands.";
      c.source = "free";
    }
    addHelpCard(std::move(c));
  }
  // The MIDI inputs (a surface's own port: the surface explains it).
  for (auto& h : midi_->takeInspected()) {
    if (std::ranges::any_of(surfaces_, [&](const auto& sp) { return sp->link->inUse() && sp->link->portName() == h.port; })) continue;
    HelpCard c;
    c.icon = h.port == midi::kScreenKeyboard ? ui::Icon::Keyboard : ui::Icon::Midi;
    c.device = h.device;
    c.control = h.control;
    using K = midi::InputHelp::Kind;
    switch (h.kind) {
      case K::Command: {
        const auto* now = surface::commandInfo(h.heldFirst ? h.heldCommand : h.command);
        const auto* other = surface::commandInfo(h.heldFirst ? h.command : h.heldCommand);
        if (now) {
          c.title = std::string(now->label);
          c.text = std::string(now->description);
          c.keys = keyText(keyFor(*now));
        }
        if (other) c.other = std::format("{} {}: {}", h.heldFirst ? "Without" : "With", h.heldWith, other->label);
        c.source = "learned";
        break;
      }
      case K::Plays: {
        std::string names;
        for (const auto& t : h.tracks) names += (names.empty() ? "" : ", ") + midi_->trackName(t);
        const std::string what = h.note >= 0 ? std::format("Note {}", midi::noteName(h.note)) : std::string("It");
        c.title = names.empty() ? std::string("Plays nothing now") : std::format("Plays {}", names);
        c.text = names.empty() ? std::format("{} reaches no track: none takes it from this input (its key range, channel or input).", what)
                               : std::format("{} goes to {}, as the tracks take this input now (key ranges, layers, transpose).", what, names);
        c.source = "plays";
        break;
      }
      case K::Own:
      case K::Performance:
        c.title = h.title;
        c.text = h.text;
        c.source = h.kind == K::Own ? "the controller's" : "performance switch";
        break;
      case K::Free:
        c.title = h.title;
        c.text = h.text;
        c.source = "free";
        break;
    }
    addHelpCard(std::move(c));
  }
}

void App::drawControllerHelp() {
  if (!helpOpen_ && !ImGui::IsPopupOpen("###ctlhelp")) return;
  if (std::exchange(helpOpenNow_, false)) ImGui::OpenPopup("###ctlhelp");
  constexpr float kWidth = 560.0f;
  ImGui::SetNextWindowSizeConstraints(ImVec2(kWidth, 0), ImVec2(kWidth, FLT_MAX));
  bool open = true;
  if (!ImGui::BeginPopupModal("What does it do?###ctlhelp", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
    closeControllerHelp();
    return;
  }
  if (!open || !helpOpen_) {
    closeControllerHelp();
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  auto* dl = ImGui::GetWindowDrawList();
  const float wrap = kWidth - 2 * ImGui::GetStyle().WindowPadding.x;
  auto colored = [](ImU32 c, const std::string& t) {
    ImGui::PushStyleColor(ImGuiCol_Text, c);
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
  };
  ImGui::Spacing();
  if (helpCards_.empty()) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(wrap, 56));
    ui::drawIcon(dl, ui::Icon::Controller, ImVec2(at.x + wrap * 0.5f, at.y + 26), 40, theme::kBrandElectric);
    colored(theme::kText, "Press a button, pad, key, fader or pedal on any controller, or a key on the computer keyboard.");
    colored(theme::kTextMuted, "It only shows what it does: nothing plays, records or changes while this is open.");
  } else {
    const auto shown = helpShown_ >= 0 && helpShown_ < static_cast<int>(helpCards_.size()) ? static_cast<std::size_t>(helpShown_)
                                                                                           : helpCards_.size() - 1;
    const auto& c = helpCards_[shown];
    // Where: the icon, the controller and the control; where the meaning comes from on the right.
    const float h = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(h, h));
    ui::drawIcon(dl, c.icon, ImVec2(at.x + h * 0.5f, at.y + h * 0.5f), h * 0.8f, theme::kBrandElectric);
    ImGui::SameLine(0, 6);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s  ·", c.device.c_str());
    ImGui::SameLine(0, 6);
    ImGui::TextUnformatted(c.control.c_str());
    if (!c.source.empty()) {
      const float tw = ImGui::CalcTextSize(c.source.c_str()).x;
      ImGui::SameLine(wrap - tw + ImGui::GetStyle().WindowPadding.x);
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(c.source == "free" ? theme::kStateWarning : theme::kTextCaption), "%s", c.source.c_str());
    }
    ImGui::Spacing();
    // What it does (in the open view, when the views differ).
    for (const auto& v : c.views)
      if (v.current) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "In the %s (open now):", v.view.c_str());
    ImGui::SetWindowFontScale(1.25f);
    colored(c.source == "free" ? theme::kTextMuted : theme::kText, c.title);
    ImGui::SetWindowFontScale(1.0f);
    if (!c.text.empty()) colored(theme::kTextMuted, c.text);
    if (!c.other.empty()) {
      ImGui::Spacing();
      colored(theme::kBrandElectric, c.other);
    }
    // It does something else in the other views: each of them below, smaller.
    if (c.views.size() > 1) {
      ImGui::Spacing();
      ImGui::Separator();
      for (const auto& v : c.views) {
        if (v.current) continue;
        ImGui::Spacing();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextCaption), "In the %s:", v.view.c_str());
        ImGui::SameLine(0, 6);
        ImGui::PushTextWrapPos(wrap + ImGui::GetStyle().WindowPadding.x);
        ImGui::TextUnformatted(v.title.c_str());
        ImGui::PopTextWrapPos();
        if (!v.text.empty()) colored(theme::kTextMuted, v.text);
        if (!v.other.empty()) colored(theme::kBrandElectric, v.other);
      }
    }
    if (!c.keys.empty()) {
      ImGui::Spacing();
      const ImVec2 k = ImGui::GetCursorScreenPos();
      ImGui::Dummy(ImVec2(h, h));
      ui::drawIcon(dl, ui::Icon::Keyboard, ImVec2(k.x + h * 0.5f, k.y + h * 0.5f), h * 0.7f, theme::kTextMuted);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("The same on the computer keyboard");
      ImGui::SameLine(0, 6);
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s", c.keys.c_str());
    }
    // Earlier: the presses before, newest first; one clicked shows again.
    if (helpCards_.size() > 1) {
      ImGui::Spacing();
      ImGui::Separator();
      float x = 0;
      for (int i = static_cast<int>(helpCards_.size()) - 1; i >= 0; --i) {
        if (static_cast<std::size_t>(i) == shown) continue;
        const auto& e = helpCards_[static_cast<std::size_t>(i)];
        const std::string label = std::format("{} · {}", e.device, e.control);
        const float w = ImGui::CalcTextSize(label.c_str()).x + 2 * ImGui::GetStyle().FramePadding.x;
        if (x > 0 && x + w > wrap) x = 0;
        else if (x > 0) ImGui::SameLine(0, 6);
        ImGui::PushID(i);
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, ImVec2(ImGui::CalcTextSize(label.c_str()).x, 0)))
          helpShown_ = i;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.title.c_str());
        ImGui::PopID();
        x += w + 6;
      }
    }
  }
  ImGui::Spacing();
  ImGui::EndPopup();
}

}  // namespace tormix::desktop
