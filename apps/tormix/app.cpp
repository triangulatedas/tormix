#include "app.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/text.hpp"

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
#include "app_parts.hpp"
#include "platform_shell.hpp"

namespace tormix::desktop {

namespace {

using namespace std::chrono_literals;

constexpr auto kAutosaveDelay = 1s;

}  // namespace

PageShare App::share() {
  return {.devices = devices_,
          .layouts = layouts_,
          .status = status_,
          .layoutChanged = [this] { markLayoutDirty(); },
          .setParam = [this](MixerSession& s, std::string_view id, ParamValue v) { return setParam(s, id, std::move(v)); }};
}

App::App(std::vector<std::string> backends, BackendOptions options, std::filesystem::path layoutFile,
         std::filesystem::path rigFile, bool midi)
    : devices_(std::move(options)), fixedDevices_(!backends.empty()),
      midi_(std::make_unique<MidiView>(std::move(rigFile), midi)), layoutFile_(std::move(layoutFile)), help_(*midi_),
      reels_(*midi_, devices_, layouts_,
             {.status = [this](std::string text) { status_ = std::move(text); },
              .setParam = [this](MixerSession& s, std::string_view id, ParamValue v) { return setParam(s, id, v); },
              .currentReel = [this] { return recorder_.reelFolder(); },
              .recordedTracks = [this] { return recorder_.recordedMidiTracks(); }}),
      cabling_(share()), calibration_(share(), *midi_),
      rigTransfer_(share(), *midi_, [this] { if (!showPrefs_ || prefsPage_ != Prefs::General) openPrefs(Prefs::General); }),
      surfaces_(midi) {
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
    if (const auto s = midi_->recorderAudio().sound(file)) out = {s->samples.data(), s->frames(), s->channels, static_cast<double>(s->rate)};
    return out;
  };
  recorder_.audio.sound = [this](const std::string& file) { return midi_->recorderAudio().sound(file); };
  recorder_.audio.playLevel = [this](const std::string& track) { return midi_->recorderAudio().playLevel(track); };
  recorder_.audio.masterLevel = [this] { return midi_->recorderAudio().masterLevel(); };
  recorder_.midiSide.mix = [this](const std::string& track) -> std::optional<RecorderView::MidiSide::Mix> {
    const auto m = midi_->trackMix(track);
    if (!m) return std::nullopt;
    return RecorderView::MidiSide::Mix{m->volume, m->pan};
  };
  recorder_.midiSide.setVolume = [this](const std::string& track, int v) { midi_->setTrackVolume(track, v); };
  recorder_.midiSide.setPan = [this](const std::string& track, int v) { midi_->setTrackPan(track, v); };
  recorder_.midiSide.channel = [this](const std::string& track) { return midi_->trackChannel(track); };
  recorder_.midiSide.setKind = [this](const std::string& track, const std::string& kind) { midi_->setTrackKind(track, kind); };
  recorder_.midiSide.openSound = [this](const std::string& track) { midi_->openSoundBrowser(track); };
  recorder_.midiSide.activity = [this](const std::string& track) { return midi_->trackActivity(track); };
  recorder_.midiSide.programName = [this](const std::string& track, int msb, int lsb, int program) {
    return midi_->programName(track, msb, lsb, program);
  };
  recorder_.midiSide.sound = [this](const std::string& track) {
    auto s = midi_->trackSound(track);
    return RecorderView::MidiSide::Sound{std::move(s.instrument), std::move(s.device), std::move(s.deviceName), s.channel,
                                         std::move(s.setup)};
  };
  recorder_.midiSide.selected = [this] { return midi_->selectedTrackId(); };
  recorder_.midiSide.select = [this](const std::string& track) { midi_->selectOnly(track); };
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
    auto* s = devices_.sceneSession();
    if (!s) return std::vector<std::string>{};
    if (s->scenes().empty() && ImGui::GetTime() - askedAt > 3.0) {  // not answered yet: ask now and then
      askedAt = ImGui::GetTime();
      (void)s->requestScenes();  // the list comes as an event; not connected: asked again in 3 s
    }
    return s->scenes();
  };
  midi_->mixerScenes.recall = [this](const std::string& name) {
    if (auto* s = devices_.sceneSession()) recallScene(*s->model(), layouts_.forDevice(s->model()->info.id), name);
  };
  recorder_.links.recordingStarted = [this](const std::filesystem::path& dir) { reels_.store(dir); };
  recorder_.links.saved = [this](const std::filesystem::path& dir) { reels_.saved(dir); };
  recorder_.links.opened = [this](const std::filesystem::path& dir) { reels_.opened(dir); };
  midi_->openSettings = [this](MidiView::SettingsPage p) {
    openPrefs(p == MidiView::SettingsPage::Midi ? Prefs::Midi : Prefs::Audio);
  };
  if (auto loaded = surface::LayoutStore::load(layoutFile_)) {
    layouts_ = std::move(*loaded);
  } else if (const auto aside = platform::keepAside(layoutFile_); !aside.empty()) {
    // Not overwritten by the next save: the user may still want it.
    status_ = std::format("layout not read ({}); kept as {}", loaded.error().message, platform::tildePath(aside));
  } else {
    status_ = "layout ignored: " + loaded.error().message;
  }
  loopbacks_.remember(layouts_.loopbackSends);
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
  (void)recorder_.stopAndSave();  // a take being recorded is kept; midi_ saves its rig in its destructor
}

