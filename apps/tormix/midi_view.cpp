#include "midi_view.hpp"

#include <algorithm>
#include <numbers>
#include <cctype>
#include <cmath>
#include <format>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // GetActiveID: is a name field being typed in

#include "controller_screen.hpp"
#include "daw_watch.hpp"
#include "tormix/midi/cubase.hpp"
#include "tormix/midi/integra.hpp"
#include "tormix/midi/profiles.hpp"
#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/router.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

namespace {

using namespace std::chrono_literals;
namespace midi = tormix::midi;

constexpr float kTrackWidth = theme::kSizeStripTrack;
constexpr float kInspectorWidth = theme::kSizeInspector;
constexpr auto kAutosaveDelay = 1s;
constexpr ImU32 kTrackFallback = theme::kTrackDefault;
constexpr ImU32 kSurfaceMark = theme::kSurfaceMark;  // strips that are on the X-Touch
constexpr ImU32 kOnColor = theme::kStateOn;
constexpr ImU32 kPanicColor = theme::kStatePanic;
constexpr ImU32 kLightOn = theme::kLightOn;
constexpr ImU32 kLightOff = theme::kLightOff;
constexpr double kLightTime = 0.15;  // seconds a light stays on after a message

std::string lower(std::string s) {
  std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// A small round activity light at the cursor, `size` px wide.
void light(bool on, float size, const char* tip) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float r = size * 0.3f;
  const ImVec2 c(p.x + size * 0.5f, p.y + ImGui::GetFrameHeight() * 0.5f);
  ImGui::GetWindowDrawList()->AddCircleFilled(c, r, on ? kLightOn : kLightOff);
  ImGui::Dummy(ImVec2(size, ImGui::GetFrameHeight()));
  if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
}

std::string channelText(int ch, const char* zero) { return ch == 0 ? zero : std::format("Channel {}", ch); }

// "Roland INTEGRA-7" -> "INTEGRA-7" where space is short (the maker is in the tooltip).
std::string shortName(const midi::InstrumentProfile& p) {
  if (!p.manufacturer.empty() && p.name.starts_with(p.manufacturer + " ")) return p.name.substr(p.manufacturer.size() + 1);
  return p.name;
}

// Channel picker: `zero` is the label for 0 ("Any" for in, "Same" for out).
bool channelCombo(const char* id, int* ch, float width, const char* zero, const char* zeroTip) {
  bool changed = false;
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(id, channelText(*ch, zero).c_str(), ImGuiComboFlags_HeightLarge)) {
    for (int c = 0; c <= 16; ++c) {
      if (ImGui::Selectable(channelText(c, zero).c_str(), *ch == c)) {
        *ch = c;
        changed = true;
      }
      if (c == 0 && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", zeroTip);
    }
    ImGui::EndCombo();
  }
  return changed;
}

bool connected(const midi::PortRef& p, const std::vector<midi::PortInfo>& list) {
  return std::ranges::any_of(list, [&](const midi::PortInfo& i) { return i.ref == p; });
}

std::string sourceLabel(const midi::Rig& rig, const midi::Source& s) {
  if (s.kind == midi::Source::Kind::None) return "No input";
  if (s.kind == midi::Source::Kind::Port) return rig.displayName(midi::Direction::In, s.port);
  const auto* g = rig.group(s.groupId);
  return g ? g->name : "(missing group)";
}

const midi::Patch* currentPatch(const midi::InstrumentProfile* profile, const midi::Track& t) {
  if (!profile || t.program < 0) return nullptr;
  for (const auto& p : profile->patches)
    if (p.program == t.program && p.bankMsb == t.bankMsb && p.bankLsb == t.bankLsb) return &p;
  return nullptr;
}

std::string patchText(const midi::InstrumentProfile* profile, const midi::Track& t) {
  if (t.program < 0) return "Choose patch...";
  if (const auto* p = currentPatch(profile, t)) return p->name;
  std::string s = std::format("Program {}", t.program + 1);
  if (t.bankMsb >= 0) s += std::format(" / {}", t.bankMsb);
  if (t.bankLsb >= 0) s += std::format(":{}", t.bankLsb);
  return s;
}

std::string newId(const midi::Rig& rig) {
  for (int n = 1;; ++n) {
    auto id = std::format("t{}", n);
    if (!rig.track(id)) return id;
  }
}

// ---- Track settings layout --------------------------------------------------------

constexpr float kCardPad = theme::kSpaceCard;

// A section of the settings panel: a rounded card whose header (title on the left, a
// one-line summary on the right) folds it, so a folded card still says what is set.
class Card {
 public:
  // width: fixed by the caller, so a scrollbar appearing doesn't reflow the panel.
  // icon: drawn in the logo's colours before the title; warn: the summary says something is
  // wrong (shown in the warning colour).
  Card(const char* id, const char* title, const std::string& summary, float width, bool defaultOpen = true,
       std::optional<ui::Icon> icon = std::nullopt, bool warn = false) {
    dl_ = ImGui::GetWindowDrawList();
    dl_->ChannelsSplit(2);
    dl_->ChannelsSetCurrent(1);
    start_ = ImGui::GetCursorScreenPos();
    w_ = width;
    ImGui::PushID(id);
    const ImGuiID key = ImGui::GetID("##open");
    auto* st = ImGui::GetStateStorage();
    open_ = st->GetBool(key, defaultOpen);
    const float h = ImGui::GetTextLineHeight() + 14.0f;
    if (ImGui::InvisibleButton("##hdr", ImVec2(w_, h))) {
      open_ = !open_;
      st->SetBool(key, open_);
    }
    hot_ = ImGui::IsItemHovered();
    if (hot_) ImGui::SetTooltip(open_ ? "Click to fold" : "Click to show");
    ImGui::PopID();
    // The header is a band of its own; then icon, title, and the value on the right (bright:
    // it's what the eye looks for), with the chevron at the far right.
    headerH_ = h;
    const float cy = start_.y + h * 0.5f, s = ImGui::GetFontSize() * 0.26f;
    const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    float x = start_.x + kCardPad;
    if (icon) {
      const float is = ImGui::GetFontSize() * 1.15f;
      ui::drawIcon(dl_, *icon, ImVec2(x + is * 0.5f, cy), is, theme::kBrandElectric, theme::kBrandSpark);
      x += is + 7.0f;
    }
    const float ty = cy - ImGui::GetTextLineHeight() * 0.5f;
    dl_->AddText(ImVec2(x, ty), ImGui::GetColorU32(ImGuiCol_Text), title);
    const float tw = ImGui::CalcTextSize(title).x;
    const float chevronX = start_.x + w_ - kCardPad - s;
    if (open_) dl_->AddTriangleFilled(ImVec2(chevronX - s, cy - s * 0.5f), ImVec2(chevronX + s, cy - s * 0.5f), ImVec2(chevronX, cy + s * 0.6f), dim);
    else dl_->AddTriangleFilled(ImVec2(chevronX - s * 0.5f, cy - s), ImVec2(chevronX - s * 0.5f, cy + s), ImVec2(chevronX + s * 0.6f, cy), dim);
    const float right = chevronX - s - 8.0f;
    const std::string sum = fitText(summary, right - (x + tw + 12.0f));
    const float sw = ImGui::CalcTextSize(sum.c_str()).x;
    dl_->AddText(ImVec2(right - sw, ty), warn ? theme::kStateWarning : theme::kText, sum.c_str());
    if (open_) {
      ImGui::Indent(kCardPad);
      ImGui::Dummy(ImVec2(0, 0));
    }
  }
  ~Card() {
    if (open_) {
      ImGui::Dummy(ImVec2(0, kCardPad - ImGui::GetStyle().ItemSpacing.y));
      ImGui::Unindent(kCardPad);
    }
    const float end = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y;
    dl_->ChannelsSetCurrent(0);
    dl_->AddRectFilled(start_, ImVec2(start_.x + w_, end), theme::kSurfaceCard, theme::kRadiusCard);
    // The header band: a step lighter (lighter still under the pointer).
    const float hb = std::min(end, start_.y + headerH_);
    dl_->AddRectFilled(start_, ImVec2(start_.x + w_, hb), hot_ ? theme::kSurfaceCardHover : theme::kSurfaceCard, theme::kRadiusCard,
                       open_ ? ImDrawFlags_RoundCornersTop : ImDrawFlags_RoundCornersAll);
    dl_->ChannelsMerge();
    ImGui::Dummy(ImVec2(0, 2));
  }
  Card(const Card&) = delete;
  Card& operator=(const Card&) = delete;
  [[nodiscard]] bool open() const { return open_; }
  [[nodiscard]] float width() const { return w_ - 2 * kCardPad; }

 private:
  ImDrawList* dl_;
  ImVec2 start_;
  float w_;
  bool open_ = true, hot_ = false;
  float headerH_ = 0.0f;
};

// A row: a dim label on the left, then the control fills the rest. Returns its width.
float row(const char* label, float w) {
  const float lw = std::round(w * 0.32f);
  const float x0 = ImGui::GetCursorPosX();
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", label);
  ImGui::SameLine();
  ImGui::SetCursorPosX(x0 + lw);
  return w - lw;
}

std::string transposeText(int st) {
  if (st == 0) return "None";
  if (st % 12 == 0) {
    const int o = st / 12;
    return std::format("{:+} octave{}", o, o == 1 || o == -1 ? "" : "s");
  }
  return std::format("{:+} semitone{}", st, st == 1 || st == -1 ? "" : "s");
}

std::string curveText(int c) { return c == 0 ? "Linear" : c > 0 ? std::format("Soft {}", c) : std::format("Hard {}", -c); }



}  // namespace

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
    status_ = aside.empty() ? std::format("rig not read ({}); it will be overwritten when saved", r.error())
                            : std::format("rig not read ({}); kept as {}", r.error(), platform::tildePath(aside));
  }
}

