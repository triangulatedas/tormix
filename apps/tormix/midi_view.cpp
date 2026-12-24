#include "midi_view.hpp"

#include <algorithm>
#include <ranges>
#include <cmath>
#include <format>
#include <fstream>
#include <set>
#include <utility>
#include <vector>

#include <imgui.h>

#include "midi_view_ui.hpp"
#include "tormix/audio/computer_sound.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/profiles.hpp"
#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/router.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"

namespace tormix::desktop {

namespace {

using namespace std::chrono_literals;
namespace midi = tormix::midi;

constexpr auto kAutosaveDelay = 1s;
constexpr auto kSaveRetry = 10s;  // a rig that couldn't be saved
constexpr double kLightTime = 0.15;  // seconds a light stays on after a message

// Unique across the performances too: a reel finds its tracks by id, whichever performance
// is loaded (another performance's "t1" is another track). And not one on the tape: a deleted
// track's recordings are still there under its id.
std::string newId(const midi::Rig& rig, midi::Deck& deck) {
  std::set<std::string> onTape;
  deck.edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    for (const auto& t : tape.tracks()) onTape.insert(t.id);
  });
  for (int n = 1;; ++n) {
    auto id = std::format("t{}", n);
    if (rig.track(id) || onTape.contains(id)) continue;
    if (std::ranges::any_of(rig.performances, [&](const midi::Performance& p) { return std::ranges::contains(p.tracks, id, &midi::Track::id); }))
      continue;
    return id;
  }
}

bool sceneMode(const midi::Track& t, const midi::InstrumentProfile* p) { return p && p->scenes.count > 0 && t.scene >= 0; }

}  // namespace

using namespace midiui;

MidiView::MidiView(std::filesystem::path rigFile, bool midi)
    : soft_(rigFile.empty() ? std::filesystem::path{} : rigFile.parent_path(), midi), rigFile_(std::move(rigFile)) {
  engine_.setEnabled(midi);
  deck_->edit([this](midi::Tape& tape, double, std::vector<midi::TapeOut>&) { tape.setAudio(&recAudio_); });
  loadControllerProfiles();
  soft_.openAudioSettings = [this] {
    if (openSettings) openSettings(SettingsPage::Audio);
  };
  loadUiPrefs();
  sysex_.onImport = [this](midi::InstrumentProfile p, const std::string& port) { return importInstrument(std::move(p), port); };
  sysex_.profileById = [this](std::string_view id) { return rig_.profile(id); };
  if (rigFile_.empty() || !std::filesystem::exists(rigFile_)) return;
  if (auto r = midi::loadRig(rigFile_)) {
    loaded_ = std::move(*r);
  } else {
    // Keep the file the user may still want (it's not overwritten by the next save), and the
    // slot sounds it refers to (they aren't tidied away this session).
    rigLoadFailed_ = true;
    const auto aside = platform::keepAside(rigFile_);
    rigWarning_ = aside.empty() ? std::format("rig not read ({}); it will be overwritten when saved", r.error())
                                : std::format("rig not read ({}); kept as {}", r.error(), platform::tildePath(aside));
  }
}

MidiView::~MidiView() {
  feedback_.off();  // the controllers' lights and screens Tormix set
  save();  // also each software instrument's sound
  soft_.detach(engine_);
}