// ---- Devices -----------------------------------------------------------------------------

void App::syncDevices() {
  const auto dir = midi_->settingsDir();
  if (auto failed = devices_.sync(layouts_.devices, layouts_.focus, dir.empty() ? std::filesystem::path{} : dir / "Devices");
      !failed.empty())
    status_ = std::move(failed);
  layouts_.focus = devices_.focused().backend;
}

void App::applyFocus(std::size_t i) {
  if (!devices_.setFocus(i)) return;
  layouts_.focus = devices_[i].backend;
  sendAux_.clear();
  markLayoutDirty();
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
  if (const auto req = devices_.takeFocusRequest()) applyFocus(*req);
  devices_.update([&](const DeviceModel& m) {
    layouts_.forDevice(m.info.id).ensureDefaults(m);
    // Its audio channels by the device's own names, where the system has none (Linux).
    audio::setCardChannelNames(m.info.audioCard, m.info.audioInputs, m.info.audioOutputs);
  });
  {
    const auto now = std::chrono::steady_clock::now();
    midi_->setReelFolder(recorder_.reelFolder());
    {
      // Which mixer device the audio stream's interface is: asked again when either changes.
      const auto device = midi_->streamDevice();
      std::string ids;
      for (const auto& d : devices_)
        if (const auto& m = d.session->model()) ids += m->info.id + ";";
      if (device != streamMixerFor_.first || ids != streamMixerFor_.second) {
        streamMixerFor_ = {device, ids};
        std::string mixer;
        for (const auto& d : devices_)
          if (const auto& m = d.session->model(); m && audio::isInterface(device, m->info.name, m->info.serial)) mixer = m->info.id;
        midi_->setStreamMixer(std::move(mixer));
      }
      outputPeaks_ = midi_->takeOutputPeaks();
    }
    if (recorder_.started()) {  // before, the reel's tracks aren't there, and their sends would go off
      midi_->setLoopbacks(loopbacks_.connect(recorder_.surfaceTracks(), midi_->instrumentsPair(), devices_,
                                             [this](MixerSession& s, std::string_view id, ParamValue v) { return setParam(s, id, v); }));
      if (loopbacks_.sent() != layouts_.loopbackSends) {
        layouts_.loopbackSends = loopbacks_.sent();
        markLayoutDirty();
      }
    }
    if (lastFrame_ != std::chrono::steady_clock::time_point{}) recorder_.update(std::chrono::duration<double>(now - lastFrame_).count());
    lastFrame_ = now;
  }
  {
    std::vector<RecorderView::MidiTrackRef> refs;
    for (const auto& t : midi_->trackSummaries()) refs.push_back({t.id, t.name, t.output, t.color, t.kind, t.instrument, t.sound});
    recorder_.setMidiTracks(refs);
  }
  midi_->setScreen(recorderView() ? std::optional(recorderScreen()) : midiView() ? std::nullopt : std::optional(mixerScreen()));
  midi_->update();
  // A rig to import from the command line: once the MIDI ports are known, to match them.
  rigTransfer_.update();
  midi_->setAudioTarget(devices_.audioTarget());
  // Who has the devices: a running DAW takes the controller and the MIDI routing (unless
  // the user switched that off, or took over).
  dawWatch_.poll();
  if (dawWatch_.running().empty()) dawOverride_.clear();
  const auto& cs = layouts_.controller;
  surfaces_.sync(cs, dawHolds());
  if (const bool pause = cs.pauseMidiForDaw && dawHolds(); pause != midiPaused_) {
    midiPaused_ = pause;
    midi_->setPaused(pause);
    status_ = pause ? std::format("{} is running: MIDI routing paused", dawWatch_.running()) : "MIDI routing resumed";
  }
  // The system's notification when Tormix lets go for a DAW and when the DAW quits: the
  // toolbar badge alone is easy to miss, and the window may be closed (tray). Not when the
  // user took over: they did that themselves.
  if (const bool paused = pausedForDaw(); paused != dawNotified_) {
    if (paused) {
      const bool anyOn = std::ranges::any_of(cs.surfaces, &surface::SurfaceSettings::enabled);
      std::string what = anyOn && cs.releaseForDaw ? "the controller" : "";
      if (cs.pauseMidiForDaw) what += std::string(what.empty() ? "" : " and ") + "the MIDI routing (with the instruments' audio)";
      dawNotifiedName_ = dawWatch_.running();
      notify(std::format("Paused for {}", dawNotifiedName_),
             std::format("{} is running, so Tormix let go of {}. It takes over again when {} quits.", dawNotifiedName_, what,
                         dawNotifiedName_),
             "daw");
    } else if (dawWatch_.running().empty()) {
      notify("Tormix took over again", std::format("{} quit: Tormix has the devices again.", dawNotifiedName_), "daw");
    }
    dawNotified_ = paused;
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
  calibration_.step();
  if (layoutDirty_ && std::chrono::steady_clock::now() - layoutChanged_ > kAutosaveDelay) saveLayout();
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

bool App::setParam(MixerSession& s, std::string_view id, ParamValue value) {
  if (calibration_.busyWithScenes(s)) return false;
  // The device's mixer switched off takes no mix change (it would show here, not on the device),
  // from a strip or a controller alike.
  if (id.starts_with("mix.") && mixerBypassed(s)) {
    status_ = kMixerOffWhy;
    return false;
  }
  if (auto r = s.set(id, value); !r) {
    status_ = std::format("{} not set: {}", id, r.error().message);
    return false;
  }
  return true;
}

void App::draw() {
  if (help_.isOpen()) help_.readInputs(layouts_.shortcuts, [&](const std::string& port) { return surfaces_.usesPort(port); });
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
    toolbarBand_.trailingInset = windowButtons_ ? 3.0f * windowButtonWidth() : 0.0f;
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
        if (!model->mixes.empty() && std::ranges::none_of(model->mixes, [&](const Mix& x) { return x.id == layout->mix; })) {
          layout->mix = model->mixes.front().id;  // a mixer without "main" (Scarlett): its first mix
          markLayoutDirty();
        }
        if (!model->mixes.empty() && model->caps.routing) drawPageSwitch(tb, *model, *layout);
        if (pageOf(*model, *layout) == surface::DevicePage::Mixer) drawToolbar(tb, *model, *layout);  // strip options
      }
      drawRightGroup(tb, model ? &*model : nullptr);
    }
    tb.finish();
    drawWindowButtons();
  }
  if (recorderView()) {
    recorder_.drawBody(ImGui::GetContentRegionAvail().y - statusH);
  } else if (midiView()) {
    midi_->drawBody(ImGui::GetContentRegionAvail().y - statusH);
  } else if (model && pageOf(*model, *layout) == surface::DevicePage::Routing) {
    drawRouterView(*model, ImGui::GetContentRegionAvail().y - statusH);
  } else if (model) {
    drawStrips(*model, *layout, ImGui::GetContentRegionAvail().y - statusH);
  } else {
    const auto& d = devices_.focused();
    const auto* desc = backends::findBackend(d.backend);
    ImGui::TextUnformatted(std::format("{}: {}", DeviceSet::nameOf(d), d.wasConnected ? "not found, looking for it..."
                                                                               : "connecting...").c_str());
    if (desc) ImGui::TextDisabled("%s", desc->displayName.c_str());
    if (!session().log().empty()) ImGui::TextDisabled("%s", session().log().back().text.c_str());
    ImGui::TextDisabled("Other devices are in the switcher above; the MIDI view works without any.");
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - statusH - ImGui::GetStyle().WindowPadding.y);
  }
  drawStatusBar();
  ImGui::End();

  handleShortcuts(model ? &*model : nullptr, layout);
  takeTransferFiles();
  if (showPrefs_) drawPrefsWindow();
  // What waits for a key or a MIDI message ends with its page: it would keep the shortcuts off.
  if (!showPrefs_ || prefsPage_ != Prefs::Shortcuts) stopBinding();
  if (!showPrefs_ || prefsPage_ != Prefs::Midi) midi_->stopNaming();
  help_.draw();
  reels_.draw();
  drawQuitQuestion();
  // ⌘, opens Settings, as everywhere on macOS.
  if (cmdHeld() && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) openPrefs(prefsPage_);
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
  // What lies in front of the toolbar, for titleBarAt: the floating windows drawn this frame,
  // and whether a popup is open. (Not the mouse's hover: on Windows the pointer leaves the
  // client area while it is over the title bar, so hover would flicker on and off.)
  popupOpen_ = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
  inFront_.clear();
  for (const ImGuiWindow* w : GImGui->Windows)
    if (w->Active && !w->Hidden && w != mainWindow_ && w->RootWindow != mainWindow_)
      inFront_.emplace_back(w->Pos.x, w->Pos.y, w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
}