MidiView::~MidiView() {
  lightsOff();  // the controllers' lights Tormix set
  screensOff();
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
  std::vector<std::string> log;
  const bool refsChanged = engine_.poll(log);
  if (!log.empty()) status_ = "MIDI " + log.back();
  frameSysex_ = engine_.takeSysex();
  {
    // The SysEx utility lists what devices send, not the answers to Tormix's own background
    // questions (the INTEGRA-7's expansions, Studio Set names and parts).
    std::vector<midi::Engine::Received> forTool;
    for (const auto& r : frameSysex_) {
      const bool ours = r.from == integra_.in &&
                        (midi::integra::isCatalogReply(r.msg) || midi::integra::partReply(r.msg) ||
                         midi::integra::studioSetCurrentNameReply(r.msg) || midi::integra::masterLevelReply(r.msg));
      if (!ours) forTool.push_back(r);
    }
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
    // Controllers with a profile: their buttons and endless encoders don't play. Pads, knobs,
    // faders and touch strips do (the MPC's strip sends its CC 33 + 34; its touch note doesn't).
    // Only when the inputs or the profiles change (it takes the engine's lock).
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
    // A controller's sound knob (the MPC's jog wheel): browse the selected track's sounds;
    // its push loads the one turned to.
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
    recAudio_.update(*deck_, reelFolder_, {soft_.streamDevice(), soft_.streamInputs(), instrumentsPair(), loopbacks_});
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
    updateLights();
    updateScreens();
  }
  runIntegraCheck();
  learnKeys();
  // Program changes from the performance switch (a pedal): recall right away.
  for (int n : engine_.takePerformanceRequests())
    if (n >= 0 && n < static_cast<int>(rig_.performances.size())) {
      recallPerformance(static_cast<std::size_t>(n));
      commit();
    }
  if (dirty_ && std::chrono::steady_clock::now() - changedAt_ > kAutosaveDelay) save();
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

void MidiView::startIntegraCheck() {
  if (integra_.state == IntegraCheck::State::NotConnected) return;
  integra_.state = IntegraCheck::State::Checking;
  integra_.next = 0;
  integra_.found.clear();
  frameSysex_.clear();  // drop anything older
  engine_.sendTo(integra_.out, midi::integra::probeRequest(midi::integra::expansions()[0]));
  integra_.askedAt = ImGui::GetTime();
}

void MidiView::runIntegraCheck() {
  using State = IntegraCheck::State;
  // The INTEGRA-7: an output its profile is meant for (by your name for it, or its own), with an input of the same name.
  auto isIntegra = [&](const midi::PortInfo& p) {
    const auto* prof = midi::profileForPort(rig_.profiles, rig_.portName(midi::Direction::Out, p.ref));
    if (!prof) prof = midi::profileForPort(rig_.profiles, p.ref.name);
    return prof && prof->id == midi::kProfileIntegra7;
  };
  const midi::PortInfo* out = nullptr;
  for (const auto& o : engine_.outputs())
    if (isIntegra(o)) out = &o;
  const midi::PortInfo* in = nullptr;
  if (out)
    for (const auto& i : engine_.inputs())
      if (i.ref.name == out->ref.name) in = &i;
  if (!out || !in) {
    integra_.state = State::NotConnected;
    return;
  }
  if (integra_.state == State::NotConnected || integra_.out != out->ref) {  // (re)connected: check once it has settled
    integra_ = {};
    integra_.state = State::Waiting;
    integra_.in = in->ref;
    integra_.out = out->ref;
    integra_.askedAt = ImGui::GetTime();
  }
  if (integra_.state == State::Waiting && ImGui::GetTime() - integra_.askedAt > 1.0) startIntegraCheck();
  if (integra_.state == State::Done) {
    for (const auto& r : frameSysex_) {
      if (r.from != integra_.in) continue;
      if (auto n = midi::integra::studioSetNameReply(r.msg)) {
        integra_.studioSets.resize(midi::integra::kStudioSets);
        integra_.studioSets[static_cast<std::size_t>(n->index)] = n->name;
      } else if (auto p = midi::integra::partReply(r.msg)) {
        integra_.parts[static_cast<std::size_t>(p->number - 1)] = *p;
      } else if (auto c = midi::integra::studioSetCurrentNameReply(r.msg)) {
        integra_.currentSet = *c;
      } else if (auto l = midi::integra::masterLevelReply(r.msg)) {
        // An answer to a request sent before the newest set would undo it on screen.
        if (ImGui::GetTime() - integra_.levelSetAt > 0.5) integra_.masterLevel = *l;
      }
    }
    if (!integra_.masterAsked) {
      integra_.masterAsked = true;
      integra_.outbox.push_back(midi::integra::masterLevelRequest());
    }
    if (integra_.partsDueAt >= 0 && ImGui::GetTime() >= integra_.partsDueAt) readIntegraParts();
    if (!integra_.outbox.empty() && ImGui::GetTime() - integra_.sentAt > 0.02) {
      engine_.sendTo(integra_.out, integra_.outbox.front());
      integra_.outbox.erase(integra_.outbox.begin());
      integra_.sentAt = ImGui::GetTime();
    }
    return;
  }
  if (integra_.state != State::Checking) return;

  const auto all = midi::integra::expansions();
  const auto& current = all[integra_.next];
  bool answered = false;
  for (const auto& r : frameSysex_)
    if (r.from == integra_.in && midi::integra::probeReply(r.msg, current)) answered = true;
  if (!answered && ImGui::GetTime() - integra_.askedAt < 0.4) return;  // still waiting for this one
  if (answered) integra_.found.insert(std::string(current.id));
  if (++integra_.next < all.size()) {
    engine_.sendTo(integra_.out, midi::integra::probeRequest(all[integra_.next]));
    integra_.askedAt = ImGui::GetTime();
    return;
  }
  integra_.state = State::Done;
  integra_.loaded = integra_.found;
  std::string list;
  for (const auto& e : all)
    if (integra_.loaded.contains(std::string(e.id))) list += (list.empty() ? "" : ", ") + std::string(e.id);
  status_ = std::format("INTEGRA-7 expansions loaded: {}", list.empty() ? "none" : list);
  engine_.sendTo(integra_.out, midi::integra::studioSetNamesRequest());
  integra_.partsDueAt = ImGui::GetTime() + 0.5;  // after the 64 names have come in
}

void MidiView::readIntegraParts() {
  integra_.partsDueAt = -1;
  if (integra_.state != IntegraCheck::State::Done) return;
  integra_.parts = {};
  integra_.currentSet.clear();
  // Requests already waiting are replaced; a level set waiting still goes.
  std::vector<midi::Message> requests{midi::integra::studioSetCurrentNameRequest()};
  for (int n = 1; n <= 16; ++n) requests.push_back(midi::integra::partRequest(n));
  std::erase_if(integra_.outbox, [&](const midi::Message& m) { return std::ranges::contains(requests, m); });
  integra_.outbox.insert(integra_.outbox.end(), requests.begin(), requests.end());
}

bool MidiView::patchUnavailable(const midi::InstrumentProfile* profile, const midi::Patch& p) const {
  if (!profile || profile->id != midi::kProfileIntegra7 || integra_.state != IntegraCheck::State::Done) return false;
  const auto* e = midi::integra::expansionFor(p);
  return e && !integra_.loaded.contains(std::string(e->id));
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

void MidiView::save() {
  dirty_ = false;
  if (rigFile_.empty()) return;
  if (soft_.saveStates(rig_)) engine_.setRig(rig_);  // where their sounds are now
  if (auto r = midi::saveRig(rig_, rigFile_); !r) status_ = r.error();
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
  // A patch or Studio Set change alters the INTEGRA-7's parts: read them again shortly
  // (unless a Studio Set load already asked for a longer wait).
  if (integra_.state == IntegraCheck::State::Done)
    integra_.partsDueAt = std::max(integra_.partsDueAt, ImGui::GetTime() + 0.6);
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
  t.id = newId(rig_);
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

void MidiView::drawToolbar(Toolbar& tb) {
  const float iw = ui::iconSegmentWidth();
  tb.beginGroup("", iw);
  if (ui::iconSegment("##add", ui::Icon::Plus, false, kNeutralOn, ui::Seg::Only)) addTrack();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add track\nA new MIDI track: from All MIDI In to a sound module");
  tb.endGroup();

  tb.beginGroup("", iw * 2 + 1);
  {
    using Mode = midi::Rig::PlayMode;
    if (ui::iconSegment("##all", ui::Icon::AllTracks, rig_.playMode == Mode::All, kNeutralOn, ui::Seg::First) &&
        rig_.playMode != Mode::All) {
      rig_.playMode = Mode::All;
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Play: all tracks\nEvery track that hears a note plays it: your splits and layers as set up");
    ImGui::SameLine(0, 1);
    if (ui::iconSegment("##sel", ui::Icon::OneTrack, rig_.playMode == Mode::Selected, kNeutralOn, ui::Seg::Last) &&
        rig_.playMode != Mode::Selected) {
      rig_.playMode = Mode::Selected;
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Play: selected track\nOnly the selected track plays (click a strip to switch).\nCmd-click strips to layer several; the lock keeps one playing.");
  }
  tb.endGroup();

  drawPerformances(tb);

  tb.beginGroup("", iw * 3 + 2);
  if (ui::iconSegment("##kbd", ui::Icon::Keyboard, showKeyboard_, kNeutralOn, ui::Seg::First)) toggleKeyboard();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keyboard\nShow or hide the keyboard with each track's key range");
  ImGui::SameLine(0, 1);
  if (ui::iconSegment("##rack", ui::Icon::Rack, showRack_, kNeutralOn, ui::Seg::Middle)) {
    showRack_ = !showRack_;
    saveUiPrefs();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Instruments rack\nShow or hide your software instruments (VST3), stacked on the right");
  ImGui::SameLine(0, 1);
  if (ui::iconSegment("##ports", ui::Icon::Gear, false, kNeutralOn, ui::Seg::Last) && openSettings) openSettings(SettingsPage::Midi);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("MIDI ports\nWhich inputs make up All MIDI In, and the names of your ports");
  tb.endGroup();

  tb.beginGroup("", iw);
  if (ui::iconSegment("##panic", ui::Icon::Panic, true, kPanicColor, ui::Seg::Only)) panic();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Panic: all notes off\nStuck notes? Sends All Notes Off and All Sound Off on every channel\nof the outputs your tracks use");
  tb.endGroup();

  tb.beginGroup("", 0);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", rigFile_.stem().string().c_str());
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rig, saved automatically to\n%s", rigFile_.string().c_str());
  tb.endGroup();
}

// ---- Performances -------------------------------------------------------------------

void MidiView::recallPerformance(std::size_t index) {
  pendingRecall_ = -1;  // a switch made meanwhile (the pedal) answers the question: the dialog closes
  if (index >= rig_.performances.size()) return;
  rig_.recall(index);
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
  if (static_cast<int>(index) != rig_.currentPerformance || rig_.performanceModified()) requestRecall(index);
  return true;
}

void MidiView::applyTracks(std::vector<midi::Track> tracks) {
  rig_.tracks = std::move(tracks);
  if (std::ranges::find(rig_.tracks, selected_, &midi::Track::id) == rig_.tracks.end())
    selected_ = rig_.tracks.empty() ? std::string{} : rig_.tracks.front().id;
  instPending_.clear();
  slotSound_.clear();
  integra_.partsDueAt = ImGui::GetTime() + 1.0;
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

void MidiView::drawPerformances(Toolbar& tb) {
  auto& perfs = rig_.performances;
  const int cur = rig_.currentPerformance;
  const bool modified = rig_.performanceModified();
  const float iw = ui::iconSegmentWidth();
  const float nameW = std::round(ImGui::GetFrameHeight() * 7.0f);
  tb.beginGroup("", iw * 2 + nameW + 2);

  // Previous
  ImGui::BeginDisabled(cur <= 0);
  if (ui::iconSegment("##prevperf", ui::Icon::Prev, false, kNeutralOn, ui::Seg::First)) requestRecall(static_cast<std::size_t>(cur - 1));
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Previous performance");
  ImGui::SameLine(0, 1);

  // Name: opens the list and the actions.
  {
    const std::string name = cur < 0 ? (perfs.empty() ? std::string("Save performance...") : std::string("No performance"))
                                     : std::format("{}  {}{}", cur + 1, perfs[static_cast<std::size_t>(cur)].name, modified ? " *" : "");
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 size(nameW, ImGui::GetFrameHeight());
    if (ImGui::InvisibleButton("##perfname", size)) {
      if (perfs.empty()) {
        nameEditMode_ = NameEdit::SaveNew;
        perfName_.fill('\0');
      } else {
        ImGui::OpenPopup("##perfs");
      }
    }
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y),
                      ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
    const std::string shown = fitText(name, size.x - 12);
    const float ty = p.y + (size.y - ImGui::GetTextLineHeight()) * 0.5f;
    dl->AddText(ImVec2(p.x + 8, ty), ImGui::GetColorU32(cur < 0 ? ImGuiCol_TextDisabled : ImGuiCol_Text), shown.c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(perfs.empty() ? "Performances: save the whole MIDI setup (tracks, sounds, splits)\nunder a name, and recall it with one click"
                        : modified    ? "Performance (changed: * )\nClick for the list, Update, Save as new ..."
                                      : "Performance\nClick for the list, Save as new, Rename ...");
    Toolbar::popupBelowItem();
    if (ImGui::BeginPopup("##perfs")) {
      for (std::size_t i = 0; i < perfs.size(); ++i)
        if (ImGui::Selectable(std::format("{}  {}##p{}", i + 1, perfs[i].name, i).c_str(), static_cast<int>(i) == cur)) requestRecall(i);
      ImGui::Separator();
      const std::string curName = cur >= 0 ? perfs[static_cast<std::size_t>(cur)].name : std::string{};
      if (ImGui::MenuItem(std::format("Update \"{}\"", curName).c_str(), nullptr, false, modified)) {
        rig_.updatePerformance();
        changed();
      }
      if (ImGui::MenuItem("Save as new performance...")) {
        nameEditMode_ = NameEdit::SaveNew;
        perfName_.fill('\0');
      }
      if (ImGui::MenuItem("Rename...", nullptr, false, cur >= 0)) {
        nameEditMode_ = NameEdit::Rename;
        perfName_.fill('\0');
        std::copy_n(curName.begin(), std::min(curName.size(), perfName_.size() - 1), perfName_.begin());
      }
      // The mixer scene it recalls too (links).
      const auto scenes = mixerScenes.names ? mixerScenes.names() : std::vector<std::string>{};
      if (cur >= 0) {
        auto& scene = perfs[static_cast<std::size_t>(cur)].scene;
        if (ImGui::BeginMenu(std::format("Mixer scene: {}", scene.empty() ? std::string("none") : scene).c_str(),
                             !scenes.empty() || !scene.empty())) {
          ImGui::TextDisabled("Loading \"%s\" recalls this scene too", curName.c_str());
          ImGui::Separator();
          if (ImGui::MenuItem("None: the mixer stays as it is", nullptr, scene.empty())) {
            scene.clear();
            changed();
          }
          for (const auto& sc : scenes)
            if (ImGui::MenuItem(sc.c_str(), nullptr, sc == scene)) {
              scene = sc;
              changed();
            }
          if (!scene.empty() && std::ranges::find(scenes, scene) == scenes.end())
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "\"%s\" is not on the mixer now", scene.c_str());
          ImGui::EndMenu();
        }
        if (ImGui::IsItemHovered() && scenes.empty() && scene.empty()) ImGui::SetTooltip("The mixer has no scenes (or hasn't answered yet)");
      }
      if (ImGui::MenuItem("Move earlier in the list", nullptr, false, cur > 0)) {
        std::swap(perfs[static_cast<std::size_t>(cur)], perfs[static_cast<std::size_t>(cur - 1)]);
        --rig_.currentPerformance;
        changed();
      }
      if (ImGui::MenuItem("Move later in the list", nullptr, false, cur >= 0 && cur + 1 < static_cast<int>(perfs.size()))) {
        std::swap(perfs[static_cast<std::size_t>(cur)], perfs[static_cast<std::size_t>(cur + 1)]);
        ++rig_.currentPerformance;
        changed();
      }
      if (ImGui::MenuItem(std::format("Delete \"{}\"", curName).c_str(), nullptr, false, cur >= 0)) {
        perfs.erase(perfs.begin() + cur);
        rig_.currentPerformance = -1;  // the tracks stay as they are
        changed();
      }
      ImGui::Separator();
      if (ImGui::MenuItem("Switch with a pedal or controller...") && openSettings) openSettings(SettingsPage::Midi);
      ImGui::EndPopup();
    }
  }
  ImGui::SameLine(0, 1);

  // Next
  ImGui::BeginDisabled(cur + 1 >= static_cast<int>(perfs.size()));
  if (ui::iconSegment("##nextperf", ui::Icon::Next, false, kNeutralOn, ui::Seg::Last)) requestRecall(static_cast<std::size_t>(cur + 1));
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Next performance");
  tb.endGroup();

  // Name dialog (save as new / rename).
  if (nameEditMode_ != NameEdit::None && !ImGui::IsPopupOpen("Performance name")) ImGui::OpenPopup("Performance name");
  if (ImGui::BeginPopupModal("Performance name", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(260);
    const bool enter = ImGui::InputText("##pname", perfName_.data(), perfName_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string n = perfName_.data();
    ImGui::BeginDisabled(n.empty());
    if (ImGui::Button(nameEditMode_ == NameEdit::Rename ? "Rename" : "Save") || (enter && !n.empty())) {
      if (nameEditMode_ == NameEdit::Rename && rig_.currentPerformance >= 0) {
        perfs[static_cast<std::size_t>(rig_.currentPerformance)].name = n;
      } else {
        perfs.push_back(rig_.capture(n));
        rig_.currentPerformance = static_cast<int>(perfs.size()) - 1;
        status_ = std::format("Saved performance {}: {}", perfs.size(), n);
      }
      changed();
      nameEditMode_ = NameEdit::None;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      nameEditMode_ = NameEdit::None;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

// Unsaved changes when switching (asked in every view: a controller can switch from any).
void MidiView::drawUnsavedChanges() {
  const auto& perfs = rig_.performances;
  if (pendingRecall_ >= 0 && !ImGui::IsPopupOpen("Unsaved changes")) ImGui::OpenPopup("Unsaved changes");
  if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (pendingRecall_ < 0) {  // switched meanwhile (the performance pedal)
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    const std::string curName = rig_.currentPerformance >= 0 ? perfs[static_cast<std::size_t>(rig_.currentPerformance)].name : "";
    ImGui::Text("\"%s\" has changes that aren't saved.", curName.c_str());
    auto finish = [&] {
      pendingRecall_ = -1;
      ImGui::CloseCurrentPopup();
    };
    if (ImGui::Button("Update and switch")) {
      rig_.updatePerformance();
      recallPerformance(static_cast<std::size_t>(pendingRecall_));
      finish();
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard and switch")) {
      recallPerformance(static_cast<std::size_t>(pendingRecall_));
      finish();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) finish();
    ImGui::EndPopup();
  }
}

void MidiView::drawPerformanceSwitch() {
  // One row: on/off, from which input, on which channel; what it does is in the tooltip.
  auto& sw = rig_.performanceSwitch;
  ImGui::Dummy(ImVec2(0, 8));
  caption("PERFORMANCE SWITCH");
  if (ImGui::Checkbox("##swon", &sw.enabled)) changed();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("A pedal or controller recalls performance N by sending program change N.\n"
                      "Those program changes don't reach your modules.");
  ImGui::BeginDisabled(!sw.enabled);
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("From");
  ImGui::SameLine();
  const float w = ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(std::max(160.0f, w - 220.0f));
  const std::string label = sourceLabel(rig_, sw.source);
  if (ImGui::BeginCombo("##swfrom", label.c_str(), ImGuiComboFlags_HeightLarge)) {
    for (const auto& g : rig_.groups)
      if (ImGui::Selectable(g.name.c_str(), sw.source.kind == midi::Source::Kind::Group && sw.source.groupId == g.id)) {
        sw.source = {midi::Source::Kind::Group, {}, g.id};
        changed();
      }
    ImGui::Separator();
    for (const auto& p : engine_.inputs())
      if (ImGui::Selectable(rig_.displayName(midi::Direction::In, p.ref).c_str(),
                            sw.source.kind == midi::Source::Kind::Port && sw.source.port == p.ref)) {
        sw.source = {midi::Source::Kind::Port, p.ref, {}};
        changed();
      }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The input the pedal or controller is on");
  ImGui::SameLine();
  if (channelCombo("##swch", &sw.channel, 140.0f, "Any channel", "Program changes on any channel switch")) changed();
  ImGui::EndDisabled();
  if (sw.enabled && sw.source.kind == midi::Source::Kind::Group && sw.channel == 0)
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Every program change from %s switches", label.c_str());
}

void MidiView::drawClockOut() {
  // The recorder's tempo as MIDI clock: which outputs get it (a drum machine, a sequencer).
  auto& outs = rig_.clockOutputs;
  ImGui::Dummy(ImVec2(0, 8));
  caption("MIDI CLOCK OUT");
  std::string label;
  for (const auto& p : outs) label += (label.empty() ? "" : ", ") + rig_.displayName(midi::Direction::Out, p);
  if (label.empty()) label = "Off";
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::BeginCombo("##clockout", label.c_str(), ImGuiComboFlags_HeightLarge)) {
    // Off: no clock anywhere. The ports below switch on and off one by one.
    if (ImGui::Selectable("Off", outs.empty()) && !outs.empty()) {
      outs.clear();
      changed();
    }
    ImGui::Separator();
    for (const auto& p : engine_.outputs()) {
      const auto it = std::find(outs.begin(), outs.end(), p.ref);
      if (ImGui::Selectable(rig_.displayName(midi::Direction::Out, p.ref).c_str(), it != outs.end(),
                            ImGuiSelectableFlags_NoAutoClosePopups)) {
        if (it != outs.end()) outs.erase(it);
        else outs.push_back(p.ref);
        changed();
      }
    }
    if (engine_.outputs().empty()) ImGui::TextDisabled("No MIDI outputs connected");
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The recorder's tempo as MIDI clock to these outputs, so a drum machine or sequencer follows the tape.\n"
                      "Start at bar 1, Continue elsewhere (with Song Position), Stop. Sent whenever the tape runs,\n"
                      "click on or off.");
}

// ---- X-Touch -----------------------------------------------------------------------

namespace {

std::string panText(int pan) {
  if (pan < 0 || pan == 64) return "C";
  return pan < 64 ? std::format("L{}", 64 - pan) : std::format("R{}", pan - 64);
}

bool sceneMode(const midi::Track& t, const midi::InstrumentProfile* p) { return p && p->scenes.count > 0 && t.scene >= 0; }

}  // namespace

std::vector<int> MidiView::soundSteps(const midi::Track& t) const {
  std::vector<int> steps;
  const auto* p = rig_.profile(t.profile);
  if (sceneMode(t, p)) {
    for (int i = 0; i < p->scenes.count; ++i) steps.push_back(i);
  } else if (p && !p->patches.empty()) {
    for (std::size_t i = 0; i < p->patches.size(); ++i)
      if (!patchUnavailable(p, p->patches[i])) steps.push_back(static_cast<int>(i));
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
  if (p.id == midi::kProfileIntegra7 && i < integra_.studioSets.size() && !integra_.studioSets[i].empty())
    return integra_.studioSets[i];  // read from the INTEGRA-7
  return std::format("{} {}", p.scenes.name, index + 1);
}

const midi::Track* MidiView::slotTrack() const {
  const auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  return it == rig_.tracks.end() ? nullptr : &*it;
}

bool MidiView::soundSlotStored(int slot) const {
  const auto* t = slotTrack();
  return t && slot >= 0 && slot < static_cast<int>(t->slots.size()) && t->slots[static_cast<std::size_t>(slot)].stored;
}

bool MidiView::soundSlotPlaying(int slot) const {
  if (!soundSlotStored(slot)) return false;
  const auto* t = slotTrack();
  const auto& s = t->slots[static_cast<std::size_t>(slot)];
  if (s.state.empty()) return t->plays(s);
  const auto it = slotSound_.find(t->id);  // a snapshot: the one loaded last, until the sound changes
  return it != slotSound_.end() && it->second == s.state;
}

std::string MidiView::storeSoundSlot(int slot) {
  auto* t = slotTrack();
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
  auto* t = slotTrack();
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
  if (t->scene != s.scene) integra_.partsDueAt = ImGui::GetTime() + 1.0;  // a Studio Set: read its parts again
  t->scene = s.scene;
  instPending_.erase(t->id);
  changed();
  commit();
  return std::format("Slot {}: {} plays {}", slot + 1, t->name, selectedSound().second);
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
    integra_.partsDueAt = ImGui::GetTime() + 1.0;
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
  auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  const int n = static_cast<int>(rig_.tracks.size());
  const int i = it == rig_.tracks.end() ? 0 : std::clamp(static_cast<int>(it - rig_.tracks.begin()) + by, 0, n - 1);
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
  auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
  it->mute = !it->mute;
  status_ = std::format("{} {}", it->name, it->mute ? "muted" : "playing");
  changed();
  commit();
}

void MidiView::toggleSoloSelected() {
  auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
  it->solo = !it->solo;
  status_ = std::format("{} {}", it->name, it->solo ? "soloed" : "not soloed");
  changed();
  commit();
}

void MidiView::transposeSelected(int semitones) {
  auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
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
    std::string id = "user-";
    for (const char c : port) id += std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '-';
    p.id = id;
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

std::vector<MidiView::TrackSummary> MidiView::trackSummaries() const {
  std::vector<TrackSummary> out;
  for (const auto& t : rig_.tracks) {
    TrackSummary s{t.id, t.name, t.out.none() ? std::string{} : rig_.sinkName(t.out)};
    if (const auto rgb = parseRgb(t.color)) s.color = *rgb;  // a hand-edited "#GGGGGG": none
    out.push_back(std::move(s));
  }
  return out;
}

std::pair<std::string, std::string> MidiView::selectedSound() const {
  const auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) return {};
  const auto steps = soundSteps(*it);
  if (steps.empty()) return {it->name, ""};
  int pos = soundPosition(*it, steps);
  std::string prefix;
  if (auto p = instPending_.find(it->id); p != instPending_.end() && p->second != pos) {
    pos = p->second;
    prefix = ">";
  }
  return {it->name, pos < 0 ? std::string("-") : prefix + soundName(*it, steps[static_cast<std::size_t>(pos)])};
}

void MidiView::browseSelectedSound(int delta) {
  const auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
  const auto steps = soundSteps(*it);
  if (steps.empty()) return;
  int pos = soundPosition(*it, steps);
  if (auto p = instPending_.find(it->id); p != instPending_.end()) pos = p->second;
  instPending_[it->id] = std::clamp((pos < 0 ? 0 : pos) + delta, 0, static_cast<int>(steps.size()) - 1);
}

void MidiView::loadSelectedSound() {
  const auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) return;
  if (auto p = instPending_.find(it->id); p != instPending_.end()) {
    const auto steps = soundSteps(*it);
    if (p->second >= 0 && p->second < static_cast<int>(steps.size())) setSound(*it, steps[static_cast<std::size_t>(p->second)]);
    instPending_.erase(p);
  }
}

std::string MidiView::controllerTag(const midi::PortRef& port) const {
  if (port.name.starts_with("X-Touch")) return "X-Touch driver";
  if (port.name.starts_with("KeyLab mkII") && port.name.ends_with("DAW")) return "Mackie Control driver";
  if (const auto* p = midi::controllerFor(controllers_, port.name)) return std::format("{} profile", p->shortName);
  return {};
}

void MidiView::drawSupportedControllers(const std::vector<std::string>& connectedSurfaces) {
  // One row each: connected light, name, what Tormix has for it.
  struct Known {
    std::string name, kind, what;
    bool connected;
    bool checked;
  };
  std::vector<Known> known;
  for (const auto& m : surface::kSurfaceModels)
    known.push_back({std::string(m.name), "Built-in driver", "Mackie Control: faders, encoders, buttons, lights",
                     std::ranges::contains(connectedSurfaces, std::string(m.id)), true});
  for (const auto& p : controllers_) {
    const bool on = std::ranges::any_of(engine_.inputs(), [&](const midi::PortInfo& i) { return std::ranges::contains(p.ports, i.ref.name); });
    known.push_back({std::format("{} {}", p.maker, p.name), p.builtIn ? "Built-in profile" : "Your profile",
                     std::format("{} controls named{}{}", p.controls.size(), p.suggest.empty() ? "" : ", suggested commands",
                                 p.rgbSysex.empty() && std::ranges::none_of(p.controls, [](const auto& c) { return !c.light.empty(); }) ? "" : ", lights"),
                     on, p.verified});
  }
  // On the page: only what is connected now (a handful); all that Tormix knows behind a
  // searchable dropdown, however many there are.
  auto row = [](const Known& k) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(k.name.c_str());
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kBrandElectric), "%s", k.kind.c_str());
  };
  const bool anyConnected = std::ranges::any_of(known, &Known::connected);
  if (anyConnected && ImGui::BeginTable("##connected", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
    for (const auto& k : known)
      if (k.connected) row(k);
    ImGui::EndTable();
  }
  if (!anyConnected) ImGui::TextDisabled("None of the controllers Tormix knows is connected");
  if (ImGui::Button(std::format("All supported controllers ({})", known.size()).c_str())) {
    supportedSearch_.fill('\0');
    ImGui::OpenPopup("##supported");
  }
  Toolbar::popupBelowItem();
  ImGui::SetNextWindowSizeConstraints(ImVec2(560, 0), ImVec2(720, 420));
  if (ImGui::BeginPopup("##supported")) {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##find", "Search maker or model", supportedSearch_.data(), supportedSearch_.size());
    std::string want = supportedSearch_.data();
    for (auto& c : want) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ImGui::BeginTable("##all", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY,
                          ImVec2(0, std::min(360.0f, ImGui::GetFrameHeightWithSpacing() * static_cast<float>(known.size() + 1))))) {
      for (const auto& k : known) {
        std::string name = k.name;
        for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (want.empty() || name.contains(want)) row(k);
      }
      ImGui::EndTable();
    }
    ImGui::EndPopup();
  }
}

bool MidiView::midiCommandOn(std::string_view command) const {
  const auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  const bool sel = it != rig_.tracks.end();
  if (command == "playmode.toggle") return rig_.playMode == midi::Rig::PlayMode::Selected;
  if (command == "track.mute") return sel && it->mute;
  if (command == "track.solo") return sel && it->solo;
  if (command == "panel.rack") return showRack_;
  if (command == "panel.keyboard") return showKeyboard_;
  if (command == "panel.track") return showInspector_;
  return false;
}

namespace {
// The output that goes with an input of the same name (a controller's port pair).
std::optional<midi::PortRef> outputFor(const std::vector<midi::PortInfo>& outs, const midi::PortRef& in) {
  for (const auto& o : outs)
    if (o.ref.name == in.name) return o.ref;
  return std::nullopt;
}
}  // namespace

void MidiView::updateLights() {
  std::set<std::string> wanted;
  for (const auto& t : rig_.triggers) {
    if (t.with) continue;  // the button's light shows its plain command
    const auto* c = midi::controlFor(controllers_, t);
    const auto* p = midi::controllerFor(controllers_, t.port.name);
    if (!c || !p || c->light.empty()) continue;
    const auto out = outputFor(engine_.outputs(), t.port);
    if (!out) continue;
    const auto key = std::format("{}/{}/{}/{}", t.port.name, static_cast<int>(t.kind), t.channel, t.number);
    wanted.insert(key);
    const bool on = commandIsOn ? commandIsOn(t.command) : midiCommandOn(t.command);
    const auto level = on ? midi::Light::On : midi::Light::Dim;
    auto& l = lit_[key];
    if (l.level == level && l.out == *out) continue;
    // Pads in the logo's colours: blue, orange when on.
    if (auto m = midi::lightMessage(*p, *c, level, on ? 0xFFB547u : 0x4FC3FFu); m && engine_.sendTo(*out, *m)) l = {*out, t, level};
  }
  // Pad bank buttons: the chosen bank's lit (A and E share a button), the others dim.
  for (const auto& p : engine_.inputs()) {
    const auto* prof = midi::controllerFor(controllers_, p.ref.name);
    if (!prof || !prof->padBanks) continue;
    const auto out = outputFor(engine_.outputs(), p.ref);
    if (!out) continue;
    const auto& names = prof->padBanks->buttons;
    const int bank = engine_.padBank(p.ref.name);
    for (std::size_t i = 0; i < names.size(); ++i) {
      const auto c = std::ranges::find(prof->controls, names[i], &midi::ControllerControl::name);
      if (c == prof->controls.end() || c->light.empty()) continue;
      const auto key = std::format("{}/bank/{}", p.ref.name, i);
      wanted.insert(key);
      const auto level = static_cast<std::size_t>(bank) % names.size() == i ? midi::Light::On : midi::Light::Dim;
      auto& l = lit_[key];
      if (l.level == level && l.out == *out) continue;
      if (auto m = midi::lightMessage(*prof, *c, level, 0); m && engine_.sendTo(*out, *m))
        l = {*out, {{}, p.ref, c->message, c->channel, c->number, {}}, level};
    }
  }
  // Lights for commands no longer learned: off.
  for (auto it = lit_.begin(); it != lit_.end();) {
    if (wanted.contains(it->first)) {
      ++it;
      continue;
    }
    const auto* c = midi::controlFor(controllers_, it->second.trigger);
    const auto* p = midi::controllerFor(controllers_, it->second.trigger.port.name);
    if (c && p)
      if (auto m = midi::lightMessage(*p, *c, midi::Light::Off, 0)) engine_.sendTo(it->second.out, *m);
    it = lit_.erase(it);
  }
}

void MidiView::lightsOff() {
  for (const auto& [key, l] : lit_) {
    const auto* c = midi::controlFor(controllers_, l.trigger);
    const auto* p = midi::controllerFor(controllers_, l.trigger.port.name);
    if (c && p)
      if (auto m = midi::lightMessage(*p, *c, midi::Light::Off, 0)) engine_.sendTo(l.out, *m);
  }
  lit_.clear();
}

void MidiView::updateScreens() {
  if (paused_) {  // a DAW has the devices (the MPC software draws on its own screen)
    screens_.clear();
    return;
  }
  std::set<std::string> present;
  std::optional<midi::Bitmap> frame;  // the same picture for every screen
  const auto now = std::chrono::steady_clock::now();
  for (const auto& o : engine_.outputs()) {
    const auto* p = midi::controllerFor(controllers_, o.ref.name);
    if (!p || p->screen != "mpc") continue;
    present.insert(o.ref.name);
    auto& s = screens_[o.ref.name];
    if (s.out != o.ref) s = {o.ref, {}, {}};
    if (now < s.nextAt) continue;
    if (!frame && screenOverride_) frame = drawNowPlaying(*screenOverride_, midi::mpc::kWidth, midi::mpc::kHeight);
    if (!frame) {
      NowPlaying n;
      const int cur = rig_.currentPerformance;
      if (cur >= 0 && cur < static_cast<int>(rig_.performances.size()))
        n.performance = std::format("{:02} {}{}", (cur + 1) % 100, rig_.performances[static_cast<std::size_t>(cur)].name,
                                    rig_.performanceModified() ? "*" : "");
      std::tie(n.track, n.sound) = selectedSound();
      n.hasSounds = !n.sound.empty();
      frame = drawNowPlaying(n, midi::mpc::kWidth, midi::mpc::kHeight);
    }
    const auto msgs = midi::mpc::frameMessages(*frame, s.shown.width ? &s.shown : nullptr);
    if (msgs.empty()) continue;
    bool sent = true;
    for (const auto& m : msgs) sent = engine_.sendTo(o.ref, m) && sent;
    if (sent) s.shown = *frame;
    s.nextAt = now + kScreenInterval;
  }
  std::erase_if(screens_, [&](const auto& kv) { return !present.contains(kv.first); });
}

void MidiView::screensOff() {
  const midi::Bitmap black(midi::mpc::kWidth, midi::mpc::kHeight, 0);
  for (const auto& [name, s] : screens_)
    for (const auto& m : midi::mpc::frameMessages(black, s.shown.width ? &s.shown : nullptr)) engine_.sendTo(s.out, m);
  screens_.clear();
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

void MidiView::drawControllerProfiles() {
  // Controllers with a profile among the connected inputs.
  std::vector<std::pair<const midi::ControllerProfile*, midi::PortRef>> found;
  for (const auto& p : engine_.inputs())
    if (const auto* prof = midi::controllerFor(controllers_, p.ref.name)) found.emplace_back(prof, p.ref);
  for (const auto& [prof, ref] : found) {
    std::size_t named = 0;
    for (const auto& q : controllers_)
      if (std::ranges::contains(q.ports, ref.name)) named += q.controls.size();
    ImGui::TextUnformatted(std::format("{} {}", prof->maker, prof->name).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%zu controls named", named);
    if (!prof->verified) {
      ImGui::SameLine();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "not checked on a unit yet");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", prof->source.c_str());
    }
    if (!prof->suggest.empty()) {
      ImGui::SameLine();
      ImGui::PushID(prof->id.c_str());
      if (ImGui::SmallButton("Use its suggested commands")) useSuggested(*prof, ref);
      if (ImGui::IsItemHovered()) {
        std::string tip = "Learns these; a command already on another device (a pedal) keeps it:";
        for (const auto& [control, command, with] : prof->suggest) {
          std::string label = command;
          for (const auto& info : surface::kCommands)
            if (info.id == command) label = std::string(info.label);
          tip += std::format("\n  {}{}: {}", with.empty() ? "" : with + " + ", control, label);
        }
        ImGui::SetTooltip("%s", tip.c_str());
      }
      ImGui::PopID();
    }
  }
  if (found.empty()) ImGui::TextDisabled("No controller with a profile is connected");
  if (ImGui::Button("Name its controls...")) {
    naming_ = true;
    namingControl_.reset();
    ImGui::OpenPopup("Name a controller's controls");
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Press each control on a MIDI controller and give it a name:\nlearned commands then show it (\"MPC: Play\")");

  ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_Appearing);
  if (ImGui::BeginPopupModal("Name a controller's controls", &naming_, ImGuiWindowFlags_AlwaysAutoResize)) {
    // Which input.
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Controller");
    ImGui::SameLine(110);
    ImGui::SetNextItemWidth(360);
    if (ImGui::BeginCombo("##ctlport", namingPort_.name.empty() ? "Choose its input" : rig_.displayName(midi::Direction::In, namingPort_).c_str())) {
      for (const auto& p : engine_.inputs())
        if (ImGui::Selectable(rig_.displayName(midi::Direction::In, p.ref).c_str(), p.ref == namingPort_)) {
          namingPort_ = p.ref;
          namingControl_.reset();
          engine_.setLearning(true);
        }
      ImGui::EndCombo();
    }
    if (!namingPort_.name.empty()) {
      // The control pressed (only from this input; others are ignored).
      if (!namingControl_) {
        if (auto got = engine_.takeLearned()) {
          if (got->port == namingPort_) {
            namingControl_ = got;
            const auto* known = midi::controlFor(controllers_, *got);
            namingName_.fill('\0');
            namingGroup_.fill('\0');
            if (known) {
              std::copy_n(known->name.begin(), std::min(known->name.size(), namingName_.size() - 1), namingName_.begin());
              std::copy_n(known->group.begin(), std::min(known->group.size(), namingGroup_.size() - 1), namingGroup_.begin());
              namingKind_ = static_cast<int>(known->kind);
            }
          } else {
            engine_.setLearning(true);
          }
        }
      }
      ImGui::Dummy(ImVec2(0, 6));
      if (!namingControl_) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kBrandElectric), "Press a button, pad or knob on it...");
      } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("It sends");
        ImGui::SameLine(110);
        ImGui::TextUnformatted(midi::triggerText(*namingControl_, "").c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Name");
        ImGui::SameLine(110);
        ImGui::SetNextItemWidth(220);
        if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputTextWithHint("##ctlname", "e.g. Play, Pad 1", namingName_.data(), namingName_.size(),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        static constexpr std::array kKindNames{"Button", "Pad", "Knob", "Encoder", "Fader", "Strip"};
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("##ctlkind", &namingKind_, kKindNames.data(), static_cast<int>(kKindNames.size()));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Group");
        ImGui::SameLine(110);
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("##ctlgroup", "e.g. Transport", namingGroup_.data(), namingGroup_.size());
        ImGui::BeginDisabled(!namingName_[0]);
        if (ImGui::Button("Save, next control", ImVec2(180, 0)) || (enter && namingName_[0])) saveControlName();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Skip")) {
          namingControl_.reset();
          engine_.setLearning(true);
        }
      }
    }
    ImGui::Dummy(ImVec2(0, 6));
    if (ImGui::Button("Done", ImVec2(120, 0))) {
      naming_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  if (!naming_ && (namingControl_ || !namingPort_.name.empty())) {  // closed: stop listening
    engine_.setLearning(false);
    namingControl_.reset();
    namingPort_ = {};
  }
}

void MidiView::openSelectedInstrument() {
  auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end() || it->out.isPort()) return;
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
  if (!rig_.performanceModified()) return;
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
          s.knobText = panText(t.pan);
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
        int pos = soundPosition(t, steps);
        std::string prefix;
        if (auto it = instPending_.find(t.id); it != instPending_.end() && it->second != pos) {
          pos = it->second;
          prefix = ">";  // turned to, push to load
        }
        s.knob = steps.size() > 1 && pos >= 0 ? static_cast<float>(pos) / static_cast<float>(steps.size() - 1) : 0.0f;
        s.knobText = pos < 0 ? "-" : prefix + soundName(t, steps[static_cast<std::size_t>(pos)]);
        break;
      }
      case M::Plugin:
        s.knob = static_cast<float>(t.velCurve + 100) / 200.0f;
        s.knobCentred = true;
        s.knobText = t.velCurve == 0 ? "Linear" : t.velCurve > 0 ? std::format("Soft{}", t.velCurve) : std::format("Hard{}", -t.velCurve);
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
        case M::Inst: {
          const auto steps = soundSteps(t);
          if (steps.empty()) break;
          int pos = soundPosition(t, steps);
          if (auto pit = instPending_.find(t.id); pit != instPending_.end()) pos = pit->second;
          pos = std::clamp((pos < 0 ? 0 : pos) + a.delta, 0, static_cast<int>(steps.size()) - 1);
          if (instLoadOnPush_) {
            instPending_[t.id] = pos;
          } else {
            setSound(t, steps[static_cast<std::size_t>(pos)]);
          }
          break;
        }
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
          if (auto pit = instPending_.find(t.id); pit != instPending_.end()) {
            const auto steps = soundSteps(t);
            if (pit->second >= 0 && pit->second < static_cast<int>(steps.size())) setSound(t, steps[static_cast<std::size_t>(pit->second)]);
            instPending_.erase(pit);
          }
          break;
        default: break;
      }
      break;
    default: break;
  }
}

void MidiView::drawBody(float height) {
  // Keep a valid selection: the shown track is one of the selected ones.
  std::erase_if(rig_.selected, [&](const std::string& id) { return !rig_.track(id); });
  if (!rig_.tracks.empty() && !std::ranges::contains(rig_.tracks, selected_, &midi::Track::id))
    selected_ = rig_.selected.empty() ? rig_.tracks.front().id : rig_.selected.front();
  if (!selected_.empty() && rig_.track(selected_) && !std::ranges::contains(rig_.selected, selected_)) {
    rig_.selected = {selected_};
    changed();
  }
  if (showInspector_) {
    drawInspector(height);
    ImGui::SameLine();
  }
  const float kbH = showKeyboard_ ? keyboardHeight() : 0.0f;
  // The rack takes the right edge; strips and keyboard the rest.
  const float rackW = showRack_ ? std::round(ImGui::GetFrameHeight() * 13.0f) : 0.0f;
  const float mainW = ImGui::GetContentRegionAvail().x - (showRack_ ? rackW + ImGui::GetStyle().ItemSpacing.x : 0.0f);
  ImGui::BeginChild("##midimain", ImVec2(mainW, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::BeginGroup();
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::BeginChild("##midistrips", ImVec2(0, height - kbH), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_HorizontalScrollbar);
  ImGui::PopStyleColor();
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  const std::size_t count = rig_.tracks.size();
  for (std::size_t i = 0; i < count; ++i) {
    drawTrack(rig_.tracks[i], i, count, stripH);
    ImGui::SameLine();
  }
  drawAddStrip(stripH);
  ui::frameWindow();
  ImGui::EndChild();
  if (showKeyboard_) drawKeyboard(kbH - ImGui::GetStyle().ItemSpacing.y);
  ImGui::EndGroup();
  ImGui::EndChild();
  if (showRack_) {
    ImGui::SameLine();
    const auto r = soft_.drawRack(rig_, audioTarget_, rackW, height);
    if (r.remove) removeSoftInstrument(*r.remove);
    if (r.add) showAddSoft_ = true;
    if (r.changed) changed();
  }

  // Structural edits, now that no strip holds a reference.
  if (pendingOp_ != Op::None && pendingIndex_ < rig_.tracks.size()) {
    auto& tracks = rig_.tracks;
    const auto i = pendingIndex_;
    switch (pendingOp_) {
      case Op::Duplicate: {
        auto copy = tracks[i];
        copy.id = newId(rig_);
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
  commit();
}

// ---- Shared keyboard --------------------------------------------------------------
// 88 keys (A0..C8) with one bar per track above it showing the keys the track plays.
// Drag a bar's ends to set the key range; drag past the keyboard's end for "all keys".

namespace {

constexpr int kFirstKey = 21;   // A0
constexpr int kLastKey = 108;   // C8
constexpr float kBarRow = 15.0f;
constexpr float kKeysH = 46.0f;
constexpr int kMaxBarRows = 6;  // more tracks scroll

bool isBlack(int n) {
  const int k = n % 12;
  return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
}

int whiteIndex(int n) {  // white keys below n, from A0
  int i = 0;
  for (int k = kFirstKey; k < n; ++k)
    if (!isBlack(k)) ++i;
  return i;
}

struct KeyGeom {
  float x0, w;  // keyboard left, width
  float ww() const { return w / 52.0f; }  // 52 white keys
  // Left and right edge of a key.
  float left(int n) const {
    n = std::clamp(n, kFirstKey, kLastKey);
    const float b = x0 + static_cast<float>(whiteIndex(n)) * ww();
    return isBlack(n) ? b - ww() * 0.3f : b;
  }
  float right(int n) const {
    n = std::clamp(n, kFirstKey, kLastKey);
    return isBlack(n) ? left(n) + ww() * 0.6f : left(n) + ww();
  }
  // The key under x on the white-key row (black keys are picked on the upper part).
  int noteAt(float x, bool upper) const {
    if (x < x0) return 0;
    if (x >= x0 + w) return 127;
    if (upper)
      for (int n = kFirstKey; n <= kLastKey; ++n)
        if (isBlack(n) && x >= left(n) && x < right(n)) return n;
    const int wi = std::clamp(static_cast<int>((x - x0) / ww()), 0, 51);
    int i = 0;
    for (int n = kFirstKey; n <= kLastKey; ++n)
      if (!isBlack(n) && i++ == wi) return n;
    return kLastKey;
  }
};

}  // namespace

float MidiView::keyboardHeight() const {
  const int rows = std::clamp(static_cast<int>(rig_.tracks.size()), 1, kMaxBarRows);
  const auto& st = ImGui::GetStyle();
  return static_cast<float>(rows) * (kBarRow + st.ItemSpacing.y) + kKeysH + ImGui::GetTextLineHeightWithSpacing() +
         2 * st.WindowPadding.y + 2 * st.ItemSpacing.y;
}

void MidiView::drawKeyboard(float height) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::BeginChild("##keyboard", ImVec2(0, height), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
  ImGui::PopStyleColor();
  caption("KEY RANGES");
  const float pad = 4.0f;
  KeyGeom g{ImGui::GetCursorScreenPos().x + pad, ImGui::GetContentRegionAvail().x - 2 * pad};
  const float barsH = ImGui::GetContentRegionAvail().y - kKeysH;

  // Bars, one row per track (scrolls when there are many).
  ImGui::BeginChild("##bars", ImVec2(0, barsH), ImGuiChildFlags_None);
  auto* dl = ImGui::GetWindowDrawList();
  for (std::size_t i = 0; i < rig_.tracks.size(); ++i) {
    auto& t = rig_.tracks[i];
    ImGui::PushID(t.id.c_str());
    const ImVec2 rp = ImGui::GetCursorScreenPos();
    const float y0 = rp.y + 1, y1 = rp.y + kBarRow - 2;
    const bool plays = rig_.plays(t);
    ImU32 col = stripColors(parseRgb(t.color), kTrackFallback, false).header;
    if (!plays) col = (col & 0x00FFFFFF) | (80u << IM_COL32_A_SHIFT);
    const float bx0 = g.left(t.lowNote), bx1 = g.right(t.highNote);
    // Faint guide for the whole row, then the bar; open ends get an arrow.
    dl->AddRectFilled(ImVec2(g.x0, y0), ImVec2(g.x0 + g.w, y1), theme::kKeybarGuide, 2.0f);
    dl->AddRectFilled(ImVec2(bx0, y0), ImVec2(bx1, y1), col, 3.0f);
    if (std::ranges::contains(rig_.selected, t.id)) dl->AddRect(ImVec2(bx0 - 1, y0 - 1), ImVec2(bx1 + 1, y1 + 1), theme::kSelectPrimary, 3.0f, 0, 1.5f);
    const float ah = (y1 - y0) * 0.5f;
    const ImU32 txt = plays ? theme::kKeybarText : theme::kKeybarTextDim;
    if (t.lowNote < kFirstKey)
      dl->AddTriangleFilled(ImVec2(bx0 - 5, y0 + ah), ImVec2(bx0, y0), ImVec2(bx0, y1), col);
    if (t.highNote > kLastKey)
      dl->AddTriangleFilled(ImVec2(bx1 + 5, y0 + ah), ImVec2(bx1, y0), ImVec2(bx1, y1), col);
    const std::string label =
        std::format("{}  {} to {}", t.name, midi::noteName(t.lowNote), midi::noteName(t.highNote));
    dl->PushClipRect(ImVec2(bx0, y0), ImVec2(bx1, y1), true);
    dl->AddText(ImVec2(bx0 + 4, y0 + (y1 - y0 - ImGui::GetFontSize()) * 0.5f), txt, label.c_str());
    dl->PopClipRect();

    // Grab handles at both ends.
    const float hw = 7.0f;
    auto handle = [&](const char* id, float x, int& note, bool low) {
      ImGui::SetCursorScreenPos(ImVec2(x - hw * 0.5f, y0));
      ImGui::InvisibleButton(id, ImVec2(hw, y1 - y0));
      if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
        ImGui::SetTooltip("%s: %s\nDrag to change; past the end of the keyboard = all keys", low ? "Lowest key" : "Highest key",
                          midi::noteName(note).c_str());
      if (ImGui::IsItemActivated() && selected_ != t.id) selectTrack(t.id, false);
      if (ImGui::IsItemActive()) {
        int n = g.noteAt(ImGui::GetIO().MousePos.x, false);
        n = low ? std::min(n, t.highNote) : std::max(n, t.lowNote);
        if (n != note) {
          note = n;
          changed();
        }
        ImGui::SetTooltip("%s", midi::noteName(note).c_str());
      }
    };
    handle("##lo", bx0, t.lowNote, true);
    handle("##hi", bx1, t.highNote, false);
    ImGui::SetCursorScreenPos(ImVec2(bx0 + hw * 0.5f, y0));
    if (bx1 - bx0 > hw) {
      ImGui::InvisibleButton("##bar", ImVec2(bx1 - bx0 - hw, y1 - y0));
      if (ImGui::IsItemClicked()) selectTrack(t.id, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper);
    }
    ImGui::SetCursorScreenPos(rp);
    ImGui::Dummy(ImVec2(g.w, kBarRow));
    ImGui::PopID();
  }
  ImGui::EndChild();

  // The keys. Each key is tinted with the colours of the tracks that play it, so layers show.
  ImGui::SetCursorScreenPos(ImVec2(g.x0, ImGui::GetCursorScreenPos().y));
  const ImVec2 kp = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##keys", ImVec2(g.w, kKeysH));
  const bool hovered = ImGui::IsItemHovered();
  dl = ImGui::GetWindowDrawList();
  const float ky0 = kp.y, ky1 = kp.y + kKeysH, blackH = kKeysH * 0.6f;
  auto tracksOn = [&](int n) {
    std::vector<ImU32> cols;
    for (const auto& t : rig_.tracks)
      if (rig_.plays(t) && n >= t.lowNote && n <= t.highNote)
        cols.push_back(stripColors(parseRgb(t.color), kTrackFallback, false).header);
    return cols;
  };
  auto tintStripes = [&](ImVec2 a, ImVec2 b, const std::vector<ImU32>& cols, int alpha) {
    // A thin stripe per playing track along the bottom of the key.
    const float sh = std::min(5.0f, (b.y - a.y) / 6.0f);
    for (std::size_t c = 0; c < cols.size() && c < 4; ++c) {
      const float y = b.y - static_cast<float>(c + 1) * sh;
      dl->AddRectFilled(ImVec2(a.x + 1, y), ImVec2(b.x - 1, y + sh - 1),
                        (cols[c] & 0x00FFFFFF) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT));
    }
  };
  for (int n = kFirstKey; n <= kLastKey; ++n) {
    if (isBlack(n)) continue;
    const ImVec2 a(g.left(n), ky0), b(g.right(n), ky1);
    dl->AddRectFilled(a, b, theme::kKeyWhite, 2.0f);
    dl->AddRect(a, b, theme::kKeyOutline, 2.0f);
    tintStripes(a, b, tracksOn(n), 255);
    if (n % 12 == 0) {
      const std::string c = midi::noteName(n);
      const float tw = ImGui::CalcTextSize(c.c_str()).x;
      if (tw < b.x - a.x + 6)
        dl->AddText(ImVec2(a.x + (b.x - a.x - tw) * 0.5f, b.y - ImGui::GetFontSize() - 7), theme::kKeyLabel,
                    c.c_str());
    }
  }
  for (int n = kFirstKey; n <= kLastKey; ++n) {
    if (!isBlack(n)) continue;
    const ImVec2 a(g.left(n), ky0), b(g.right(n), ky0 + blackH);
    dl->AddRectFilled(a, b, theme::kKeyBlack, 2.0f);
    tintStripes(a, b, tracksOn(n), 220);
  }
  // Click a key: it plays (through the tracks, like the keyboard), softer near the top of the
  // key, louder near the bottom; drag for a glissando. Shift-drag: the selected track's range.
  {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const bool onBlack = m.y < ky0 + blackH;
    const int n = std::clamp(g.noteAt(m.x, onBlack), kFirstKey, kLastKey);
    auto velocity = [&] {
      const float keyBottom = onBlack ? ky0 + blackH : ky1;
      const float f = std::clamp((m.y - ky0) / (keyBottom - ky0), 0.0f, 1.0f);
      return std::clamp(static_cast<int>(std::lround(30.0f + 97.0f * f)), 1, 127);
    };
    auto sel = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
    if (ImGui::IsItemActivated()) {
      if (ImGui::GetIO().KeyShift && sel != rig_.tracks.end()) {
        dragFrom_ = n;  // setting a range
        if (learn_.track == sel->id) learn_ = {};
      } else {
        screenNote_ = n;
        engine_.playFromScreen(midi::Message::noteOn(1, n, velocity()));
      }
    }
    if (ImGui::IsItemActive() && dragFrom_ >= 0 && sel != rig_.tracks.end()) {
      const int lo = std::min(dragFrom_, n), hi = std::max(dragFrom_, n);
      if (lo != sel->lowNote || hi != sel->highNote) {
        sel->lowNote = lo;
        sel->highNote = hi;
        splitMode_.insert(sel->id);
        changed();
      }
    }
    if (ImGui::IsItemActive() && screenNote_ >= 0 && n != screenNote_) {  // a glissando
      engine_.playFromScreen(midi::Message::noteOff(1, screenNote_, 0));
      screenNote_ = n;
      engine_.playFromScreen(midi::Message::noteOn(1, n, velocity()));
    }
    if (ImGui::IsItemDeactivated()) {
      dragFrom_ = -1;
      if (screenNote_ >= 0) engine_.playFromScreen(midi::Message::noteOff(1, screenNote_, 0));
      screenNote_ = -1;
    }
    keyboardFrame_ = ImGui::GetFrameCount();
    if (screenNote_ >= 0) {  // the key being played, lit
      const ImVec2 a(g.left(screenNote_), ky0), b(g.right(screenNote_), isBlack(screenNote_) ? ky0 + blackH : ky1);
      dl->AddRectFilled(a, b, (theme::kBrandElectric & 0x00FFFFFF) | 0x66000000u, 2.0f);
    }
  }
  if (learn_.first >= kFirstKey && learn_.first <= kLastKey) {  // first key of a range being played
    const int n = learn_.first;
    const ImVec2 a(g.left(n), ky0), b(g.right(n), isBlack(n) ? ky0 + blackH : ky1);
    dl->AddRect(a, b, theme::kLearn, 2.0f, 0, 2.5f);
  }
  if (hovered && dragFrom_ < 0) {
    const ImVec2 m = ImGui::GetIO().MousePos;
    const int n = g.noteAt(m.x, m.y < ky0 + blackH);
    std::string tip = std::format("{} (note {})\nClick to play  |  Shift-drag to set the selected track's range", midi::noteName(n), n);
    for (const auto& t : rig_.tracks)
      if (rig_.plays(t) && n >= t.lowNote && n <= t.highNote) {
        const int out = n + t.transpose;
        tip += out == n ? std::format("\n{}", t.name)
                        : (out < 0 || out > 127) ? std::format("\n{}: transposed out of range", t.name)
                                                 : std::format("\n{}: plays {}", t.name, midi::noteName(out));
      }
    ImGui::SetTooltip("%s", tip.c_str());
  }
  ui::frameWindow();
  ImGui::EndChild();
}

void MidiView::portLabel(midi::Direction d, const midi::PortRef& ref, bool isConnected, const std::string& extraTip) {
  const std::string shown = rig_.displayName(d, ref);
  const std::string text = fitText(shown, ImGui::GetContentRegionAvail().x);
  if (!isConnected) ImGui::TextDisabled("%s", text.c_str());
  else ImGui::TextUnformatted(text.c_str());
  if (ImGui::IsItemHovered()) {
    std::string tip = shown;
    if (shown != ref.label()) tip += std::format("\nPort: {}", ref.label());
    if (!isConnected) tip += "\n(not connected)";
    tip += extraTip;
    tip += "\nRight-click to name it after the instrument";
    ImGui::SetTooltip("%s", tip.c_str());
  }
  if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
    portNameEdit_.fill('\0');
    const auto current = rig_.portName(d, ref);
    std::copy_n(current.begin(), std::min(current.size(), portNameEdit_.size() - 1), portNameEdit_.begin());
    ImGui::OpenPopup("##portname");
  }
  if (ImGui::BeginPopup("##portname")) {
    ImGui::TextDisabled("%s %s", d == midi::Direction::In ? "Input" : "Output", ref.label().c_str());
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(220);
    const bool enter = ImGui::InputTextWithHint("##name", "Instrument name, e.g. U-110", portNameEdit_.data(),
                                                portNameEdit_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter || ImGui::IsItemDeactivatedAfterEdit()) {
      rig_.setPortName(d, ref, portNameEdit_.data());
      changed();
      if (enter) ImGui::CloseCurrentPopup();
    }
    if (!rig_.portName(d, ref).empty() && ImGui::Button("Use the port's own name")) {
      rig_.setPortName(d, ref, "");
      changed();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void MidiView::drawInspector(float height) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::kSurfacePanel);
  ImGui::BeginChild("##inspector", ImVec2(kInspectorWidth, height), ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PopStyleColor();
  ImGui::SetWindowFontScale(settingsScale_);
  auto it = std::ranges::find(rig_.tracks, selected_, &midi::Track::id);
  if (it == rig_.tracks.end()) {
    caption("TRACK SETTINGS");
    ImGui::TextDisabled("%s", rig_.tracks.empty() ? "Add a track to start" : "Click a track to edit it");
  } else {
    // Leave room for the scrollbar whether it shows or not: with a width that changed when
    // it appears, opening a tall section made the layout flip back and forth every frame.
    const auto& st = ImGui::GetStyle();
    // The track's own colour down the panel's left edge: which track this is, at a glance.
    {
      const auto colors = stripColors(parseRgb(it->color), kTrackFallback, false);
      const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
      // Inside the dock's frame, following it round its corners and a little along the top
      // and bottom.
      constexpr float kIn = 4.75f, kThick = 2.5f, kTail = 26.0f;
      constexpr float kPi = std::numbers::pi_v<float>;
      const float r = std::max(3.0f, theme::kRadiusPanel * 0.75f);
      const float x = wp.x + kIn, top = wp.y + kIn, bottom = wp.y + ws.y - kIn;
      auto* dl = ImGui::GetWindowDrawList();
      dl->PathArcTo(ImVec2(x + r, top + r), r, -kPi * 0.5f, -kPi, 12);
      dl->PathArcTo(ImVec2(x + r, bottom - r), r, kPi, kPi * 0.5f, 12);
      dl->PathStroke(colors.header, ImDrawFlags_None, kThick);
      // The ends thin out to nothing, straight along the border and tapering on the inside.
      const float h = kThick * 0.5f, x0 = x + r - 0.5f, x1 = x + r + kTail;
      const ImVec2 topTail[] = {ImVec2(x0, top - h), ImVec2(x1, top - h), ImVec2(x0, top + h)};
      const ImVec2 bottomTail[] = {ImVec2(x0, bottom - h), ImVec2(x1, bottom + h), ImVec2(x0, bottom + h)};
      // Antialiased, then faded out along their length too, so they end smoothly.
      const int first = dl->VtxBuffer.Size;
      dl->AddConvexPolyFilled(topTail, 3, colors.header);
      dl->AddConvexPolyFilled(bottomTail, 3, colors.header);
      for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        auto& v = dl->VtxBuffer[i];
        const float t = std::clamp((v.pos.x - x0) / (x1 - x0), 0.0f, 1.0f);
        const float fade = (1.0f - t) * (1.0f - t);
        const auto alpha = static_cast<ImU32>(static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 0xFF) * fade);
        v.col = (v.col & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
      }
    }
    drawTrackSettings(*it, kInspectorWidth - 2 * st.WindowPadding.x - st.ScrollbarSize - 2 * st.ChildBorderSize);
  }
  ui::frameWindow();
  ImGui::EndChild();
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
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::ofstream out(dir / (profile.id + ".json"), std::ios::trunc);
    if (!out) return std::format("Can't save {} in {}", profile.name, dir.string());
    out << midi::profileToJson(profile);
  }
  const auto count = profile.patches.size() + profile.scenes.names.size();
  const auto summary = std::format("Imported {}: {} sounds. Pick it as a track's instrument", profile.name, count);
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

void MidiView::drawInstrumentsWindow() {
  ImGui::SetNextWindowSize(ImVec2(640, 0), ImGuiCond_Appearing);
  if (!ImGui::Begin("Instruments", &showInstruments_, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  // Top: what this is, and adding a device Tormix doesn't know.
  {
    const char* add = "Add a device...";
    const float bw = ImGui::CalcTextSize(add).x + ImGui::GetStyle().FramePadding.x * 2;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Your MIDI devices: their sound lists and channel");
    ImGui::SameLine(right - bw);
    if (ImGui::Button(add)) showAddDevice_ = true;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("A sound list for a device Tormix doesn't know: from a file of your own (CSV, Cubase\n"
                        "script, Cakewalk .ins, MIDNAM), or from Cubase's own lists when Cubase is installed");
  }
  ImGui::Dummy(ImVec2(0, 4));

  // The devices: connected outputs, then ones the rig knows that are switched off now.
  std::vector<midi::PortRef> devices;
  for (const auto& o : engine_.outputs())
    if (!midi::isControlSurfacePort(o.ref.name)) devices.push_back(o.ref);
  auto known = [&](const midi::PortRef& r) {
    if (!r.name.empty() && !midi::isControlSurfacePort(r.name) && !std::ranges::contains(devices, r)) devices.push_back(r);
  };
  for (const auto& n : rig_.portNames)
    if (n.direction == midi::Direction::Out) known(n.port);
  for (const auto& pi : rig_.portInstruments) known(pi.port);
  for (const auto& pc : rig_.portChannels) known(pc.port);

  const float nameW = 170.0f, chW = 96.0f, editW = ui::iconSegmentWidth();
  auto* dl = ImGui::GetWindowDrawList();
  for (const auto& ref : devices) {
    ImGui::PushID(ref.label().c_str());
    const bool on = connected(ref, engine_.outputs());
    const auto name = rig_.displayName(midi::Direction::Out, ref);
    const auto list = rig_.instrumentsFor(ref);
    const bool setUp = rig_.instrumentsSetUp(ref);
    const float rowH = ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + 6.0f;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float fullW = ImGui::GetContentRegionAvail().x;
    const bool focus = instrumentsFocus_ && *instrumentsFocus_ == ref;
    dl->AddRectFilled(top, ImVec2(top.x + fullW, top.y + rowH), focus ? theme::kSurfaceCardHover : theme::kSurfaceCard,
                      theme::kRadiusCard);
    // Name, and the port under it when the user named it (or that it's off).
    ImGui::SetCursorScreenPos(ImVec2(top.x + 10, top.y + 3));
    ImGui::BeginGroup();
    if (on) ImGui::TextUnformatted(fitText(name, nameW - 10).c_str());
    else ImGui::TextDisabled("%s", fitText(name, nameW - 10).c_str());
    const std::string sub = !on ? "not connected" : name != ref.label() ? ref.label() : std::string{};
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextCaption);
    ImGui::TextUnformatted(fitText(sub, nameW - 10).c_str());
    ImGui::PopStyleColor();
    ImGui::EndGroup();

    // Its sound lists, as chips (the first is what new tracks get).
    const float listX = top.x + nameW, listW = fullW - nameW - chW - editW - 24.0f;
    const float chipY = top.y + (rowH - ImGui::GetFrameHeight()) * 0.5f;
    {
      float x = listX;
      const float pad = 7.0f, h = ImGui::GetFrameHeight() - 6.0f;
      std::vector<std::string> chips;
      for (const auto* l : list) chips.push_back(l->name);
      if (chips.empty()) chips.push_back("Numbers only");
      int shown = 0;
      for (const auto& c : chips) {
        const float tw = ImGui::CalcTextSize(c.c_str()).x;
        const int rest = static_cast<int>(chips.size()) - shown - 1;
        const float moreW = rest > 0 ? ImGui::CalcTextSize("+00").x + pad * 2 : 0.0f;
        if (x + tw + pad * 2 + moreW > listX + listW && shown > 0) {
          const auto more = std::format("+{}", static_cast<int>(chips.size()) - shown);
          dl->AddText(ImVec2(x + 2, chipY + 3 + (h - ImGui::GetTextLineHeight()) * 0.5f), theme::kTextMuted, more.c_str());
          break;
        }
        const ImVec2 a(x, chipY + 3), b(x + tw + pad * 2, chipY + 3 + h);
        dl->AddRectFilled(a, b, shown == 0 && setUp ? theme::kControlHover : theme::kControl, h * 0.5f);
        dl->AddText(ImVec2(a.x + pad, a.y + (h - ImGui::GetTextLineHeight()) * 0.5f),
                    setUp ? theme::kText : theme::kTextMuted, c.c_str());
        x = b.x + 4;
        ++shown;
      }
      ImGui::SetCursorScreenPos(ImVec2(listX, chipY));
      ImGui::InvisibleButton("##lists", ImVec2(listW, ImGui::GetFrameHeight()));
      if (ImGui::IsItemHovered()) {
        std::string all;
        for (const auto& c : chips) all += "\n  " + c;
        ImGui::SetTooltip("%s%s\n\nNew tracks to %s start with the first.", setUp ? "Its sound lists:" : "Its sound lists (Tormix's default):",
                          all.c_str(), name.c_str());
      }
    }

    // The channel it listens on.
    {
      ImGui::SetCursorScreenPos(ImVec2(top.x + fullW - chW - editW - 14.0f, chipY));
      int ch = rig_.portChannel(ref);
      const int fromList = list.empty() ? 0 : list.front()->channel;
      const std::string zero = fromList ? std::format("Ch {} (list)", fromList) : std::string("Ch: any");
      if (channelCombo("##ch", &ch, chW, zero.c_str(),
                       fromList ? "The channel its sound list says" : "Not known: new tracks send on the channel played")) {
        rig_.setPortChannel(ref, ch);
        changed();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The MIDI channel %s listens on (its own setting).\nNew tracks to it send on this channel.", name.c_str());
    }

    // Edit: which lists it offers.
    ImGui::SetCursorScreenPos(ImVec2(top.x + fullW - editW - 6.0f, chipY));
    if (ui::iconSegment("##edit", ui::Icon::More, false, kNeutralOn, ui::Seg::Only)) ImGui::OpenPopup("##choose");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose its sound lists");
    if (ImGui::BeginPopup("##choose")) {
      caption(std::format("SOUND LISTS FOR {}", name).c_str());
      std::vector<std::string> ids;
      for (const auto* p : list) ids.push_back(p->id);
      bool edited = false;
      for (const auto* p : rig_.allInstruments()) {
        bool tick = std::ranges::find(ids, p->id) != ids.end();
        if (ImGui::Checkbox(p->name.c_str(), &tick)) {
          if (tick) ids.push_back(p->id);
          else std::erase(ids, p->id);
          edited = true;
        }
      }
      ImGui::Separator();
      if (ImGui::Selectable("Back to the default", false, setUp ? 0 : ImGuiSelectableFlags_Disabled)) {
        rig_.setInstruments(ref, {});
        changed();
      }
      if (edited) {
        // Nothing ticked still counts as set up: numbers only (Generic).
        rig_.setInstruments(ref, ids.empty() ? std::vector<std::string>{""} : ids);
        changed();
      }
      ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + rowH + 4.0f));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::PopID();
  }
  if (devices.empty()) ImGui::TextDisabled("No MIDI devices connected");
  ImGui::Dummy(ImVec2(0, 4));
  ImGui::TextDisabled("Software instruments: in the rack on the MIDI page");
  ImGui::End();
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

void MidiView::drawWindows() {
  drawUnsavedChanges();
  if (showAddSoft_) {
    if (auto si = soft_.drawAddWindow(&showAddSoft_, rig_, audioTarget_)) {
      const auto id = si->id;
      status_ = std::format("{} added: loading...", si->name);
      soft_.openWhenLoaded(id);
      rig_.instruments.push_back(std::move(*si));
      // Asked for from a track's Output: that track plays it now.
      if (auto t = std::ranges::find(rig_.tracks, addSoftFor_, &midi::Track::id); t != rig_.tracks.end()) {
        t->out = midi::Sink::toInstrument(id);
        t->outChannel = 0;
        t->profile.clear();
        t->program = t->bankMsb = t->bankLsb = t->scene = -1;
        if (t->volume < 0) t->volume = 100;
        if (t->pan < 0) t->pan = 64;
      }
      changed();
    }
    if (!showAddSoft_) addSoftFor_.clear();
  }
  if (showInstruments_) drawInstrumentsWindow();
  else instrumentsFocus_.reset();
  if (showAddDevice_) {
    std::vector<std::string> ports;
    for (const auto& o : engine_.outputs())
      if (!midi::isControlSurfacePort(o.ref.name)) ports.push_back(rig_.displayName(midi::Direction::Out, o.ref));
    if (auto r = addDevice_.draw(&showAddDevice_, ports)) importInstrument(std::move(r->profile), r->port);
  }
  sysex_.backupsDir = rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path() / "Backups";
  if (showSysex_)
    sysex_.draw(&showSysex_, engine_,
                [this](midi::Direction d, const midi::PortRef& r) { return rig_.displayName(d, r); });
}

void MidiView::drawMidiSettings() {
  auto* all = const_cast<midi::InputGroup*>(rig_.group(midi::kAllInputs));
  // Connected inputs, then saved members that are not connected now; outputs the same way.
  std::vector<midi::PortRef> ins, outs;
  for (const auto& p : engine_.inputs()) ins.push_back(p.ref);
  if (all)
    for (const auto& m : all->members)
      if (!connected(m, engine_.inputs())) ins.push_back(m);
  for (const auto& p : engine_.outputs()) outs.push_back(p.ref);
  for (const auto& t : rig_.tracks)  // outputs the tracks use but that are not connected now
    if (t.out.isPort() && !t.out.port.name.empty() && !connected(t.out.port, engine_.outputs()) && !std::ranges::contains(outs, t.out.port))
      outs.push_back(t.out.port);

  // One layout for inputs and outputs: light, the port's own name (aligned), a field with the
  // name you give it, and (inputs) the All MIDI In tick last.
  const float cardW = ImGui::GetContentRegionAvail().x;
  const float lightW = ImGui::GetFrameHeight() * 0.7f, tickW = ImGui::GetFrameHeight() + 40.0f;
  float portW = ImGui::CalcTextSize("Port name").x;
  auto withTag = [&](const midi::PortRef& r) {
    const auto tag = controllerTag(r);
    return ImGui::CalcTextSize(r.label().c_str()).x + (tag.empty() ? 0.0f : ImGui::CalcTextSize(tag.c_str()).x * 0.78f + 20.0f);
  };
  for (const auto& r : ins) portW = std::max(portW, withTag(r));
  for (const auto& r : outs) portW = std::max(portW, withTag(r));
  portW += 16.0f;
  const float x0 = ImGui::GetCursorPosX() + kCardPad;  // inside the cards
  const float fieldX = x0 + lightW + 6.0f + portW;
  const float fieldW = std::max(140.0f, cardW - 2 * kCardPad - (fieldX - x0) - tickW - 8.0f);
  auto header = [&](bool tick) {
    ImGui::SetCursorPosX(x0 + lightW + 6.0f);
    ImGui::TextDisabled("Port name");
    ImGui::SameLine(fieldX);
    ImGui::TextDisabled("Label");
    if (tick) {
      ImGui::SameLine(fieldX + fieldW + 8.0f);
      ImGui::TextDisabled("All MIDI In");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ticked inputs make up \"All MIDI In\", the input new tracks listen to");
    }
  };
  auto row = [&](midi::Direction d, const midi::PortRef& ref, bool isConnected, bool* member) {
    const bool in = d == midi::Direction::In;
    ImGui::PushID(((in ? "in" : "out") + ref.label()).c_str());
    ImGui::SetCursorPosX(x0);
    light(in && isConnected && lit("in:" + ref.label(), engine_.inputActivity(ref)), lightW, nullptr);
    ImGui::SameLine(x0 + lightW + 6.0f);
    ImGui::AlignTextToFramePadding();
    if (isConnected) ImGui::TextUnformatted(ref.label().c_str());
    else ImGui::TextDisabled("%s", ref.label().c_str());
    // What Tormix has for it: a small tag after the name, inside the port column.
    if (const auto tag = controllerTag(ref); !tag.empty()) {
      const ImVec2 a = ImGui::GetItemRectMax();
      const ImVec2 ts = ImGui::CalcTextSize(tag.c_str());
      auto* tdl = ImGui::GetWindowDrawList();
      const float h = ts.y * 0.78f + 4.0f, x = a.x + 8.0f, y = ImGui::GetItemRectMin().y + (ImGui::GetItemRectSize().y - h) * 0.5f;
      const float scale = 0.78f;
      tdl->AddRectFilled(ImVec2(x, y), ImVec2(x + ts.x * scale + 10.0f, y + h), theme::kControlHover, h * 0.5f);
      tdl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * scale, ImVec2(x + 5.0f, y + 2.0f), theme::kBrandElectric, tag.c_str());
    }
    if (ImGui::IsItemHovered()) {
      std::string tip = ref.label() + (isConnected ? "" : "\n(not connected)");
      if (in && midi::isControlSurfacePort(ref.name))
        tip += "\nA control port (DAW remote, mixer or control surface):\nleft out of All MIDI In unless you tick it";
      ImGui::SetTooltip("%s", tip.c_str());
    }
    // The name field: follows the rig while not being typed in.
    ImGui::SameLine(fieldX);
    auto& buf = portNameBufs_[(in ? "in/" : "out/") + ref.label()];
    ImGui::SetNextItemWidth(fieldW);
    const bool typing = ImGui::GetActiveID() == ImGui::GetID("##name");
    if (!typing) {  // its label, else the port's own name
      buf.fill('\0');
      const auto current = rig_.portName(d, ref);
      const std::string& shown = current.empty() ? ref.label() : current;
      std::copy_n(shown.begin(), std::min(shown.size(), buf.size() - 1), buf.begin());
    }
    ImGui::InputText("##name", buf.data(), buf.size());
    if (ImGui::IsItemDeactivatedAfterEdit()) {
      // The port's own name (or nothing) means no label of its own.
      const std::string text = buf.data();
      rig_.setPortName(d, ref, text == ref.label() ? std::string{} : text);
      changed();
    }
    if (ImGui::IsItemHovered() && !typing)
      ImGui::SetTooltip("The name tracks and lists show for %s: the instrument on it, e.g. U-110", ref.label().c_str());
    if (member) {
      // Centred under its heading.
      ImGui::SameLine(fieldX + fieldW + 8.0f + (ImGui::CalcTextSize("All MIDI In").x - ImGui::GetFrameHeight()) * 0.5f);
      if (!isConnected) ImGui::BeginDisabled();
      if (ImGui::Checkbox("##all", member) && all) {
        if (*member) all->members.insert(ref);
        else all->members.erase(ref);
        changed();
      }
      if (!isConnected) ImGui::EndDisabled();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(*member ? "Part of All MIDI In: untick to leave it out" : "Tick to add it to All MIDI In");
    }
    ImGui::PopID();
  };

  {
    Card card("midiins", "MIDI inputs", std::format("{} ports", ins.size()), cardW, true, ui::Icon::Midi);
    if (card.open()) {
      header(true);
      for (const auto& ref : ins) {
        bool member = all && all->members.contains(ref);
        row(midi::Direction::In, ref, connected(ref, engine_.inputs()), &member);
      }
      if (ins.empty()) ImGui::TextDisabled("No MIDI inputs connected");
    }
  }
  {
    Card card("midiouts", "MIDI outputs", std::format("{} ports", outs.size()), cardW, true, ui::Icon::Out);
    if (card.open()) {
      header(false);
      for (const auto& ref : outs) row(midi::Direction::Out, ref, connected(ref, engine_.outputs()), nullptr);
      if (outs.empty()) ImGui::TextDisabled("No MIDI outputs connected");
    }
  }

  drawPerformanceSwitch();
  drawClockOut();

  // Labels to and from Cubase (Studio > MIDI Port Setup).
  ImGui::Dummy(ImVec2(0, 8));
  caption("PORT LABELS");
  const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  if (ImGui::Button("Import from Cubase...", ImVec2(half, 0))) ImGui::OpenPopup("##cubaseFrom");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Take the names given in Cubase (Studio > MIDI Port Setup, \"Show As\")");
  Toolbar::popupBelowItem();
  drawCubaseFrom();
  ImGui::SameLine();
  if (ImGui::Button("Export to Cubase...", ImVec2(-FLT_MIN, 0))) ImGui::OpenPopup("##cubaseTo");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Write the names given here into Cubase's MIDI Port Setup");
  Toolbar::popupBelowItem();
  drawCubaseTo();
  commit();  // drawn outside the page: hand edits to the engine now
}

void MidiView::drawControllerOptions() {
  if (ImGui::Checkbox("INST encoder: show the name, push to load", &instLoadOnPush_)) {
    instPending_.clear();
    saveUiPrefs();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Off: turning the encoder changes the sound right away.\nOn: turning shows the sound's name (>Name); pushing the encoder loads it.");
}

void MidiView::drawAudioSettings() {
  if (soft_.drawAudioSettingsPublic(rig_, audioTarget_)) {
    changed();
    commit();
  }
}

void MidiView::setTextScale(float scale) {
  settingsScale_ = std::clamp(scale, 0.6f, 1.4f);
  saveUiPrefs();
}

void MidiView::drawCubaseFrom() {
  if (!ImGui::BeginPopup("##cubaseFrom")) return;
  auto& setups = cubaseSetups_;
  if (ImGui::IsWindowAppearing()) setups = midi::findCubaseSetups();
  ImGui::TextUnformatted("Take port names FROM Cubase");
  ImGui::TextDisabled("Tormix's names change; Cubase stays as it is.");
  ImGui::Separator();
  if (setups.empty()) ImGui::TextDisabled("No Cubase or Nuendo found");
  for (const auto& s : setups) {
    ImGui::TextDisabled("%s", s.app.c_str());
    for (bool replace : {false, true}) {
      if (!ImGui::MenuItem(std::format("{}##{}{}", replace ? "Replace all names with Cubase's" : "Fill in missing names",
                                       s.app, replace).c_str()))
        continue;
      auto names = midi::loadCubasePortSetup(s.file);
      if (!names) {
        status_ = names.error();
        continue;
      }
      auto before = rig_.portNames;
      const int n = midi::importCubaseNames(rig_, *names, engine_.inputs(), engine_.outputs(), replace);
      status_ = n == 0 ? std::format("{}: no new port names", s.app)
                       : std::format("{}: {} port name{} taken over (From Cubase > Undo puts them back)", s.app, n,
                                     n == 1 ? "" : "s");
      if (n > 0) {
        namesBeforeImport_ = std::move(before);
        changed();
      }
    }
  }
  if (namesBeforeImport_) {
    ImGui::Separator();
    if (ImGui::MenuItem("Undo the last import")) {
      rig_.portNames = *std::exchange(namesBeforeImport_, std::nullopt);
      status_ = "Port names as they were before the import";
      changed();
    }
  }
  ImGui::EndPopup();
}

void MidiView::drawCubaseTo() {
  if (!ImGui::BeginPopup("##cubaseTo")) return;
  auto& setups = cubaseSetups_;
  if (ImGui::IsWindowAppearing()) setups = midi::findCubaseSetups();
  ImGui::TextUnformatted("Write port names TO Cubase");
  ImGui::TextDisabled("Cubase's MIDI Port Setup gets the names given here. Only names change;\n"
                      "Cubase must be closed. The old file is kept next to it as a backup.");
  ImGui::Separator();
  if (setups.empty()) ImGui::TextDisabled("No Cubase or Nuendo found");
  for (const auto& s : setups) {
    // Not while Cubase runs: it writes the file itself when it quits, which would undo this.
    if (!ImGui::MenuItem(std::format("Write into {}##to{}", s.app, s.app).c_str())) continue;
    const auto daw = findRunningDaw();
    if (daw.starts_with("Cubase") || daw.starts_with("Nuendo")) {
      status_ = std::format("Quit {} first: it saves its port names when it quits", daw);
      continue;
    }
    std::ifstream in(s.file);
    std::stringstream text;
    text << in.rdbuf();
    const auto ex = midi::exportCubaseNames(text.str(), rig_, engine_.inputs(), engine_.outputs());
    if (ex.changed == 0) status_ = std::format("{} already has these names", s.app);
    else if (auto w = midi::writeCubasePortSetup(s.file, ex.xml); !w) status_ = w.error();
    else
      status_ = std::format("{}: {} port name{} written (the old file is kept as \"Port Setup.xml.tormix-backup\")",
                            s.app, ex.changed, ex.changed == 1 ? "" : "s");
    if (!ex.unknown.empty())
      status_ += std::format("; {} port{} Cubase hasn't seen yet: open Cubase with them connected, then write again",
                             ex.unknown.size(), ex.unknown.size() == 1 ? "" : "s");
  }
  ImGui::EndPopup();
}

void MidiView::drawTrack(midi::Track& t, std::size_t index, std::size_t count, float height) {
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  const auto* profile = rig_.profile(t.profile);
  ImGui::PushID(t.id.c_str());
  ImGui::BeginChild("##track", ImVec2(kTrackWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;

  // Header: name and output, in the track color, with the output activity light.
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  const bool outLit = lit("track:" + t.id, engine_.trackActivity(t.id));
  dl->AddCircleFilled(ImVec2(hp.x + w - 7, hp.y + 7), 3.5f, outLit ? kLightOn : theme::kLightHeaderOff);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(t.name.empty() ? t.id : t.name, w, colors.text);
  {
    // "INTEGRA-7 ch 1", or "INTEGRA-7 · 1" when that doesn't fit the strip.
    std::string out = t.out.none() ? "no output" : rig_.sinkName(t.out);
    if (!t.out.none() && t.outChannel) {
      const std::string full = std::format("{} ch {}", out, t.outChannel);
      out = ImGui::CalcTextSize(full.c_str()).x <= w - 4 ? full : std::format("{} · {}", out, t.outChannel);
    }
    centeredText(out, w, colors.subText);
  }
  drawHeaderMenu(t, index, count);
  ImGui::Dummy(ImVec2(0, 4));

  // On / Mute / Solo, and in play mode Selected the pin: small icon buttons.
  {
    const bool pinRow = rig_.playMode == midi::Rig::PlayMode::Selected;
    const bool recRow = recordMarked && toggleRecordMark;
    const int n = 3 + (pinRow ? 1 : 0) + (recRow ? 1 : 0);
    const float gap = 3.0f;
    const ImVec2 size((w - gap * static_cast<float>(n - 1)) / static_cast<float>(n), ImGui::GetFrameHeight());
    if (ui::iconToggle("##on", ui::Icon::Power, t.enabled, size, kOnColor)) {
      t.enabled = !t.enabled;
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(t.enabled ? "Track on: click to switch it off" : "Track off: click to switch it on");
    ImGui::SameLine(0, gap);
    if (ui::iconToggle("##mute", ui::Icon::Mute, t.mute, size, kMuteColor)) {
      t.mute = !t.mute;
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(t.mute ? "Muted: click to hear it again" : "Mute");
    ImGui::SameLine(0, gap);
    if (ui::iconToggle("##solo", ui::Icon::Solo, t.solo, size, kSoloColor)) {
      t.solo = !t.solo;
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Solo: only soloed tracks play");
    if (recRow) {
      ImGui::SameLine(0, gap);
      const bool marked = recordMarked(t.id);
      if (ui::iconToggle("##rec", ui::Icon::Record, marked, size, theme::kStateRecord)) toggleRecordMark(t.id);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(marked ? "Records when you press Record (the recorder).\nClick: no longer"
                                 : "Record: click to record this track when you press Record (the recorder)");
    }
    if (pinRow) {
      ImGui::SameLine(0, gap);
      if (ui::iconToggle("##pin", t.pinned ? ui::Icon::Lock : ui::Icon::LockOpen, t.pinned, size, kOnColor)) {
        t.pinned = !t.pinned;
        changed();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(t.pinned ? "Pinned: keeps playing when you select another track.\nClick to unpin."
                                   : "Pin: keep this track playing when you select another track\n(e.g. a pad or drums under whatever you switch to)");
    }
  }

  // Pan and volume (only when the instrument responds to them)
  ImGui::Dummy(ImVec2(0, 4));
  Inset panel(w);
  const bool panOk = !profile || profile->panCc;
  const bool volOk = !profile || profile->volumeCc;
  {
    const float d = ImGui::GetFrameHeight() * 1.6f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    if (panOk) {
      float v = t.pan < 0 ? 0.5f : static_cast<float>(t.pan) / 127.0f;
      const std::string text = t.pan < 0 ? "Pan" : t.pan == 64 ? "C" : t.pan < 64 ? std::format("L{}", 64 - t.pan)
                                                                                     : std::format("R{}", t.pan - 64);
      if (ui::knob("pan", &v, d, text.c_str(), t.pan < 0 ? theme::kUnset : 0, true, 64.0f / 127.0f)) {
        t.pan = std::clamp(static_cast<int>(v * 127.0f + 0.5f), 0, 127);
        changed();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(t.pan < 0 ? "Pan (CC10): not sent yet; turn it to send" : "Pan (CC10)");
    } else {
      ImGui::Dummy(ImVec2(d, d));
    }
  }
  const float valueH = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (volOk) {
    float v = (t.volume < 0 ? 100.0f : static_cast<float>(t.volume)) / 127.0f;
    if (ui::fader("vol", &v, ImVec2(w, faderH), t.volume < 0 ? theme::kUnset : colors.header, {},
                  100.0f / 127.0f)) {
      t.volume = std::clamp(static_cast<int>(v * 127.0f + 0.5f), 0, 127);
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(t.volume < 0 ? "Volume (CC7): not sent yet; move the fader to send it\nRight-click: options"
                                     : "Volume (CC7)\nRight-click: options");
    if (ImGui::BeginPopupContextItem("##volmenu")) {
      if (ImGui::MenuItem("Don't send volume or pan", nullptr, false, t.volume >= 0 || t.pan >= 0)) {
        t.volume = t.pan = -1;
        changed();
      }
      ImGui::EndPopup();
    }
    centeredText(t.volume < 0 ? "not sent" : std::to_string(t.volume), w);
  } else {
    ImGui::Dummy(ImVec2(w, faderH));
    centeredText("No volume", w, ImGui::GetColorU32(ImGuiCol_TextDisabled));
    if (ImGui::IsItemHovered() && profile)
      ImGui::SetTooltip("The %s doesn't respond to MIDI volume or pan (CC7/CC10).\nSet its level on the device or on its mixer channel.",
                        profile->name.c_str());
  }
  panel.end();

  // Any click inside the strip (its controls too, like a DAW) selects it; Cmd-click adds it
  // to the selection. Its settings show in the left panel.
  const auto& io = ImGui::GetIO();
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const bool additive = io.KeyCtrl || io.KeySuper;
      // A plain click on a strip that is already part of a layer keeps the layer.
      if (additive || !std::ranges::contains(rig_.selected, t.id)) selectTrack(t.id, additive);
      else selected_ = t.id;
    }
    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !std::ranges::contains(rig_.selected, t.id)) selectTrack(t.id, false);
  }
  // Play mode Selected: a track that doesn't play now is dimmed.
  if (rig_.playMode == midi::Rig::PlayMode::Selected && !rig_.plays(t) && rig_.playsIgnoringSelection(t)) {
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    ImGui::GetWindowDrawList()->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), theme::kDimOverlay);
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::IsAnyItemHovered())
      ImGui::SetTooltip("Not playing: click to play this track, Cmd-click to add it to a layer");
  }
  // On the X-Touch: a bar across the top of the strip.
  if (std::ranges::any_of(surfaceRanges_, [&](const auto& r) {
        return static_cast<int>(index) >= r.first && static_cast<int>(index) < r.first + r.second;
      })) {
    const ImVec2 wp = ImGui::GetWindowPos();
    auto* wdl = ImGui::GetWindowDrawList();
    wdl->PushClipRect(wp, ImVec2(wp.x + ImGui::GetWindowWidth(), wp.y + 4), false);
    wdl->AddRectFilled(wp, ImVec2(wp.x + ImGui::GetWindowWidth(), wp.y + 4), kSurfaceMark);
    wdl->PopClipRect();
    if (ImGui::IsMouseHoveringRect(wp, ImVec2(wp.x + ImGui::GetWindowWidth(), wp.y + 6))) ImGui::SetTooltip("On the X-Touch");
  }
  // Selection outline, just inside the strip's edge (outside it, the strip area clips it).
  if (std::ranges::contains(rig_.selected, t.id)) {
    const bool primary = selected_ == t.id;
    const float th = primary ? 2.5f : 1.5f;
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    auto* wdl = ImGui::GetWindowDrawList();
    wdl->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), false);
    wdl->AddRect(ImVec2(wp.x + th * 0.5f, wp.y + th * 0.5f), ImVec2(wp.x + ws.x - th * 0.5f, wp.y + ws.y - th * 0.5f),
                 primary ? theme::kSelectPrimary : theme::kSelectSecondary, ImGui::GetStyle().ChildRounding, 0, th);
    wdl->PopClipRect();
  }
  ImGui::EndChild();
  ImGui::PopID();
}

void MidiView::drawTrackSettings(midi::Track& t, float w) {
  const auto& style = ImGui::GetStyle();
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  ImGui::PushID(t.id.c_str());

  // Which track: its name (editable) on a bar in its colour, and the text size.
  {
    const ImVec2 hp = ImGui::GetCursorScreenPos();
    const float hh = ImGui::GetFrameHeight() + 8;
    ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + hh), colors.header, 7.0f);
    ImGui::SetCursorScreenPos(ImVec2(hp.x + 4, hp.y + 4));
    nameEdit_.fill('\0');
    std::copy_n(t.name.begin(), std::min(t.name.size(), nameEdit_.size() - 1), nameEdit_.begin());
    ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::kClear);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, theme::kNamebarHover);
    ImGui::PushStyleColor(ImGuiCol_Text, colors.text);
    ImGui::SetNextItemWidth(w - 8);
    if (ImGui::InputText("##name", nameEdit_.data(), nameEdit_.size())) {
      t.name = nameEdit_.data();
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Track name: click to rename.\nRight-click the strip's header for colour, duplicate, move, delete.");
    ImGui::PopStyleColor(3);
    ImGui::SetCursorScreenPos(ImVec2(hp.x, hp.y + hh + style.ItemSpacing.y + 2));
  }

  // INPUT: port or group, and channel
  {
    const std::string label = sourceLabel(rig_, t.in);
    const bool missing = t.in.kind == midi::Source::Kind::Port && !connected(t.in.port, engine_.inputs());
    const bool noInput = t.in.kind == midi::Source::Kind::None;
    Card card("in", "Input",
              noInput ? label
                      : std::format("{}{} · {}", label, missing ? " (off)" : "",
                                    t.inChannel ? std::format("ch {}", t.inChannel) : "any channel"),
              w, true, ui::Icon::Midi, missing);
    if (card.open()) {
      const float cw = card.width();
      float rw = row("From", cw);
      ImGui::SetNextItemWidth(rw);
      if (ImGui::BeginCombo("##in", fitText(label + (missing ? " (off)" : ""), rw - 24).c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable("No input", noInput)) {
          if (t.outChannel == 0) t.outChannel = midi::setupChannel(t);  // "same as input" means nothing now
          t.in = {midi::Source::Kind::None, {}, {}};
          changed();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Plays nothing from a keyboard: only sends its sound setup (e.g. an effects unit's patch)");
        ImGui::Separator();
        for (const auto& g : rig_.groups)
          if (ImGui::Selectable(g.name.c_str(), t.in.kind == midi::Source::Kind::Group && t.in.groupId == g.id)) {
            t.in = {midi::Source::Kind::Group, {}, g.id};
            changed();
          }
        ImGui::Separator();
        for (const auto& p : engine_.inputs()) {
          const auto name = rig_.displayName(midi::Direction::In, p.ref);
          const auto item = name == p.ref.label() ? name : std::format("{}   ({})", name, p.ref.label());
          if (ImGui::Selectable(item.c_str(), t.in.kind == midi::Source::Kind::Port && t.in.port == p.ref)) {
            t.in = {midi::Source::Kind::Port, p.ref, {}};
            changed();
          }
        }
        if (missing) ImGui::TextDisabled("%s (not connected)", label.c_str());
        ImGui::EndCombo();
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The keyboard or controller this track listens to.\n\"All MIDI In\" = every input ticked in MIDI ports...");
      if (!noInput) {
        rw = row("Channel", cw);
        if (channelCombo("##inch", &t.inChannel, rw, "Any", "Plays whatever channel arrives")) changed();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Only listen to this MIDI channel (Any = all of them)");
      }
    }
  }

  // OUTPUT: port and channel
  {
    const bool none = t.out.none();
    const bool soft = !t.out.isPort();
    const bool missing = !none && (soft ? !soft_.loaded(t.out.instrument) : !connected(t.out.port, engine_.outputs()));
    const std::string label = rig_.sinkName(t.out) + (missing && !soft ? " (off)" : "");
    Card card("out", "Output",
              none ? label : std::format("{} · {}", label, t.outChannel ? std::format("ch {}", t.outChannel) : "same ch"), w, true, ui::Icon::Out, missing);
    if (card.open()) {
      const float cw = card.width();
      float rw = row("To", cw);
      ImGui::SetNextItemWidth(rw);
      if (ImGui::BeginCombo("##out", fitText(label, rw - 24).c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable("No output", none)) {
          t.out = {};
          changed();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sends nothing: e.g. a controller that only plays into Tormix");
        ImGui::Separator();
        for (const auto& p : engine_.outputs()) {
          const bool control = midi::isControlSurfacePort(p.ref.name);
          const auto name = rig_.displayName(midi::Direction::Out, p.ref);
          std::string item = name == p.ref.label() ? name : std::format("{}   ({})", name, p.ref.label());
          if (control) item += "  (control port)";
          if (ImGui::Selectable(item.c_str(), t.out.isPort() && t.out.port == p.ref)) {
            t.out = midi::Sink{p.ref, midi::Sink::Kind::Port, {}};
            if (const int ch = rig_.channelFor(p.ref)) t.outChannel = ch;  // the device listens there
            // Keep the instrument if it is valid for this device, else take the device's default.
            const auto valid = rig_.instrumentsFor(p.ref);
            if (!valid.empty() && std::ranges::none_of(valid, [&](const auto* v) { return v->id == t.profile; })) {
              t.profile = valid.front()->id;
              t.program = t.bankMsb = t.bankLsb = t.scene = -1;  // the old instrument's patch means nothing here
            }
            changed();
          }
        }
        if (missing && !soft) ImGui::TextDisabled("%s (not connected)", label.c_str());
        // Software instruments (VST3), and adding one.
        ImGui::Separator();
        ImGui::TextDisabled("Software instruments");
        for (const auto& si : rig_.instruments) {
          ImGui::PushID(si.id.c_str());
          if (ImGui::Selectable(si.name.c_str(), soft && t.out.instrument == si.id)) {
            if (!(soft && t.out.instrument == si.id)) {
              t.out = midi::Sink::toInstrument(si.id);
              t.outChannel = 0;
              t.profile.clear();  // its sounds are in its own window
              t.program = t.bankMsb = t.bankLsb = t.scene = -1;
              // Volume and pan are Tormix's own for an instrument (like a DAW fader): start level.
              if (t.volume < 0) t.volume = 100;
              if (t.pan < 0) t.pan = 64;
              changed();
            }
          }
          ImGui::PopID();
        }
        if (ImGui::Selectable("Add a software instrument...")) {
          showAddSoft_ = true;
          addSoftFor_ = t.id;
        }
        ImGui::EndCombo();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sound module or software instrument this track plays");
      if (soft) {
        if (auto it = std::ranges::find(rig_.instruments, t.out.instrument, &midi::SoftInstrument::id); it != rig_.instruments.end()) {
          const auto* si = &*it;
          // Where the instrument's sound goes: one pair per instrument (like a module's cable),
          // shared by every track that plays it.
          const float aw = row("Audio", cw);
          if (soft_.pairCombo("##audiopair", it->outputPair, audioTarget_, aw)) changed();
          if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Where %s's sound goes: a pair of the audio interface's USB channels,\n"
                              "a strip in the mixer view. Every track that plays %s shares it.",
                              si->name.c_str(), si->name.c_str());
          if (const auto why = soft_.problem(si->id); !why.empty())
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", why.c_str());
        }
      }
      if (!none) {
        rw = row("Channel", cw);
        if (channelCombo("##outch", &t.outChannel, rw, "Same as input", "Sends on the channel it came in on")) changed();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The MIDI channel the sound module listens on");
      }
    }
  }

  drawSoundSection(t, w);

  // KEYS: transpose and key range
  {
    const bool whole = t.lowNote == 0 && t.highNote == 127;
    const bool split = !whole || splitMode_.contains(t.id);
    std::string summary = split ? std::format("{}–{}", midi::noteName(t.lowNote), midi::noteName(t.highNote)) : "Whole keyboard";
    if (t.transpose != 0) summary = transposeText(t.transpose) + " · " + summary;
    Card card("keys", "Keys", summary, w, true, ui::Icon::Keyboard);
    if (card.open()) {
      const float cw = card.width();
      float rw = row("Transpose", cw);
      const float btn = ImGui::GetFrameHeight();
      if (ImGui::Button("-##oct", ImVec2(btn, 0)) && t.transpose > -48) {
        t.transpose = std::max(-48, t.transpose - 12);
        changed();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("One octave down");
      ImGui::SameLine(0, 2);
      ImGui::SetNextItemWidth(rw - btn * 2 - 4);
      const std::string tr = transposeText(t.transpose);
      if (ImGui::DragInt("##tr", &t.transpose, 0.12f, -48, 48, tr.c_str())) changed();
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Shifts every note this track plays.\n- / + : one octave. Drag sideways for semitones; double-click to type.");
      ImGui::SameLine(0, 2);
      if (ImGui::Button("+##oct", ImVec2(btn, 0)) && t.transpose < 48) {
        t.transpose = std::min(48, t.transpose + 12);
        changed();
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("One octave up");

      row("Keys played", cw);
      const bool learning = learn_.track == t.id;
      if (ui::segment("All", !split, kNeutralOn, ui::Seg::First)) {
        splitMode_.erase(t.id);
        if (learning) learn_ = {};
        if (!whole) {
          t.lowNote = 0;
          t.highNote = 127;
          changed();
        }
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("This track plays every key");
      ImGui::SameLine(0, 1);
      if (ui::segment("Range", split, kNeutralOn, ui::Seg::Last) && !split) {
        splitMode_.insert(t.id);
        learn_ = {t.id, -1};
      }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("This track plays only part of the keyboard (for splits)");
      if (split) {
        const std::string text = !learning          ? std::format("{} to {}", midi::noteName(t.lowNote), midi::noteName(t.highNote))
                                 : learn_.first < 0 ? std::string("Play the lowest key...")
                                                    : std::format("{}, now the highest key...", midi::noteName(learn_.first));
        if (learning) ImGui::PushStyleColor(ImGuiCol_Button, theme::kLearnButton);
        if (ImGui::Button(text.c_str(), ImVec2(cw, 0))) learn_ = learning ? KeyLearn{} : KeyLearn{t.id, -1};
        if (learning) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip(learning ? "Click to stop" : "Click, then play the lowest and the highest key of the range");
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cw);
        ImGui::TextWrapped(showKeyboard_ ? "Click and play two keys, or Shift-drag across the keyboard below the tracks."
                                         : "Click and play two keys, or show the Keyboard (toolbar) and Shift-drag across it.");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
      }
    }
  }

  // VELOCITY: how hard you play -> how loud it sounds
  {
    const bool linear = t.velCurve == 0 && t.velMin <= 1 && t.velMax >= 127;
    std::string summary = linear ? "As played" : curveText(t.velCurve);
    if (t.velMin > 1 || t.velMax < 127) summary += std::format(" · {}–{}", t.velMin, t.velMax);
    Card card("vel", "Velocity", summary, w, false, ui::Icon::Curve);
    if (card.open()) {
      const float cw = card.width();
      // The curve: across = how hard you play, up = what is sent.
      const ImVec2 p0 = ImGui::GetCursorScreenPos();
      const float gh = std::round(ImGui::GetFrameHeight() * 3.2f);  // fixed: never tied to the width
      const ImVec2 p1(p0.x + cw, p0.y + gh);
      auto* dl = ImGui::GetWindowDrawList();
      dl->AddRectFilled(p0, p1, theme::kSurfaceInset, theme::kRadiusInset);
      dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p1.x, p0.y), theme::kCurveReference);
      ImVec2 pts[32];
      for (int i = 0; i < 32; ++i) {
        const int played = 1 + i * 126 / 31;
        const float x = static_cast<float>(played - 1) / 126.0f;
        const float y = static_cast<float>(midi::velocityOut(t, played) - 1) / 126.0f;
        pts[i] = ImVec2(p0.x + x * cw, p1.y - y * gh);
      }
      dl->AddPolyline(pts, 32, colors.header, ImDrawFlags_None, 2.0f);
      const ImU32 axis = theme::kCurveAxis;
      dl->AddText(ImVec2(p1.x - ImGui::CalcTextSize("you play").x - 4, p1.y - ImGui::GetTextLineHeight() - 2), axis, "you play");
      dl->AddText(ImVec2(p0.x + 4, p0.y + 2), axis, "it sounds");
      ImGui::Dummy(ImVec2(cw, gh));
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How hard you play (across) becomes how loud it sounds (up).\nThe faint diagonal is \"as played\".");

      float rw = row("Response", cw);
      ImGui::SetNextItemWidth(rw);
      {
        int shown = t.velCurve;
        const std::string fmt = curveText(t.velCurve);
        if (ImGui::DragInt("##vc", &shown, 0.5f, -100, 100, fmt.c_str())) {
          t.velCurve = shown;
          changed();
        }
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Soft: light playing already sounds loud.\nHard: you must play harder to get loud.\nDrag sideways; double-click to type.");
      rw = row("Softest", cw);
      ImGui::SetNextItemWidth(rw);
      if (ImGui::SliderInt("##vmin", &t.velMin, 1, t.velMax, "%d")) changed();
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How loud your lightest touch sounds (1-127).\nRaise it if quiet notes disappear.");
      rw = row("Loudest", cw);
      ImGui::SetNextItemWidth(rw);
      if (ImGui::SliderInt("##vmax", &t.velMax, t.velMin, 127, "%d")) changed();
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How loud your hardest hit sounds (1-127).\nLower it to tame a module that is too bright or loud.\nSoftest = Loudest: every note the same.");
      if (!linear) {
        if (ImGui::Button("Reset to as played", ImVec2(cw, 0))) {
          t.velCurve = 0;
          t.velMin = 1;
          t.velMax = 127;
          changed();
        }
      }
    }
  }

  // MESSAGES: what the track passes on
  {
    const midi::PassFilter standard;
    Card card("msg", "Messages", t.pass == standard ? "Standard" : "Custom", w, false, ui::Icon::Filter);
    if (card.open()) drawFilterList(t);
  }
  ImGui::PopID();
}

void MidiView::drawSoundSection(midi::Track& t, float w) {
  // A software instrument: the sounds it names itself (its program list) when it has them,
  // its presets (whole sounds with their settings, from disk) and its own window.
  if (!t.out.isPort()) {
    auto it = std::ranges::find(rig_.instruments, t.out.instrument, &midi::SoftInstrument::id);
    if (it == rig_.instruments.end()) return;
    const int ch = midi::setupChannel(t);
    const auto* sounds = soft_.soundList(it->id, ch);
    const bool numbers = !sounds && soft_.takesProgramChange(it->id, ch);
    // The preset it plays: the file Tormix loaded (the host's knowledge, as in Cubase); a sound
    // picked in the plug-in's own browser can't be known by any host.
    const std::filesystem::path file = it->preset;
    const std::string preset = file.empty() ? std::string("Saved sound") : file.stem().string();
    const std::string where = file.empty() ? std::string{}
                                           : file.parent_path().parent_path().filename().string() + " / " +
                                                 file.parent_path().filename().string();
    Card card("sound", "Sound", (sounds || numbers) && t.program >= 0 ? patchText(sounds, t) : preset, w, true, ui::Icon::Wave);
    if (!card.open()) {
      drawPatchPopup(t, sounds);
      return;
    }
    const float cw = card.width();
    if (sounds || numbers) {
      const float rw = row(sounds ? "Sound" : "Program", cw);
      if (ImGui::Button(fitText(t.program < 0 ? (sounds ? "Choose a sound..." : "Choose a number...") : patchText(sounds, t), rw - 8).c_str(),
                        ImVec2(rw, 0))) {
        search_.fill('\0');
        ImGui::OpenPopup("##patch");
      }
      if (ImGui::IsItemHovered()) {
        if (sounds)
          ImGui::SetTooltip("%s's own sound list (%zu sounds): picked by program change on channel %d,\n"
                            "saved with the track and sent again when it loads",
                            it->name.c_str(), sounds->patches.size(), ch);
        else
          ImGui::SetTooltip("%s switches its sounds by program number (it doesn't publish their names).\n"
                            "Sent on channel %d, saved with the track", it->name.c_str(), ch);
      }
      drawPatchPopup(t, sounds);
    }
    const float rw = row("Preset", cw);
    const float iw = ui::iconSegmentWidth();
    ImGui::SetNextItemWidth(rw - iw - 4);
    if (ImGui::BeginCombo("##preset", fitText(preset, rw - iw - 28).c_str(), ImGuiComboFlags_HeightLarge)) {
      if (soft_.presetItems(*it)) changed();
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
      if (file.empty()) ImGui::SetTooltip("The sound saved with your rig\nPick one of %s's presets", it->name.c_str());
      else ImGui::SetTooltip("%s\n%s", preset.c_str(), where.c_str());
    }
    ImGui::SameLine(0, 4);
    if (ui::iconSegment("##window", ui::Icon::OpenWindow, false, kNeutralOn, ui::Seg::Only)) soft_.openEditor(*it);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open %s's window", it->name.c_str());
    return;
  }
  const auto* profile = rig_.profile(t.profile);
  const bool hasScenes = profile && profile->scenes.count > 0;
  const bool sceneMode = hasScenes && (t.scene >= 0 || sceneMode_.contains(t.id));
  std::string summary;
  if (sceneMode) {
    summary = t.scene < 0 ? std::format("{}: none chosen", profile->scenes.name) : sceneName(*profile, t.scene);
  } else {
    summary = patchText(profile, t);
  }
  Card card("sound", "Sound", summary, w, true, ui::Icon::Wave);
  if (!card.open()) {
    drawPatchPopup(t, profile);
    return;
  }
  const float cw = card.width();
  float rw = row("Instrument", cw);
  ImGui::SetNextItemWidth(rw);
  if (ImGui::BeginCombo("##profile", fitText(profile ? shortName(*profile) : "Generic", rw - 24).c_str(),
                        ImGuiComboFlags_HeightLarge)) {
    if (ImGui::Selectable("Generic", !profile)) {
      t.profile.clear();
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("No patch list; program and bank are typed in as numbers");
    ImGui::Separator();
    // The sound lists valid for the device on this track's output (the Instruments page).
    auto valid = rig_.instrumentsFor(t.out.port);
    if (profile && std::ranges::find(valid, profile) == valid.end()) valid.insert(valid.begin(), profile);  // kept
    for (const auto* p : valid)
      if (ImGui::Selectable(p->name.c_str(), profile == p) && profile != p) {
        t.profile = p->id;
        t.program = t.bankMsb = t.bankLsb = t.scene = -1;
        changed();
      }
    ImGui::Separator();
    if (ImGui::Selectable("Instruments for this device...")) {
      showInstruments_ = true;
      instrumentsFocus_ = t.out.port;
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The instrument on the output: %s\nGives the patch list, and whether it responds to volume and pan",
                      profile ? profile->name.c_str() : "Generic");

  // A module with Studio Sets: either a patch for this channel's part, or a whole Studio Set.
  if (hasScenes) {
    row("Plays", cw);
    // One part's sound: "Patch" (INTEGRA-7), or "Tone" where a whole setup is the patch (U-110).
    const char* partSound = profile->scenes.name == "Patch" ? "Tone" : "Patch";
    if (ui::segment(partSound, !sceneMode, kNeutralOn, ui::Seg::First)) {
      sceneMode_.erase(t.id);
      if (t.scene >= 0) {
        t.scene = -1;
        changed();
      }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("One %s for the part on this track's channel", partSound[0] == 'T' ? "tone" : "patch");
    ImGui::SameLine(0, 1);
    if (ui::segment(profile->scenes.name.c_str(), sceneMode, kNeutralOn, ui::Seg::Last)) sceneMode_.insert(t.id);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("A whole %s: several parts with their effects, made on the %s",
                        profile->scenes.name.c_str(), shortName(*profile).c_str());
    if (sceneMode) {
      drawStudioSet(t, *profile, cw);
      return;
    }
  }
  if (profile && !profile->programChange) {
    ImGui::TextDisabled("%s", fitText("No program change", cw).c_str());
    return;
  }
  if (ImGui::Button(fitText(patchText(profile, t), cw - 8).c_str(), ImVec2(cw, 0))) {
    search_.fill('\0');
    ImGui::OpenPopup("##patch");
  }
  const auto* cur = currentPatch(profile, t);
  if (cur && patchUnavailable(profile, *cur)) {  // the chosen patch's expansion isn't loaded: it won't play
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRect(a, b, theme::kStateWarningRing, theme::kRadiusFrame, 0, 1.5f);
  }
  if (ImGui::IsItemHovered()) {
    std::string tip = patchText(profile, t);
    if (cur) tip += std::format("\n{}{}", cur->group, cur->category.empty() ? "" : "  -  " + cur->category);
    if (cur && patchUnavailable(profile, *cur)) tip += "\nIts expansion isn't loaded on the INTEGRA-7: it won't play";
    tip += "\nClick to choose a patch";
    ImGui::SetTooltip("%s", tip.c_str());
  }
  drawPatchPopup(t, profile);
}

// A whole-module setup (INTEGRA-7 Studio Set, U-110 patch): choose one (loaded on the
// control channel). For the INTEGRA-7, also which parts of the loaded Studio Set listen on
// which channel, so the track sends where they play.
void MidiView::drawStudioSet(midi::Track& t, const midi::InstrumentProfile& profile, float w) {
  const auto& sc = profile.scenes;
  // The INTEGRA-7's loaded parts are read from it; other devices' aren't.
  const bool connectedIntegra = profile.id == midi::kProfileIntegra7 && integra_.state == IntegraCheck::State::Done;
  auto setName = [&](int i) {
    const auto n = sceneName(profile, i);
    return n == std::format("{} {}", sc.name, i + 1) ? n : std::format("{:02} {}", i + 1, n);
  };
  const std::string none = std::format("Choose a {}...", sc.name);
  ImGui::SetNextItemWidth(w);
  if (ImGui::BeginCombo("##scene", fitText(t.scene < 0 ? none : setName(t.scene), w - 24).c_str(),
                        ImGuiComboFlags_HeightLarge)) {
    for (int i = 0; i < sc.count; ++i)
      if (ImGui::Selectable(setName(i).c_str(), t.scene == i)) {
        t.scene = i;
        changed();
        integra_.partsDueAt = ImGui::GetTime() + 1.0;  // give it time to load, then see its parts
      }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s: loads a whole setup of parts with their effects\n(program change on channel %d)%s",
                      sc.name.c_str(), sc.channel,
                      connectedIntegra && integra_.studioSets.empty() ? "\nNames not read yet" : "");

  // Only one Studio Set can be loaded: say so when another track wants a different one.
  if (t.scene >= 0)
    for (const auto& o : rig_.tracks)
      if (o.id != t.id && o.enabled && o.out == t.out && o.scene >= 0 && o.scene != t.scene) {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::kStateWarning);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
        ImGui::TextWrapped("%s loads another %s. Only one is loaded at a time: the last one sent wins.",
                           o.name.c_str(), sc.name.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        break;
      }

  if (!connectedIntegra) return;
  // The loaded Studio Set's parts. Highlighted: those this track plays.
  const int ch = midi::setupChannel(t);
  ImGui::Dummy(ImVec2(0, 2));
  {
    const std::string title = integra_.currentSet.empty() ? "LOADED" : "LOADED: " + integra_.currentSet;
    caption(fitText(title, w - ImGui::GetFrameHeight() - 4).c_str());
    ImGui::SameLine(w - ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.x);
    if (ImGui::SmallButton("R")) readIntegraParts();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Read the parts from the INTEGRA-7 again");
  }
  bool any = false, heard = false;
  int others = 0;
  for (const auto& p : integra_.parts) {
    if (!p || !p->receive) continue;
    any = true;
    if (p->channel == ch) heard |= p->level > 0;
    else ++others;
  }
  bool showOthers = false;
  auto drawPart = [&](const midi::integra::Part* p) {
    const bool mine = p->channel == ch;
    const midi::Patch* tone = nullptr;
    for (const auto& pt : profile.patches)
      if (pt.bankMsb == p->bankMsb && pt.bankLsb == p->bankLsb && pt.program == p->program) {
        tone = &pt;
        break;
      }
    const std::string toneName =
        tone ? tone->name : std::format("{}/{} #{}", p->bankMsb, p->bankLsb, p->program + 1);
    const std::string row = std::format("ch {:<2}  {}{}", p->channel, toneName, p->level == 0 ? "  (level 0)" : "");
    ImGui::PushID(p->number);
    if (!mine) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    if (ImGui::Selectable(fitText(row, w).c_str(), mine)) {
      t.outChannel = p->channel;
      changed();
    }
    if (!mine) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Part %d listens on channel %d\n%s%s\nLevel %d\n%s", p->number, p->channel, toneName.c_str(),
                        tone && !tone->group.empty() ? ("\n" + tone->group).c_str() : "", p->level,
                        mine ? "This track plays it" : "Click: send this track on its channel");
    ImGui::PopID();
  };
  for (const auto& p : integra_.parts)
    if (p && p->receive && p->channel == ch) drawPart(&*p);
  if (!any) {
    ImGui::TextDisabled("Reading parts...");
  } else if (!heard) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kStateWarning);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
        ImGui::TextWrapped("No part plays channel %d: this track won't be heard. Pick a part below to use its channel.", ch);
        ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
  }
  if (others > 0) {
    showOthers = ImGui::TreeNodeEx("##others", ImGuiTreeNodeFlags_SpanAvailWidth | (heard ? 0 : ImGuiTreeNodeFlags_DefaultOpen),
                                   "Other parts (%d)", others);
    if (showOthers) {
      for (const auto& p : integra_.parts)
        if (p && p->receive && p->channel != ch) drawPart(&*p);
      ImGui::TreePop();
    }
  }
}

void MidiView::drawPatchPopup(midi::Track& t, const midi::InstrumentProfile* profile) {
  ImGui::SetNextWindowSizeConstraints(ImVec2(320, 120), ImVec2(520, 560));
  if (!ImGui::BeginPopup("##patch")) return;
  auto choose = [&](int program, int msb, int lsb) {
    t.program = program;
    t.bankMsb = msb;
    t.bankLsb = lsb;
    changed();
  };
  if (ImGui::Selectable("No program change", t.program < 0)) choose(-1, -1, -1);
  ImGui::Separator();

  if (!profile || profile->patches.empty()) {
    // No list: type the numbers.
    int prog = t.program + 1, msb = t.bankMsb, lsb = t.bankLsb;
    ImGui::SetNextItemWidth(140);
    if (ImGui::InputInt("Program (1-128)", &prog)) choose(std::clamp(prog, 1, 128) - 1, t.bankMsb, t.bankLsb);
    ImGui::SetNextItemWidth(140);
    if (ImGui::InputInt("Bank MSB (CC0)", &msb)) choose(std::max(t.program, 0), std::clamp(msb, -1, 127), t.bankLsb);
    ImGui::SetNextItemWidth(140);
    if (ImGui::InputInt("Bank LSB (CC32)", &lsb)) choose(std::max(t.program, 0), t.bankMsb, std::clamp(lsb, -1, 127));
    ImGui::TextDisabled("-1 = don't send that bank byte");
    ImGui::EndPopup();
    return;
  }

  if (profile->id == midi::kProfileIntegra7) {
    using State = IntegraCheck::State;
    switch (integra_.state) {
      case State::NotConnected: ImGui::TextDisabled("INTEGRA-7 not connected: can't tell which expansions are loaded"); break;
      case State::Waiting:
      case State::Checking: ImGui::TextDisabled("Asking the INTEGRA-7 which expansions are loaded..."); break;
      case State::Done: {
        std::string list;
        for (const auto& e : midi::integra::expansions())
          if (integra_.loaded.contains(std::string(e.id))) list += (list.empty() ? "" : ", ") + std::string(e.id);
        ImGui::TextUnformatted(std::format("Loaded expansions: {}", list.empty() ? "none" : list).c_str());
        if (ImGui::IsItemHovered()) {
          std::string tip = "The INTEGRA-7 holds up to 4 expansions at a time:";
          for (const auto& e : midi::integra::expansions())
            tip += std::format("\n{}  {}", integra_.loaded.contains(std::string(e.id)) ? "loaded " : "   -    ", e.name);
          ImGui::SetTooltip("%s", tip.c_str());
        }
        ImGui::Checkbox("Loaded only", &loadedOnly_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hide patches of expansions that aren't loaded (they would not play)");
        ImGui::SameLine();
        if (ImGui::SmallButton("Check again")) startIntegraCheck();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("After loading other expansions on the INTEGRA-7");
        break;
      }
    }
    ImGui::Separator();
  }
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##search", "Search name or category", search_.data(), search_.size());
  const std::string want = lower(search_.data());
  const auto* current = currentPatch(profile, t);
  auto hidden = [&](const midi::Patch& p) { return loadedOnly_ && patchUnavailable(profile, p); };
  ImGui::BeginChild("##patches", ImVec2(0, 420));
  auto row = [&](const midi::Patch& p, bool showGroup) {
    ImGui::PushID(&p);
    const bool unavailable = patchUnavailable(profile, p);
    std::string label = p.name;
    if (showGroup) label += std::format("   {}", p.group);
    if (unavailable) label += "   (not loaded)";
    if (unavailable) ImGui::BeginDisabled();
    if (ImGui::Selectable(label.c_str(), &p == current)) {
      choose(p.program, p.bankMsb, p.bankLsb);
      ImGui::CloseCurrentPopup();
    }
    if (unavailable) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      std::string tip = std::format("{}\nProgram {}", p.category.empty() ? p.name : p.category, p.program + 1);
      if (p.bankMsb >= 0) tip += std::format(", bank MSB {}", p.bankMsb);
      if (p.bankLsb >= 0) tip += std::format(", LSB {}", p.bankLsb);
      ImGui::SetTooltip("%s", tip.c_str());
    }
    ImGui::PopID();
  };
  if (!want.empty()) {
    int shown = 0;
    for (const auto& p : profile->patches) {
      if (hidden(p) || (!lower(p.name).contains(want) && !lower(p.category).contains(want))) continue;
      if (++shown > 400) {
        ImGui::TextDisabled("More matches: type more of the name");
        break;
      }
      row(p, true);
    }
    if (shown == 0) ImGui::TextDisabled("Nothing matches");
  } else {
    // By group; the current patch's group opens.
    for (std::size_t i = 0; i < profile->patches.size();) {
      const auto& group = profile->patches[i].group;
      std::size_t end = i;
      while (end < profile->patches.size() && profile->patches[end].group == group) ++end;
      const bool groupUnavailable = patchUnavailable(profile, profile->patches[i]);  // a group is one expansion
      if (groupUnavailable && loadedOnly_) {
        i = end;
        continue;
      }
      const bool open = group.empty() || [&] {
        if (current && current->group == group && ImGui::IsWindowAppearing()) ImGui::SetNextItemOpen(true);
        return ImGui::TreeNode(group.c_str(), "%s  (%zu)%s", group.c_str(), end - i,
                               groupUnavailable ? "   not loaded" : "");
      }();
      if (open) {
        for (std::size_t k = i; k < end; ++k) row(profile->patches[k], false);
        if (!group.empty()) ImGui::TreePop();
      }
      i = end;
    }
  }
  ImGui::EndChild();
  ImGui::EndPopup();
}

void MidiView::drawFilterList(midi::Track& t) {
  auto& p = t.pass;
  const std::array items{std::tuple{"Notes", &p.notes, "Note on and off"},
                         std::tuple{"Controllers (CC)", &p.cc, "Mod wheel, sustain pedal, knobs ..."},
                         std::tuple{"Pitch bend", &p.pitchBend, ""},
                         std::tuple{"Aftertouch", &p.aftertouch, "Channel and polyphonic pressure"},
                         std::tuple{"Program change", &p.program, "Patch changes sent from the keyboard"},
                         std::tuple{"System exclusive", &p.sysex, "Device-specific data; off by default"},
                         std::tuple{"Clock and transport", &p.realtime, "MIDI clock, start/stop; off by default"}};
  ImGui::TextDisabled("What this track passes on:");
  for (auto [label, flag, tip] : items) {
    if (ImGui::Checkbox(label, flag)) changed();
    if (*tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
  }
}

void MidiView::drawHeaderMenu(midi::Track& t, std::size_t index, std::size_t count) {
  const ImVec2 hp = ImGui::GetItemRectMin();  // (unused: the whole header row is the hover area)
  (void)hp;
  if (ImGui::IsWindowHovered() && ImGui::GetMousePos().y < ImGui::GetWindowPos().y + headerHeight() + 4 &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    nameEdit_.fill('\0');
    std::copy_n(t.name.begin(), std::min(t.name.size(), nameEdit_.size() - 1), nameEdit_.begin());
    ImGui::OpenPopup("##trackmenu");
  }
  if (ImGui::IsWindowHovered() && ImGui::GetMousePos().y < ImGui::GetWindowPos().y + headerHeight() + 4)
    ImGui::SetTooltip("Right-click: name, color, duplicate, move, delete");
  if (!ImGui::BeginPopup("##trackmenu")) return;
  ImGui::SetNextItemWidth(200);
  if (ImGui::InputText("Name", nameEdit_.data(), nameEdit_.size()) ) {
    t.name = nameEdit_.data();
    changed();
  }
  ImGui::Separator();
  ImGui::TextUnformatted("Color");
  std::uint32_t rgb = 0;
  if (colorPalette(parseRgb(t.color), &rgb)) {
    t.color = std::format("#{:06X}", rgb);
    changed();
  }
  ImGui::Separator();
  auto op = [&](const char* label, Op o, bool enabled) {
    if (ImGui::MenuItem(label, nullptr, false, enabled)) {
      pendingOp_ = o;
      pendingIndex_ = index;
    }
  };
  op("Duplicate", Op::Duplicate, true);
  op("Move left", Op::MoveLeft, index > 0);
  op("Move right", Op::MoveRight, index + 1 < count);
  ImGui::Separator();
  op("Delete track", Op::Delete, true);
  ImGui::EndPopup();
}

void MidiView::drawAddStrip(float height) {
  // A quiet tile with a plus, the size of a narrow strip; with no tracks yet, a line on what
  // a track is beside it.
  const ImVec2 size(64.0f, std::min(height, 160.0f));
  const ImVec2 p = ImGui::GetCursorScreenPos();
  if (ImGui::InvisibleButton("##addstrip", size)) addTrack();
  const bool hot = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), held ? theme::kControlOn : hot ? theme::kSurfaceCardHover : theme::kControlQuiet,
                    theme::kRadiusPanel);
  ui::drawIcon(dl, ui::Icon::Plus, ImVec2(p.x + size.x * 0.5f, p.y + size.y * 0.5f), 22.0f,
               hot ? theme::kText : ImGui::GetColorU32(ImGuiCol_Text, 0.7f));
  if (hot) ImGui::SetTooltip("Add a MIDI track\nFrom All MIDI In to a sound module");
  if (rig_.tracks.empty()) {
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, size.y * 0.5f - ImGui::GetTextLineHeight()));
    ImGui::TextDisabled("Play a keyboard\nthrough a sound module");
    ImGui::EndGroup();
  }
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
  if (integra_.state != IntegraCheck::State::Done) return out;
  const auto* r = rig_.deviceReturn(integra_.out.name);
  out.push_back({integra_.out.name, "Master Level", integra_.masterLevel, midi::integra::kMasterLevelMax, r ? r->channel : ""});
  return out;
}

void MidiView::setMidiLevel(const std::string& port, int value) {
  if (integra_.state != IntegraCheck::State::Done || port != integra_.out.name) return;
  // While a knob is dragged: only the newest value waits to go out, and no read of the
  // level before it (its answer would show the old value).
  const auto request = midi::integra::masterLevelRequest();
  std::erase_if(integra_.outbox, [&](const midi::Message& m) { return m == request || midi::integra::masterLevelReply(m).has_value(); });
  integra_.outbox.push_back(midi::integra::masterLevelSet(value));
  integra_.levelSetAt = ImGui::GetTime();
  integra_.masterLevel = std::clamp(value, 0, midi::integra::kMasterLevelMax);
}

void MidiView::readMidiLevels() {
  if (integra_.state != IntegraCheck::State::Done) return;
  if (auto request = midi::integra::masterLevelRequest(); !std::ranges::contains(integra_.outbox, request))
    integra_.outbox.push_back(std::move(request));
}

}  // namespace tormix::desktop