void MidiView::update() {
  // Edits made since the last frame outside drawing (the X-Touch, a controller's encoder, the
  // SAVE button, a page that isn't shown) reach the engine now, before anything replaces rig_.
  if (started_) commit();
  // An on-screen key held when the keyboard stopped being drawn (hidden, another page) or
  // the mouse button came up elsewhere: nothing else would release it.
  if (screenNote_ >= 0 && (keyboardFrame_ + 1 < ImGui::GetFrameCount() || !ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
    engine_.playFromScreen(midi::Message::noteOff(1, screenNote_, 0));
    screenNote_ = -1;
  }
  // A sound turn waiting for the INTEGRA's answer: on it, or after 0.4 s without one.
  if (heldTurn_) {
    const int part = heldTurn_->part;
    // All 16 asked (which one is on the channel wasn't known): they answer in order, part 16 last.
    const bool answered = integra_.partReadAt(part > 0 ? part : 16) >= heldTurn_->askedAt;
    if (answered || ImGui::GetTime() - heldTurn_->askedAt > (part > 0 ? 0.4 : 1.0)) finishHeldTurn();
  }
  std::vector<std::string> log;
  const bool refsChanged = engine_.poll(log);
  if (!log.empty()) status_ = "MIDI " + log.back();
  const auto frameSysex = engine_.takeSysex();
  {
    // The SysEx utility lists what devices send, not the answers to Tormix's own background
    // questions (the INTEGRA-7's expansions, Studio Set names and parts).
    std::vector<midi::Engine::Received> forTool;
    for (const auto& r : frameSysex)
      if (!integra_.isOwnReply(r)) forTool.push_back(r);
    sysex_.capture(forTool, showSysex_);
  }
  sysex_.pump(engine_);
  if (!started_) {
    // The ports are open now: apply the saved rig (this sends each track's program and
    // volume), or start one with All MIDI In = every keyboard-like input.
    started_ = true;
    midi::Rig rig;
    if (loaded_) rig = std::move(*loaded_);
    rig.profiles = loadInstruments();
    if (!rig.group(midi::kAllInputs)) rig.groups.insert(rig.groups.begin(), midi::defaultAllGroup(engine_.inputs()));
    engine_.setRig(std::move(rig));
    rig_ = engine_.rig();
    loaded_.reset();
    if (status_.empty() || status_.starts_with("MIDI "))
      status_ = std::format("MIDI: {} inputs, {} outputs, {} track{}", engine_.inputs().size(), engine_.outputs().size(),
                            rig_.tracks.size(), rig_.tracks.size() == 1 ? "" : "s");
  } else if (refsChanged) {
    rig_ = engine_.rig();
  }
  if (started_) {
    // The recorder's audio first: whether the stream is wanted for it, and where it plays.
    deck_->setClockOutputs(rig_.clockOutputs);
    updateControlInputs();
    takeSoundKnob();
    const auto streamDevice = soft_.streamDevice();
    recAudio_.update(*deck_, reelFolder_,
                     {streamDevice, soft_.streamInputs(), instrumentsPair(), loopbacks_,
                      !streamDevice.empty() && audio::computer::device() == streamDevice, streamMixer_});
    soft_.setRecorder(&recAudio_.tape(), recAudio_.wanted());
    soft_.update(rig_, engine_, audioTarget_, paused_);
    // A preset Tormix chose itself (the plug-in's first): remember which, so its name shows.
    for (auto& si : rig_.instruments)
      if (si.preset.empty())
        if (const auto p = soft_.loadedPreset(si.id); !p.empty()) {
          si.preset = p.string();
          changed();
        }
    if (soft_.takeStatesChanged()) {  // an editor closed or a preset loaded: save their sounds
      dirty_ = true;
      slotSound_.clear();  // a snapshot loaded before may no longer be what plays
    }
    if (!soft_.status().empty() && soft_.status() != lastSoftStatus_) status_ = lastSoftStatus_ = soft_.status();
  }
  if (started_) {
    feedback_.updateLights(rig_.triggers, [this](std::string_view c) { return commandIsOn ? commandIsOn(c) : midiCommandOn(c); });
    feedback_.updateScreens(paused_, [this] { return nowPlaying(); });
  }
  if (auto line = integra_.update(rig_, frameSysex)) status_ = std::move(*line);
  learnKeys();
  // Program changes from the performance switch (a pedal): recall right away.
  for (int n : engine_.takePerformanceRequests())
    if (n >= 0 && n < static_cast<int>(rig_.performances.size())) {
      recallPerformance(static_cast<std::size_t>(n));
      commit();
    }
  if (dirty_ && std::chrono::steady_clock::now() - changedAt_ > kAutosaveDelay) save();
}

// Controllers with a profile: their buttons and endless encoders don't play. Pads, knobs,
// faders and touch strips do (the MPC's strip sends its CC 33 + 34; its touch note doesn't).
// Only when the inputs or the profiles change (it takes the engine's lock).
void MidiView::updateControlInputs() {
  std::vector<midi::PortRef> inputs;
  for (const auto& in : engine_.inputs()) inputs.push_back(in.ref);
  if (inputs != controlInputs_ || controllersVersion_ != controlsVersion_) {
    controlInputs_ = std::move(inputs);
    controlsVersion_ = controllersVersion_;
    using CK = midi::ControllerControl::Kind;
    std::vector<midi::MidiTrigger> controls;
    for (const auto& in : controlInputs_)
      for (const auto& p : controllers_) {
        if (!std::ranges::contains(p.ports, in.name)) continue;
        for (const auto& c : p.controls)
          if (c.kind == CK::Button || c.kind == CK::Encoder) controls.push_back({{}, in, c.message, c.channel, c.number, {}});
      }
    engine_.setControls(std::move(controls));
    std::vector<midi::PadBankInput> padBanks;
    for (const auto& in : controlInputs_)
      if (const auto* prof = midi::controllerFor(controllers_, in.name))
        if (auto pb = midi::padBankInput(*prof, in)) padBanks.push_back(std::move(*pb));
    engine_.setPadBanks(std::move(padBanks));
  }
}

// A controller's sound knob (the MPC's jog wheel): browse the selected track's sounds;
// its push loads the one turned to.
void MidiView::takeSoundKnob() {
  for (const auto& [from, m] : engine_.takeControls()) {
    const auto* prof = midi::controllerFor(controllers_, from.name);
    if (!prof || prof->soundTurn.empty()) continue;
    const auto named = [&](const std::string& name, midi::MidiTrigger::Kind kind) {
      const auto c = std::ranges::find(prof->controls, name, &midi::ControllerControl::name);
      return c != prof->controls.end() && c->message == kind && c->channel == m.channel() && c->number == m.data1();
    };
    if (m.type() == midi::Type::ControlChange && named(prof->soundTurn, midi::MidiTrigger::Kind::Control)) {
      const int v = m.value();
      if (v != 0 && v != 64) browseSelectedSound(v < 64 ? v : v - 128);
    } else if (m.isNoteOn() && !prof->soundPush.empty() && named(prof->soundPush, midi::MidiTrigger::Kind::Note)) {
      loadSelectedSound();
    }
  }
}

void MidiView::learnKeys() {
  const auto notes = engine_.takeNoteOns();  // always drained, so only keys played while learning count
  if (learn_.track.empty()) return;
  auto it = std::ranges::find(rig_.tracks, learn_.track, &midi::Track::id);
  if (it == rig_.tracks.end()) {
    learn_ = {};
    return;
  }
  for (const auto& n : notes) {
    if (!rig_.sourceContains(it->in, n.from) || (it->inChannel > 0 && it->inChannel != n.msg.channel())) continue;
    if (learn_.first < 0) {
      learn_.first = n.msg.note();
      continue;
    }
    it->lowNote = std::min(learn_.first, static_cast<int>(n.msg.note()));
    it->highNote = std::max(learn_.first, static_cast<int>(n.msg.note()));
    learn_ = {};
    changed();
    commit();
    return;
  }
}

// View preferences (text size of the settings panel), next to the rig file.
std::filesystem::path MidiView::uiPrefsFile() const {
  return rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path() / "midi_view.txt";
}

void MidiView::loadUiPrefs() {
  std::ifstream in(uiPrefsFile());
  std::string key;
  float v = 0;
  while (in >> key >> v)
    if (key == "settingsTextScale") settingsScale_ = std::clamp(v, 0.6f, 1.4f);
    else if (key == "instLoadOnPush") instLoadOnPush_ = v != 0.0f;
    else if (key == "showRack") showRack_ = v != 0.0f;
    else if (key == "showKeyboard") showKeyboard_ = v != 0.0f;
    else if (key == "showTrackPanel") showInspector_ = v != 0.0f;
}

void MidiView::saveUiPrefs() {
  const auto f = uiPrefsFile();
  if (f.empty()) return;
  const auto text = std::format("settingsTextScale {}\ninstLoadOnPush {}\nshowRack {}\nshowKeyboard {}\nshowTrackPanel {}\n", settingsScale_,
                                instLoadOnPush_ ? 1 : 0, showRack_ ? 1 : 0, showKeyboard_ ? 1 : 0, showInspector_ ? 1 : 0);
  (void)platform::writeFileAtomic(f, text);  // only view preferences: nothing to tell when it fails
}

midi::RigTransfer MidiView::exportRig() const {
  return midi::makeRigTransfer(rig_, settingsDir(), engine_.inputs(), engine_.outputs());
}

std::expected<void, std::string> MidiView::importRig(midi::Rig rig, const std::map<std::string, std::string>& files) {
  if (rigFile_.empty()) return std::unexpected("there is no settings folder to put the rig in");
  // The rig as it was, its sounds as they are now with it, in case the import wasn't wanted: a file
  // to import again.
  if (soft_.saveStates(rig_)) engine_.setRig(rig_);  // where their sounds are now
  const auto before = exportRig();
  if (std::filesystem::exists(rigFile_))
    if (auto w = platform::writeFileAtomic(rigFile_.parent_path() / "rig before import.json", midi::rigTransferJson(before)); !w)
      return std::unexpected(std::format("the rig as it was could not be kept: {}", w.error()));
  // The loaded instruments go first: save() would write their sounds over the imported ones of the
  // same id, and they would play on with the old sound.
  soft_.unloadAll();
  if (auto w = midi::writeRigFiles(files, settingsDir()); !w) {
    (void)midi::writeRigFiles(before.files, settingsDir());  // the old rig stays: its sounds back, as far as that goes
    return std::unexpected(w.error());
  }
  rig.audio = rig_.audio;  // this computer's audio device and latency, not the other's
  rig.profiles = loadInstruments();
  if (!rig.group(midi::kAllInputs)) rig.groups.insert(rig.groups.begin(), midi::defaultAllGroup(engine_.inputs()));
  engine_.setRig(std::move(rig));
  rig_ = engine_.rig();
  rigLoadFailed_ = false;
  save();
  return {};
}

void MidiView::save() {
  dirty_ = false;
  if (rigFile_.empty()) return;
  if (soft_.saveStates(rig_)) engine_.setRig(rig_);  // where their sounds are now
  if (auto r = midi::saveRig(rig_, rigFile_); !r) {
    // The file still names the old snapshots: they stay, and it is tried again.
    status_ = r.error();
    dirty_ = true;
    changedAt_ = std::chrono::steady_clock::now() + kSaveRetry;
    return;
  }
  ++rigSaves_;
  // Slot snapshots no track and no performance uses any more (reels keep their own copies).
  // Not after a rig that couldn't be read: they may belong to it.
  if (rigLoadFailed_) return;
  const auto used = rig_.slotStates();
  std::error_code ec;
  const auto folder = settingsDir() / midi::kSlotStateFolder;
  std::vector<std::filesystem::path> unused;
  for (auto it = std::filesystem::directory_iterator(folder, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
    if (it->path().extension() == ".vstpreset" &&
        !used.contains(std::format("{}/{}", midi::kSlotStateFolder, it->path().filename().string())))
      unused.push_back(it->path());
  for (const auto& f : unused) std::filesystem::remove(f, ec);
}

void MidiView::commit() {
  if (!std::exchange(changed_, false)) return;
  engine_.setRig(rig_);
  rig_ = engine_.rig();  // with ports resolved
  forgetGoneTracks();
  integra_.readPartsAfterEdit();  // a patch or Studio Set change alters the INTEGRA-7's parts
  dirty_ = true;
  changedAt_ = std::chrono::steady_clock::now();
}

// What the view keeps per track goes with the track: a new track that gets its id
// (newId reuses the lowest free one) starts clean.
void MidiView::forgetGoneTracks() {
  const auto gone = [&](const std::string& id) { return !rig_.track(id); };
  std::erase_if(instPending_, [&](const auto& kv) { return gone(kv.first); });
  std::erase_if(slotSound_, [&](const auto& kv) { return gone(kv.first); });
  std::erase_if(sceneMode_, gone);
  std::erase_if(splitMode_, gone);
  std::erase_if(lights_, [&](const auto& kv) { return kv.first.starts_with("track:") && gone(kv.first.substr(6)); });
}

bool MidiView::lit(const std::string& key, std::uint32_t counter) {
  auto& l = lights_[key];
  const double now = ImGui::GetTime();
  if (counter != l.count) {
    l.count = counter;
    l.changedAt = now;
  }
  return now - l.changedAt < kLightTime;
}

void MidiView::panic() {
  engine_.panic();
  soft_.panic();
  std::set<midi::Sink> outs;
  for (const auto& t : rig_.tracks)
    if (!t.out.none()) outs.insert(t.out);
  status_ = std::format("Panic: all notes and sound off on {} output{}", outs.size(), outs.size() == 1 ? "" : "s");
}

void MidiView::addTrack() {
  midi::Track t;
  t.id = newId(rig_, *deck_);
  t.name = std::format("Track {}", rig_.tracks.size() + 1);
  t.color = std::format("#{:06X}", kPalette[(rig_.tracks.size() * 5 + 7) % kPalette.size()]);
  t.volume = t.pan = -1;  // don't touch the module's levels until asked
  for (const auto& o : engine_.outputs())
    if (!midi::isControlSurfacePort(o.ref.name)) {
      t.out.port = o.ref;
      break;
    }
  if (const auto valid = rig_.instrumentsFor(t.out.port); !valid.empty()) t.profile = valid.front()->id;
  t.outChannel = rig_.channelFor(t.out.port);  // the channel the device listens on, when known
  const std::string id = t.id;
  rig_.tracks.push_back(std::move(t));
  selectTrack(id, false);
  changed();
}

void MidiView::applyPendingOp() {
  if (pendingOp_ != Op::None && pendingIndex_ < rig_.tracks.size()) {
    auto& tracks = rig_.tracks;
    const auto i = pendingIndex_;
    switch (pendingOp_) {
      case Op::Duplicate: {
        auto copy = tracks[i];
        copy.id = newId(rig_, *deck_);
        copy.name += " copy";
        rig_.selected = {copy.id};
        selected_ = copy.id;
        tracks.insert(tracks.begin() + static_cast<std::ptrdiff_t>(i) + 1, std::move(copy));
        break;
      }
      case Op::Delete: tracks.erase(tracks.begin() + static_cast<std::ptrdiff_t>(i)); break;
      case Op::MoveLeft:
        if (i > 0) std::swap(tracks[i], tracks[i - 1]);
        break;
      case Op::MoveRight:
        if (i + 1 < tracks.size()) std::swap(tracks[i], tracks[i + 1]);
        break;
      case Op::None: break;
    }
    changed();
  }
  pendingOp_ = Op::None;
}

void MidiView::selectTrack(const std::string& id, bool additive) {
  auto& sel = rig_.selected;
  const auto before = sel;
  if (!additive) {
    sel = {id};
    selected_ = id;
  } else if (auto it = std::ranges::find(sel, id); it != sel.end() && sel.size() > 1) {
    sel.erase(it);
    if (selected_ == id) selected_ = sel.back();
  } else if (it == sel.end()) {
    sel.push_back(id);
    selected_ = id;
  }
  if (sel != before) changed();
}

void MidiView::recallPerformance(std::size_t index) {
  pendingRecall_ = -1;  // a switch made meanwhile (the pedal) answers the question: the dialog closes
  if (index >= rig_.performances.size()) return;
  rig_.recall(index);
  instPending_.clear();
  if (const auto& scene = rig_.performances[index].scene; !scene.empty() && mixerScenes.recall) mixerScenes.recall(scene);
  learn_ = {};
  selected_ = rig_.selected.empty() ? std::string{} : rig_.selected.front();
  status_ = std::format("Performance {}: {}", index + 1, rig_.performances[index].name);
  changed();
}

bool MidiView::recallByName(const std::string& name) {
  const auto it = std::ranges::find(rig_.performances, name, &midi::Performance::name);
  if (it == rig_.performances.end()) return false;
  const auto index = static_cast<std::size_t>(it - rig_.performances.begin());
  // The current one stays as it is, changes and all: the reel's "Recorded with" check lists
  // what differs and offers "As recorded" (asking about unsaved changes here only confused).
  if (static_cast<int>(index) != rig_.currentPerformance) requestRecall(index);
  return true;
}

void MidiView::applyTracks(std::vector<midi::Track> tracks) {
  rig_.tracks = std::move(tracks);
  if (!selectedTrack())
    selected_ = rig_.tracks.empty() ? std::string{} : rig_.tracks.front().id;
  instPending_.clear();
  slotSound_.clear();
  integra_.readPartsIn(1.0);
  changed();
  commit();
}

void MidiView::addTracks(std::vector<midi::Track> tracks) {
  if (tracks.empty()) return;
  for (auto& t : tracks) {
    if (rig_.track(t.id)) continue;
    if (t.color.empty()) t.color = std::format("#{:06X}", kPalette[(rig_.tracks.size() * 5 + 7) % kPalette.size()]);
    rig_.tracks.push_back(std::move(t));
  }
  changed();
  commit();
}

std::expected<void, std::string> MidiView::loadInstrumentSound(const std::string& id, const std::filesystem::path& file) {
  auto r = soft_.loadSound(id, file);
  if (r) {
    slotSound_.clear();
    dirty_ = true;  // its sound is saved with the rig
    changedAt_ = std::chrono::steady_clock::now();
  }
  return r;
}

void MidiView::requestRecall(std::size_t index) {
  if (index >= rig_.performances.size()) return;
  // Unsaved changes ask first, also when it is the current one again (that would undo them).
  if (rig_.performanceModified()) pendingRecall_ = static_cast<int>(index);
  else recallPerformance(index);
}

std::vector<int> MidiView::soundSteps(const midi::Track& t) const {
  std::vector<int> steps;
  const auto* p = rig_.profile(t.profile);
  if (sceneMode(t, p)) {
    for (int i = 0; i < p->scenes.count; ++i) steps.push_back(i);
  } else if (p && !p->patches.empty()) {
    for (std::size_t i = 0; i < p->patches.size(); ++i)
      if (!integra_.patchUnavailable(p, p->patches[i])) steps.push_back(static_cast<int>(i));
  } else if (!p || p->programChange) {
    for (int i = 0; i < 128; ++i) steps.push_back(i);  // generic: program numbers
  }
  return steps;
}

int MidiView::soundPosition(const midi::Track& t, const std::vector<int>& steps) const {
  const auto* p = rig_.profile(t.profile);
  for (std::size_t i = 0; i < steps.size(); ++i) {
    const int s = steps[i];
    if (sceneMode(t, p) ? s == t.scene
        : p && !p->patches.empty()
            ? (p->patches[static_cast<std::size_t>(s)].program == t.program &&
               p->patches[static_cast<std::size_t>(s)].bankMsb == t.bankMsb && p->patches[static_cast<std::size_t>(s)].bankLsb == t.bankLsb)
            : s == t.program)
      return static_cast<int>(i);
  }
  return -1;
}

std::string MidiView::sceneName(const midi::InstrumentProfile& p, int index) const {
  const auto i = static_cast<std::size_t>(index);
  if (i < p.scenes.names.size() && !p.scenes.names[i].empty()) return p.scenes.names[i];  // imported
  if (const auto& read = integra_.studioSets(); p.id == midi::kProfileIntegra7 && i < read.size() && !read[i].empty())
    return read[i];  // read from the INTEGRA-7
  return std::format("{} {}", p.scenes.name, index + 1);
}

const midi::Track* MidiView::selectedTrack() const { return rig_.track(selected_); }

bool MidiView::soundSlotStored(int slot) const {
  const auto* t = selectedTrack();
  return t && slot >= 0 && slot < static_cast<int>(t->slots.size()) && t->slots[static_cast<std::size_t>(slot)].stored;
}

bool MidiView::soundSlotPlaying(int slot) const {
  if (!soundSlotStored(slot)) return false;
  const auto* t = selectedTrack();
  const auto& s = t->slots[static_cast<std::size_t>(slot)];
  if (s.state.empty()) return t->plays(s);
  const auto it = slotSound_.find(t->id);  // a snapshot: the one loaded last, until the sound changes
  return it != slotSound_.end() && it->second == s.state;
}

std::string MidiView::storeSoundSlot(int slot) {
  auto* t = selectedTrack();
  if (slot < 0 || slot >= 8) return {};
  if (!t) return std::format("Slot {}: select a track first", slot + 1);
  auto& s = t->slots[static_cast<std::size_t>(slot)];
  std::string status;
  if (!t->out.isPort()) {
    // A software instrument: a snapshot of its whole sound, a file of its own (a new name each
    // time: a performance may still use the old one; unused ones go when the rig is saved).
    const auto playing = slotSound_.find(t->id);
    if (s.stored && !s.state.empty() && playing != slotSound_.end() && playing->second == s.state) {
      s = {};
      slotSound_.erase(t->id);
      status = std::format("Slot {}: cleared on {}", slot + 1, t->name);
    } else {
      if (settingsDir().empty()) return "No rig folder to keep the sound in";
      const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
      const std::string rel = std::format("{}/{}-{}-{}.vstpreset", midi::kSlotStateFolder, t->id, slot + 1, stamp);
      if (auto r = soft_.saveSound(t->out.instrument, settingsDir() / rel); !r)
        return std::format("Slot {}: {}'s sound not saved: {}", slot + 1, t->name, r.error());
      s = {.stored = true, .state = rel};
      slotSound_[t->id] = rel;
      status = std::format("Slot {}: {}'s sound stored", slot + 1, t->name);
    }
  } else {
    const auto now = t->sound();
    if (s.stored && s == now) {  // stored again unchanged: clear it
      s = {};
      status = std::format("Slot {}: cleared on {}", slot + 1, t->name);
    } else if (!now.stored) {
      return std::format("Slot {}: {} has no sound chosen to store", slot + 1, t->name);
    } else {
      s = now;
      status = std::format("Slot {}: {}'s sound stored ({})", slot + 1, t->name, selectedSound().second);
    }
  }
  changed();
  commit();
  return status;
}

std::string MidiView::recallSoundSlot(int slot) {
  auto* t = selectedTrack();
  if (slot < 0 || slot >= 8) return {};
  if (!t) return std::format("Slot {}: select a track first", slot + 1);
  const auto s = t->slots[static_cast<std::size_t>(slot)];
  if (!s.stored) return std::format("Slot {}: empty on {} (Save, then the slot, stores its sound)", slot + 1, t->name);
  if (!s.state.empty()) {
    if (t->out.isPort()) return std::format("Slot {}: holds a software instrument's sound; {} plays hardware now", slot + 1, t->name);
    if (auto r = soft_.loadSound(t->out.instrument, settingsDir() / s.state); !r)
      return std::format("Slot {}: {}", slot + 1, r.error());
    slotSound_[t->id] = s.state;
    dirty_ = true;  // its sound is saved with the rig
    changedAt_ = std::chrono::steady_clock::now();
    return std::format("Slot {}: {}'s sound", slot + 1, t->name);
  }
  t->bankMsb = s.bankMsb;
  t->bankLsb = s.bankLsb;
  t->program = s.program;
  if (t->scene != s.scene) integra_.readPartsIn(1.0);  // a Studio Set: read its parts again
  t->scene = s.scene;
  instPending_.erase(t->id);
  const std::string name = t->name;  // commit() replaces the rig, `t` with it
  changed();
  commit();
  return std::format("Slot {}: {} plays {}", slot + 1, name, selectedSound().second);
}

std::string MidiView::programName(const std::string& track, int bankMsb, int bankLsb, int program) const {
  const auto it = std::ranges::find(rig_.tracks, track, &midi::Track::id);
  if (it != rig_.tracks.end())
    if (const auto* p = rig_.profile(it->profile)) {
      // The patch with that bank and program; a bank not sent matches any.
      for (const auto& patch : p->patches)
        if (patch.program == program && (bankMsb < 0 || patch.bankMsb == bankMsb) && (bankLsb < 0 || patch.bankLsb == bankLsb))
          return patch.name;
    }
  return std::format("Prog {}", program + 1);
}

std::string MidiView::soundName(const midi::Track& t, int step) const {
  const auto* p = rig_.profile(t.profile);
  if (sceneMode(t, p)) return sceneName(*p, step);
  if (p && !p->patches.empty()) return p->patches[static_cast<std::size_t>(step)].name;
  return std::format("Prog {}", step + 1);
}

void MidiView::setSound(midi::Track& t, int step) {
  const auto* p = rig_.profile(t.profile);
  if (sceneMode(t, p)) {
    t.scene = step;
    integra_.readPartsIn(1.0);
  } else if (p && !p->patches.empty()) {
    const auto& patch = p->patches[static_cast<std::size_t>(step)];
    t.program = patch.program;
    t.bankMsb = patch.bankMsb;
    t.bankLsb = patch.bankLsb;
  } else {
    t.program = step;
  }
  changed();
}

std::vector<std::string> MidiView::performanceNames() const {
  std::vector<std::string> out;
  for (const auto& p : rig_.performances) out.push_back(p.name);
  return out;
}

void MidiView::stepPerformance(int by) {
  const int next = rig_.currentPerformance + by;
  if (next >= 0 && next < static_cast<int>(rig_.performances.size())) requestRecall(static_cast<std::size_t>(next));
}

void MidiView::recallFromSurface(int index) {
  if (index >= 0 && index < static_cast<int>(rig_.performances.size())) requestRecall(static_cast<std::size_t>(index));
}

void MidiView::stepTrack(int by) {
  if (rig_.tracks.empty()) return;
  const auto* sel = selectedTrack();
  const int n = static_cast<int>(rig_.tracks.size());
  const int i = !sel ? 0 : std::clamp(static_cast<int>(sel - rig_.tracks.data()) + by, 0, n - 1);
  selectTrack(rig_.tracks[static_cast<std::size_t>(i)].id, false);
  commit();
}

void MidiView::togglePlayMode() {
  using Mode = midi::Rig::PlayMode;
  rig_.playMode = rig_.playMode == Mode::All ? Mode::Selected : Mode::All;
  status_ = rig_.playMode == Mode::All ? "Play: all tracks" : "Play: the selected track";
  changed();
  commit();
}

void MidiView::toggleMuteSelected() {
  auto* it = selectedTrack();
  if (!it) return;
  it->mute = !it->mute;
  status_ = std::format("{} {}", it->name, it->mute ? "muted" : "playing");
  changed();
  commit();
}

void MidiView::toggleSoloSelected() {
  auto* it = selectedTrack();
  if (!it) return;
  it->solo = !it->solo;
  status_ = std::format("{} {}", it->name, it->solo ? "soloed" : "not soloed");
  changed();
  commit();
}

void MidiView::transposeSelected(int semitones) {
  auto* it = selectedTrack();
  if (!it) return;
  it->transpose = std::clamp(it->transpose + semitones, -48, 48);
  status_ = std::format("{}: transpose {}", it->name, transposeText(it->transpose));
  changed();
  commit();
}

const midi::MidiTrigger* MidiView::trigger(std::string_view command) const {
  for (const auto& t : rig_.triggers)
    if (t.command == command) return &t;
  return nullptr;
}

std::string MidiView::triggerUser(const midi::MidiTrigger& t, std::string_view except) const {
  for (const auto& x : rig_.triggers)
    if (x.command != except && x.port == t.port && x.kind == t.kind && x.channel == t.channel && x.number == t.number && x.with == t.with)
      return x.command;
  return {};
}

void MidiView::setTrigger(const std::string& command, std::optional<midi::MidiTrigger> t) {
  std::erase_if(rig_.triggers, [&](const midi::MidiTrigger& x) {
    // One trigger per command, one command per message.
    return x.command == command || (t && x.port == t->port && x.kind == t->kind && x.channel == t->channel && x.number == t->number && x.with == t->with);
  });
  if (t) {
    t->command = command;
    rig_.triggers.push_back(std::move(*t));
  }
  changed();
  commit();
}

std::string MidiView::triggerLabel(const midi::MidiTrigger& t) const {
  const auto control = midi::controlText(controllers_, t);
  const auto text = midi::triggerText(t, rig_.displayName(midi::Direction::In, t.port));
  return control.empty() ? text : std::format("{}\n{}", control, text);
}

std::string MidiView::triggerShort(const midi::MidiTrigger& t) const {
  const auto control = midi::controlText(controllers_, t);
  return control.empty() ? midi::triggerText(t, "") : control;
}

std::filesystem::path MidiView::controllersDir() const {
  return rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path() / "Controllers";
}

void MidiView::loadControllerProfiles() {
  controllers_ = midi::builtinControllers();
  for (auto& p : midi::loadControllers(controllersDir())) controllers_.push_back(std::move(p));
  ++controllersVersion_;
}

void MidiView::saveControlName() {
  if (!namingControl_ || !namingName_[0]) return;
  // Into the user's own profile for this port (made when needed; a built-in one stays as it
  // is and is filled in by this one).
  const std::string port = namingPort_.name;
  auto own = std::ranges::find_if(controllers_, [&](const midi::ControllerProfile& p) { return !p.builtIn && std::ranges::contains(p.ports, port); });
  if (own == controllers_.end()) {
    midi::ControllerProfile p;
    p.id = "user-" + platform::slug(port);
    const auto* builtin = midi::controllerFor(controllers_, port);
    p.name = builtin ? builtin->name : port;
    p.shortName = builtin ? builtin->shortName : rig_.displayName(midi::Direction::In, namingPort_);
    p.ports = {port};
    p.source = "Named in Tormix";
    p.verified = true;
    controllers_.push_back(std::move(p));
    own = std::prev(controllers_.end());
  }
  midi::ControllerControl c{namingName_.data(), namingGroup_.data(), static_cast<midi::ControllerControl::Kind>(namingKind_),
                            namingControl_->kind, namingControl_->channel, namingControl_->number, ""};
  std::erase_if(own->controls, [&](const midi::ControllerControl& x) { return x.message == c.message && x.channel == c.channel && x.number == c.number; });
  own->controls.push_back(std::move(c));
  ++controllersVersion_;
  if (auto r = midi::saveController(controllersDir(), *own); !r) status_ = r.error();
  else status_ = std::format("{}: {} named", own->shortName, namingName_.data());
  namingControl_.reset();
  engine_.setLearning(true);  // the next one
}

void MidiView::openSoundBrowser(const std::string& id) {
  const auto t = std::ranges::find(rig_.tracks, id, &midi::Track::id);
  if (t == rig_.tracks.end() || t->out.none() || t->out.isPort()) return;
  const auto it = std::ranges::find(rig_.instruments, t->out.instrument, &midi::SoftInstrument::id);
  if (it == rig_.instruments.end()) return;
  if (soft_.hasPresets(*it)) soft_.openBrowser(*it);
  else soft_.openEditor(*it);  // its own browser (HALion Sonic's); its name shows when it closes
}

std::string MidiView::soundSummary(const midi::Track& t) {
  if (t.out.none()) return {};
  if (t.out.isPort()) {
    const auto* profile = rig_.profile(t.profile);
    if (profile && profile->scenes.count > 0 && t.scene >= 0) return sceneName(*profile, t.scene);
    return t.program < 0 ? std::string{} : patchText(profile, t);
  }
  const auto it = std::ranges::find(rig_.instruments, t.out.instrument, &midi::SoftInstrument::id);
  if (it == rig_.instruments.end()) return {};
  const int ch = midi::setupChannel(t);
  const auto* sounds = soft_.soundList(it->id, ch);
  if (sounds && t.program >= 0) return patchText(sounds, t);  // the plug-in's own list names it
  // Its saved state names it (D16 Group's plug-ins; HALion Sonic: the program in the channel's slot).
  if (auto n = soft_.stateName(it->id, ch); !n.empty()) return n;
  if (soft_.takesProgramChange(it->id, ch) && t.program >= 0) return patchText(sounds, t);
  return it->preset.empty() ? std::string("Saved sound") : std::filesystem::path(it->preset).stem().string();
}

std::vector<MidiView::TrackSummary> MidiView::trackSummaries() {
  std::vector<TrackSummary> out;
  for (const auto& t : rig_.tracks) {
    TrackSummary s{.id = t.id, .name = t.name, .output = t.out.none() ? std::string{} : rig_.sinkName(t.out)};
    if (const auto rgb = parseRgb(t.color)) s.color = *rgb;  // a hand-edited "#GGGGGG": none
    s.kind = t.kind;
    s.instrument = !t.out.none() && !t.out.isPort();
    s.sound = soundSummary(t);
    out.push_back(std::move(s));
  }
  return out;
}

std::pair<std::string, std::string> MidiView::selectedSound() const {
  auto* it = selectedTrack();
  if (!it) return {};
  const auto steps = soundSteps(*it);
  if (steps.empty()) return {it->name, ""};
  const auto [pos, pending] = shownSound(*it, steps);
  return {it->name, pos < 0 ? std::string("-") : (pending ? ">" : "") + soundName(*it, steps[static_cast<std::size_t>(pos)])};
}

void MidiView::browseSelectedSound(int delta, bool loadNow) {
  if (auto* it = selectedTrack()) turnSound(*it, delta, loadNow);
}

void MidiView::stepSound(midi::Track& t, int delta, bool loadNow) {
  const auto steps = soundSteps(t);
  if (steps.empty()) return;
  const int pos = turnedSound(t, steps, delta);
  // The setting says whether a push loads it (X-Touch INST encoder, KeyLab jog wheel).
  if (instLoadOnPush_ && !loadNow) instPending_[t.id] = {pos, t.profile, t.out};
  else setSound(t, steps[static_cast<std::size_t>(pos)]);
}

int MidiView::integraPart(const midi::Track& t) const {
  const auto* p = rig_.profile(t.profile);
  if (!p || p->id != midi::kProfileIntegra7 || sceneMode(t, p) || !integra_.done() || !t.out.isPort() ||
      t.out.port.name != integra_.output().name)
    return -1;  // not an INTEGRA-7 patch track
  const int ch = t.outChannel ? t.outChannel : t.inChannel ? t.inChannel : 1;
  for (const auto& part : integra_.parts())
    if (part && part->receive && part->channel == ch) return part->number;
  return 0;
}

void MidiView::turnSound(midi::Track& t, int delta, bool loadNow) {
  const double now = ImGui::GetTime();
  // Turns while one waits for the INTEGRA's answer add up.
  if (heldTurn_ && heldTurn_->track == t.id) {
    heldTurn_->delta += delta;
    return;
  }
  const bool turning = lastTurnAt_.contains(t.id) && now - lastTurnAt_[t.id] < 2.0;
  lastTurnAt_[t.id] = now;
  const int part = integraPart(t);
  if (part < 0 || turning) {  // not an INTEGRA patch track, or still turning: from where it is
    stepSound(t, delta, loadNow);
    return;
  }
  if (heldTurn_) finishHeldTurn();  // another track's turn: done now
  heldTurn_ = HeldTurn{t.id, delta, part, now, loadNow};
  if (part > 0) integra_.readPart(part);
  else integra_.readParts();
}

void MidiView::finishHeldTurn() {
  if (!heldTurn_) return;
  const auto held = *std::exchange(heldTurn_, std::nullopt);
  const auto it = std::ranges::find(rig_.tracks, held.track, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
  auto& t = *it;
  // What the part plays now: the step starts there (it was changed on the device).
  const int part = held.part > 0 ? held.part : integraPart(t);
  if (part > 0 && integra_.partReadAt(part) >= held.askedAt)
    if (const auto& p = integra_.parts()[static_cast<std::size_t>(part - 1)];
        p && (p->bankMsb != t.bankMsb || p->bankLsb != t.bankLsb || p->program != t.program)) {
      t.bankMsb = p->bankMsb;
      t.bankLsb = p->bankLsb;
      t.program = p->program;
      instPending_.erase(t.id);
    }
  stepSound(t, held.delta, held.loadNow);
}

void MidiView::loadSelectedSound() {
  if (auto* it = selectedTrack()) loadPendingSound(*it);
}

std::optional<int> MidiView::pendingSound(const midi::Track& t, const std::vector<int>& steps) const {
  const auto it = instPending_.find(t.id);
  if (it == instPending_.end() || it->second.profile != t.profile || !(it->second.out == t.out)) return std::nullopt;
  const int pos = it->second.pos;
  return pos >= 0 && pos < static_cast<int>(steps.size()) ? std::optional(pos) : std::nullopt;
}

MidiView::ShownSound MidiView::shownSound(const midi::Track& t, const std::vector<int>& steps) const {
  const int pos = soundPosition(t, steps);
  if (const auto p = pendingSound(t, steps); p && *p != pos) return {*p, true};
  return {pos, false};
}

int MidiView::turnedSound(const midi::Track& t, const std::vector<int>& steps, int delta) const {
  const int pos = shownSound(t, steps).pos;
  return std::clamp((pos < 0 ? 0 : pos) + delta, 0, static_cast<int>(steps.size()) - 1);
}

void MidiView::loadPendingSound(midi::Track& t) {
  const auto steps = soundSteps(t);
  const auto p = pendingSound(t, steps);
  instPending_.erase(t.id);
  if (p) setSound(t, steps[static_cast<std::size_t>(*p)]);
}

std::string MidiView::controllerTag(const midi::PortRef& port) const {
  if (port.name.starts_with("X-Touch")) return "X-Touch driver";
  if (port.name.starts_with("KeyLab mkII") && port.name.ends_with("DAW")) return "Mackie Control driver";
  if (const auto* p = midi::controllerFor(controllers_, port.name)) return std::format("{} profile", p->shortName);
  return {};
}

bool MidiView::midiCommandOn(std::string_view command) const {
  const auto* it = selectedTrack();
  const bool sel = it != nullptr;
  if (command == "playmode.toggle") return rig_.playMode == midi::Rig::PlayMode::Selected;
  if (command == "track.mute") return sel && it->mute;
  if (command == "track.solo") return sel && it->solo;
  if (command == "panel.rack") return showRack_;
  if (command == "panel.keyboard") return showKeyboard_;
  if (command == "panel.track") return showInspector_;
  return false;
}

NowPlaying MidiView::nowPlaying() const {
  NowPlaying n;
  const int cur = rig_.currentPerformance;
  if (cur >= 0 && cur < static_cast<int>(rig_.performances.size()))
    n.performance = std::format("{:02} {}{}", (cur + 1) % 100, rig_.performances[static_cast<std::size_t>(cur)].name,
                                rig_.performanceModified() ? "*" : "");
  std::tie(n.track, n.sound) = selectedSound();
  n.hasSounds = !n.sound.empty();
  return n;
}

void MidiView::useSuggested(const midi::ControllerProfile& p, const midi::PortRef& in) {
  int added = 0;
  for (const auto& [control, command, with] : p.suggest) {
    const auto c = std::ranges::find(p.controls, control, &midi::ControllerControl::name);
    if (c == p.controls.end()) continue;
    midi::MidiTrigger want{command, in, c->message, c->channel, c->number, {}};
    if (!with.empty()) {
      const auto h = std::ranges::find(p.controls, with, &midi::ControllerControl::name);
      if (h == p.controls.end()) continue;
      want.with = midi::MidiTrigger::Held{h->message, h->channel, h->number};
    }
    // A command on another device (a pedal) stays the user's; on this controller it takes the
    // suggested control, which also frees that control from what it did before.
    if (const auto* t = trigger(command); t && (t->port.name != in.name || *t == want)) continue;
    setTrigger(command, want);
    ++added;
  }
  status_ = added ? std::format("{}: {} commands set up", p.shortName, added) : std::format("{}: its commands are set up already", p.shortName);
}

void MidiView::openSelectedInstrument() {
  const auto* it = selectedTrack();
  if (!it || it->out.isPort()) return;
  if (const auto* si = rig_.instrument(it->out.instrument)) soft_.openEditor(*si);
}

void MidiView::clearSolos() {
  bool any = false;
  for (auto& t : rig_.tracks) any |= std::exchange(t.solo, false);
  if (!any) return;
  status_ = "No track soloed";
  changed();
  commit();
}

void MidiView::savePerformance() {
  const int i = rig_.currentPerformance;
  if (i < 0 || i >= static_cast<int>(rig_.performances.size())) {
    status_ = "No performance loaded to save into: add one in the setlist first";
    return;
  }
  if (!rig_.performanceModified()) {
    status_ = std::format("Performance {} has no changes to save: {}", i + 1, rig_.performances[static_cast<std::size_t>(i)].name);
    return;
  }
  rig_.updatePerformance();
  status_ = std::format("Saved performance {}: {}", rig_.currentPerformance + 1,
                        rig_.performances[static_cast<std::size_t>(rig_.currentPerformance)].name);
  changed();
}

std::vector<surface::SurfaceStrip> MidiView::surfaceStrips(surface::EncoderMode mode) const {
  using M = surface::EncoderMode;
  std::vector<surface::SurfaceStrip> out;
  for (const auto& t : rig_.tracks) {
    const auto* profile = rig_.profile(t.profile);
    const bool volOk = !profile || profile->volumeCc;
    const bool panOk = !profile || profile->panCc;
    surface::SurfaceStrip s;
    s.id = t.id;
    s.name = t.name.empty() ? t.id : t.name;
    s.color = parseRgb(t.color).value_or(0x5A6E8C);
    if (volOk) {
      s.fader = static_cast<float>(t.volume < 0 ? 100 : t.volume) / 127.0f;
      s.value = t.volume < 0 ? "-" : std::to_string(t.volume);
    }
    s.mute = t.mute;
    s.solo = t.solo;
    s.selected = std::ranges::contains(rig_.selected, t.id);
    // NAME/VALUE "names": the sound the track plays.
    if (const auto steps = soundSteps(t); !steps.empty()) {
      const int pos = soundPosition(t, steps);
      s.detail = pos >= 0 ? soundName(t, steps[static_cast<std::size_t>(pos)]) : patchText(profile, t);
    } else {
      s.detail = patchText(profile, t);
    }
    switch (mode) {
      case M::Pan:
        if (panOk) {
          s.knob = static_cast<float>(t.pan < 0 ? 64 : t.pan) / 127.0f;
          s.knobCentred = true;
          s.knobText = midiPanText(t.pan);
        }
        break;
      case M::Track:
        s.knob = static_cast<float>(t.transpose + 48) / 96.0f;
        s.knobCentred = true;
        s.knobText = t.transpose == 0 ? "0 st" : std::format("{:+} st", t.transpose);
        break;
      case M::Inst: {
        const auto steps = soundSteps(t);
        if (steps.empty()) break;
        const auto [pos, pending] = shownSound(t, steps);  // pending: turned to, push to load
        s.knob = steps.size() > 1 && pos >= 0 ? static_cast<float>(pos) / static_cast<float>(steps.size() - 1) : 0.0f;
        s.knobText = pos < 0 ? "-" : (pending ? ">" : "") + soundName(t, steps[static_cast<std::size_t>(pos)]);
        break;
      }
      case M::Plugin:
        s.knob = static_cast<float>(t.velCurve + 100) / 200.0f;
        s.knobCentred = true;
        s.knobText = curveText(t.velCurve, "");  // a controller's narrow display
        break;
      case M::Send:
      case M::Eq: break;  // nothing on a MIDI track
    }
    out.push_back(std::move(s));
  }
  return out;
}

MidiView::TrackSound MidiView::trackSound(const std::string& track) const {
  TrackSound out;
  const auto* t = rig_.track(track);
  if (!t || t->out.none()) return out;
  if (t->out.isPort()) {
    out.device = t->out.port.name;
    out.deviceName = rig_.portName(midi::Direction::Out, t->out.port);
    if (out.deviceName.empty()) out.deviceName = out.device;
  } else {
    out.instrument = t->out.instrument;
  }
  out.channel = t->outChannel;
  std::vector<midi::Routed> setup;
  midi::Router::setup(*t, rig_.profile(t->profile), setup);
  for (auto& r : setup) out.setup.push_back(std::move(r.msg));
  return out;
}

void MidiView::setDeviceReturn(midi::DeviceReturn r) {
  const auto* now = rig_.deviceReturn(r.port);
  if (now ? *now == r : r.channel.empty()) return;
  rig_.setDeviceReturn(std::move(r));
  changed();
  commit();
}

std::expected<std::unique_ptr<audio::Instrument>, std::string> MidiView::loadOffline(const std::string& instrument, unsigned rate) {
  const auto* si = rig_.instrument(instrument);
  if (!si) return std::unexpected(std::format("no instrument {}", instrument));
  return soft_.loadOffline(*si, rate);
}

std::optional<MidiView::TrackMix> MidiView::trackMix(const std::string& id) const {
  const auto* t = rig_.track(id);
  if (!t) return std::nullopt;
  const auto* profile = rig_.profile(t->profile);
  TrackMix m;
  if (!profile || profile->volumeCc) m.volume = t->volume < 0 ? 100 : t->volume;
  if (!profile || profile->panCc) m.pan = t->pan < 0 ? 64 : t->pan;
  return m;
}

int MidiView::trackChannel(const std::string& id) const {
  const auto* t = rig_.track(id);
  return t ? midi::setupChannel(*t) : 1;
}

void MidiView::setTrackVolume(const std::string& id, int volume) {
  auto it = std::ranges::find(rig_.tracks, id, &midi::Track::id);
  if (it == rig_.tracks.end() || it->volume == std::clamp(volume, 0, 127)) return;
  it->volume = std::clamp(volume, 0, 127);
  changed();
  commit();
}

void MidiView::setTrackPan(const std::string& id, int pan) {
  auto it = std::ranges::find(rig_.tracks, id, &midi::Track::id);
  if (it == rig_.tracks.end() || it->pan == std::clamp(pan, 0, 127)) return;
  it->pan = std::clamp(pan, 0, 127);
  changed();
  commit();
}

void MidiView::setTrackKind(const std::string& id, const std::string& kind) {
  auto it = std::ranges::find(rig_.tracks, id, &midi::Track::id);
  if (it == rig_.tracks.end() || it->kind == kind) return;
  it->kind = kind;
  changed();
  commit();
}

void MidiView::applySurface(const surface::SurfaceAction& a) {
  using K = surface::SurfaceAction::Kind;
  using M = surface::EncoderMode;
  auto it = std::ranges::find(rig_.tracks, a.strip, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
  auto& t = *it;
  switch (a.kind) {
    case K::Fader: {
      const int v = std::clamp(static_cast<int>(std::lround(a.value * 127.0f)), 0, 127);
      if (v != t.volume) {
        t.volume = v;
        changed();
      }
      break;
    }
    case K::Mute:
      t.mute = !t.mute;
      changed();
      break;
    case K::Solo:
      t.solo = !t.solo;
      changed();
      break;
    case K::Select: selectTrack(t.id, false); break;
    case K::Encoder:
      switch (a.mode) {
        case M::Pan: {
          const auto* p = rig_.profile(t.profile);
          if (p && !p->panCc) break;
          t.pan = std::clamp((t.pan < 0 ? 64 : t.pan) + a.delta, 0, 127);
          changed();
          break;
        }
        case M::Track:
          t.transpose = std::clamp(t.transpose + a.delta, -48, 48);
          changed();
          break;
        case M::Plugin:
          t.velCurve = std::clamp(t.velCurve + a.delta * 2, -100, 100);
          changed();
          break;
        case M::Inst: turnSound(t, a.delta); break;
        default: break;
      }
      break;
    case K::EncoderPush:
      switch (a.mode) {
        case M::Pan:
          t.pan = 64;
          changed();
          break;
        case M::Track:
          t.transpose = 0;
          changed();
          break;
        case M::Plugin:
          t.velCurve = 0;
          changed();
          break;
        case M::Inst:
          loadPendingSound(t);
          break;
        default: break;
      }
      break;
    default: break;
  }
}

std::filesystem::path MidiView::instrumentsDir() const {
  return rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path() / "Instruments";
}

std::vector<midi::InstrumentProfile> MidiView::loadInstruments() {
  std::vector<midi::InstrumentProfile> out;
  const auto dir = instrumentsDir();
  std::error_code ec;
  if (dir.empty() || !std::filesystem::is_directory(dir, ec)) return out;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
    if (e.path().extension() != ".json") continue;
    if (auto p = midi::loadProfile(e.path())) {
      // Lists imported before lists had a channel: take the built-in one's (GR-55: 1).
      if (p->channel == 0)
        for (const auto& b : midi::builtinProfiles())
          if (b.id == p->id) p->channel = b.channel;
      out.push_back(std::move(*p));
    }
    else status_ = std::format("Instrument {} ignored: {}", e.path().filename().string(), p.error());
  }
  std::ranges::sort(out, {}, &midi::InstrumentProfile::name);
  return out;
}

std::string MidiView::importInstrument(midi::InstrumentProfile profile, const std::string& devicePort) {
  // Tracks on the device's port get it by default; keep the ports named before (another import).
  if (auto old = std::ranges::find(rig_.profiles, profile.id, &midi::InstrumentProfile::id); old != rig_.profiles.end())
    profile.ports = old->ports;
  if (!devicePort.empty() && std::ranges::find(profile.ports, devicePort) == profile.ports.end())
    profile.ports.push_back(devicePort);
  const auto dir = instrumentsDir();
  if (!dir.empty()) {
    if (!platform::writeFileAtomic(dir / (profile.id + ".json"), midi::profileToJson(profile)))
      return std::format("Can't save {} in {}", profile.name, dir.string());
  }
  const auto count = profile.patches.size() + profile.scenes.names.size();
  const auto summary = devicePort.empty()
                           ? std::format("Imported {}: {} sounds. Add it to a device in Instruments (the device's lists) to use it", profile.name, count)
                           : std::format("Imported {}: {} sounds for {}. Pick it as a track's instrument", profile.name, count, devicePort);
  // A device whose lists are set up by hand gets this one too (else it is its default anyway).
  if (!devicePort.empty())
    for (const auto& o : engine_.outputs())
      if (rig_.displayName(midi::Direction::Out, o.ref) == devicePort && rig_.instrumentsSetUp(o.ref)) {
        std::vector<std::string> ids;
        for (const auto* p : rig_.instrumentsFor(o.ref)) ids.push_back(p->id);
        if (std::ranges::find(ids, profile.id) == ids.end()) ids.insert(ids.begin(), profile.id);
        rig_.setInstruments(o.ref, std::move(ids));
      }
  std::erase_if(rig_.profiles, [&](const midi::InstrumentProfile& p) { return p.id == profile.id; });
  rig_.profiles.push_back(std::move(profile));
  std::ranges::sort(rig_.profiles, {}, &midi::InstrumentProfile::name);
  changed_ = true;
  commit();
  status_ = summary;
  return summary;
}

void MidiView::removeSoftInstrument(const std::string& id) {
  for (auto& t : rig_.tracks)
    if (!t.out.isPort() && t.out.instrument == id) t.out = {};
  for (auto& p : rig_.performances)
    for (auto& t : p.tracks)
      if (!t.out.isPort() && t.out.instrument == id) t.out = {};
  if (const auto* si = rig_.instrument(id)) {
    status_ = std::format("{} removed", si->name);
    if (!si->state.empty() && !rigFile_.empty()) {
      std::error_code ec;
      std::filesystem::remove(rigFile_.parent_path() / si->state, ec);
    }
  }
  std::erase_if(rig_.instruments, [&](const midi::SoftInstrument& i) { return i.id == id; });
  changed();
}

void MidiView::setTextScale(float scale) {
  settingsScale_ = std::clamp(scale, 0.6f, 1.4f);
  saveUiPrefs();
}

std::vector<midi::InputHelp> MidiView::takeInspected() {
  std::vector<midi::InputHelp> out;
  const auto rig = engine_.rig();  // the ports as resolved
  for (const auto& i : engine_.takeInspected())
    if (auto h = midi::explainInput(rig, controllers_, i.from, i.msg, i.played, i.held)) out.push_back(std::move(*h));
  return out;
}

const midi::MidiTrigger* MidiView::triggerOn(std::string_view port, const midi::Message& m) const {
  for (const auto& t : rig_.triggers) {
    if (t.port.name != port || t.with || !m.isChannel() || m.channel() != t.channel || m.data1() != t.number) continue;
    const bool kind = (t.kind == midi::MidiTrigger::Kind::Note && m.type() == midi::Type::NoteOn) ||
                      (t.kind == midi::MidiTrigger::Kind::Control && m.type() == midi::Type::ControlChange) ||
                      (t.kind == midi::MidiTrigger::Kind::Program && m.type() == midi::Type::ProgramChange);
    if (kind) return &t;
  }
  return nullptr;
}

std::string MidiView::trackName(const std::string& id) const {
  const auto* t = rig_.track(id);
  return t && !t->name.empty() ? t->name : id;
}

std::vector<MidiView::MidiLevel> MidiView::midiLevels() const {
  std::vector<MidiLevel> out;
  if (!integra_.done()) return out;
  const auto& port = integra_.output().name;
  const auto* r = rig_.deviceReturn(port);
  out.push_back({port, "Master Level", integra_.masterLevel(), midi::integra::kMasterLevelMax, r ? r->channel : ""});
  return out;
}

void MidiView::setMidiLevel(const std::string& port, int value) {
  if (integra_.done() && port == integra_.output().name) integra_.setMasterLevel(value);
}

void MidiView::readMidiLevels() { integra_.readMasterLevel(); }

}  // namespace tormix::desktop