bool App::mayQuit() {
  if (!midi_->updatingFirmware()) return true;
  askQuit_ = true;
  return false;
}

void App::drawQuitQuestion() {
  if (std::exchange(askQuit_, false)) ImGui::OpenPopup("Quit during the update?");
  if (!ImGui::BeginPopupModal("Quit during the update?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  if (midi_->updatingFirmware()) {
    ImGui::TextUnformatted("A device is getting new firmware. Quitting now leaves it with only part of it.");
    ImGui::TextUnformatted("It may not start normally until the update is sent again from the start.");
  } else {
    ImGui::TextUnformatted("The firmware is no longer being sent: Tormix can quit.");
  }
  ImGui::Spacing();
  if (ImGui::Button("Don't quit", ImVec2(160, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
  ImGui::SameLine();
  if (ImGui::Button(midi_->updatingFirmware() ? "Quit anyway" : "Quit", ImVec2(160, 0))) {
    quitAnyway_ = true;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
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
  // (Judging by the last frame's hover let a quick click on a control start a window
  // drag, and the app then missed the button's release.)
  if (!mainWindow_ || popupOpen_ || y >= toolbarBand_.bottom || toolbarBand_.onControl(x, y)) return false;
  return std::ranges::none_of(inFront_, [&](const ImVec4& r) { return x >= r.x && x < r.z && y >= r.y && y < r.w; });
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

void App::showSymbols() { midi_->showSymbols(); }
void App::browseSound() { midi_->browseSelected(); }

}  // namespace tormix::desktop
