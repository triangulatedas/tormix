#include "midi_view.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>
#include <utility>
#include <vector>

#include <imgui.h>

#include "oqm/midi/cubase.hpp"
#include "oqm/midi/integra.hpp"
#include "oqm/midi/profiles.hpp"
#include "oqm/midi/rig_file.hpp"
#include "widgets.hpp"

namespace oqm::desktop {

namespace {

using namespace std::chrono_literals;
namespace midi = oqm::midi;

constexpr float kTrackWidth = 136.0f;
constexpr float kInputsWidth = 230.0f;
constexpr auto kAutosaveDelay = 1s;
constexpr ImU32 kTrackFallback = IM_COL32(90, 110, 140, 255);
constexpr ImU32 kOnColor = IM_COL32(110, 200, 140, 255);
constexpr ImU32 kPanicColor = IM_COL32(230, 80, 70, 255);
constexpr ImU32 kLightOn = IM_COL32(120, 230, 120, 255);
constexpr ImU32 kLightOff = IM_COL32(55, 60, 65, 255);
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

}  // namespace

MidiView::MidiView(std::filesystem::path rigFile) : rigFile_(std::move(rigFile)) {
  if (rigFile_.empty() || !std::filesystem::exists(rigFile_)) return;
  if (auto r = midi::loadRig(rigFile_)) loaded_ = std::move(*r);
  else status_ = "rig ignored: " + r.error();
}

MidiView::~MidiView() {
  if (dirty_) save();
}

void MidiView::update() {
  std::vector<std::string> log;
  const bool refsChanged = engine_.poll(log);
  if (!log.empty()) status_ = "MIDI " + log.back();
  if (!started_) {
    // The ports are open now: apply the saved rig (this sends each track's program and
    // volume), or start one with All MIDI In = every keyboard-like input.
    started_ = true;
    midi::Rig rig;
    if (loaded_) rig = std::move(*loaded_);
    if (!rig.group(midi::kAllInputs)) rig.groups.insert(rig.groups.begin(), midi::defaultAllGroup(engine_.inputs()));
    engine_.setRig(std::move(rig));
    rig_ = engine_.rig();
    loaded_.reset();
    if (status_.empty() || status_.starts_with("MIDI "))
      status_ = std::format("MIDI: {} inputs, {} outputs, {} tracks", engine_.inputs().size(), engine_.outputs().size(),
                            rig_.tracks.size());
  } else if (refsChanged) {
    rig_ = engine_.rig();
  }
  runIntegraCheck();
  if (dirty_ && std::chrono::steady_clock::now() - changedAt_ > kAutosaveDelay) save();
}

void MidiView::startIntegraCheck() {
  if (integra_.state == IntegraCheck::State::NotConnected) return;
  integra_.state = IntegraCheck::State::Checking;
  integra_.next = 0;
  integra_.found.clear();
  (void)engine_.takeSysex();  // drop anything older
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
  if (integra_.state != State::Checking) return;

  const auto all = midi::integra::expansions();
  const auto& current = all[integra_.next];
  bool answered = false;
  for (const auto& r : engine_.takeSysex())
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
}

bool MidiView::patchUnavailable(const midi::InstrumentProfile* profile, const midi::Patch& p) const {
  if (!profile || profile->id != midi::kProfileIntegra7 || integra_.state != IntegraCheck::State::Done) return false;
  const auto* e = midi::integra::expansionFor(p);
  return e && !integra_.loaded.contains(std::string(e->id));
}

void MidiView::save() {
  dirty_ = false;
  if (rigFile_.empty()) return;
  if (auto r = midi::saveRig(rig_, rigFile_); !r) status_ = r.error();
}

void MidiView::commit() {
  if (!std::exchange(changed_, false)) return;
  engine_.setRig(rig_);
  rig_ = engine_.rig();  // with ports resolved
  dirty_ = true;
  changedAt_ = std::chrono::steady_clock::now();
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
  std::set<midi::Sink> outs;
  for (const auto& t : rig_.tracks) outs.insert(t.out);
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
  const auto* p = midi::profileForPort(rig_.profiles, rig_.portName(midi::Direction::Out, t.out.port));
  if (!p) p = midi::profileForPort(rig_.profiles, t.out.port.name);
  if (p) t.profile = p->id;
  rig_.tracks.push_back(std::move(t));
  changed();
}

void MidiView::drawToolbar(Toolbar& tb) {
  tb.beginGroup("TRACKS", ui::segmentWidth("Add track"));
  if (ui::segment("Add track", false, kNeutralOn, ui::Seg::Only)) addTrack();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("A new MIDI track: from All MIDI In to a sound module");
  tb.endGroup();

  tb.beginGroup("ALL NOTES OFF", ui::segmentWidth("Panic"));
  ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(120, 40, 35, 255));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kPanicColor);
  if (ImGui::Button("Panic")) panic();
  ImGui::PopStyleColor(2);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Stuck notes? Sends All Notes Off and All Sound Off on every channel\nof the outputs your tracks use");
  tb.endGroup();

  tb.beginGroup("PORT NAMES", ui::dropdownWidth("Import from Cubase"));
  if (ui::dropdown("Import from Cubase")) ImGui::OpenPopup("##cubase");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Use the names you gave your MIDI ports in Cubase.\nYou can also right-click any port on the left to name it.");
  Toolbar::popupBelowItem();
  drawCubaseMenu();
  tb.endGroup();

  tb.beginGroup("RIG", 0);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", rigFile_.filename().string().c_str());
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Saved automatically to\n%s", rigFile_.string().c_str());
  tb.endGroup();
}

void MidiView::drawBody(float height) {
  drawPorts(height);
  ImGui::SameLine();
  ImGui::BeginChild("##midistrips", ImVec2(0, height), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  const std::size_t count = rig_.tracks.size();
  for (std::size_t i = 0; i < count; ++i) {
    drawTrack(rig_.tracks[i], i, count, stripH);
    ImGui::SameLine();
  }
  drawAddStrip(stripH);
  ImGui::EndChild();

  // Structural edits, now that no strip holds a reference.
  if (pendingOp_ != Op::None && pendingIndex_ < rig_.tracks.size()) {
    auto& tracks = rig_.tracks;
    const auto i = pendingIndex_;
    switch (pendingOp_) {
      case Op::Duplicate: {
        auto copy = tracks[i];
        copy.id = newId(rig_);
        copy.name += " copy";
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

void MidiView::drawPorts(float height) {
  ImGui::BeginChild("##midiports", ImVec2(kInputsWidth, height), ImGuiChildFlags_Borders);
  caption("MIDI INPUTS");
  ImGui::TextDisabled("Ticked inputs make up \"All MIDI In\"");
  ImGui::Separator();

  auto* all = const_cast<midi::InputGroup*>(rig_.group(midi::kAllInputs));
  // Connected inputs, then saved members that are not connected now.
  std::vector<midi::PortRef> rows;
  for (const auto& p : engine_.inputs()) rows.push_back(p.ref);
  if (all)
    for (const auto& m : all->members)
      if (!connected(m, engine_.inputs())) rows.push_back(m);

  const float lightW = ImGui::GetFrameHeight() * 0.7f;
  for (const auto& ref : rows) {
    ImGui::PushID(("in" + ref.label()).c_str());
    const bool isConnected = connected(ref, engine_.inputs());
    light(isConnected && lit("in:" + ref.label(), engine_.inputActivity(ref)), lightW, nullptr);
    ImGui::SameLine(0, 2);
    bool member = all && all->members.contains(ref);
    if (!isConnected) ImGui::BeginDisabled();
    if (ImGui::Checkbox("##all", &member) && all) {
      if (member) all->members.insert(ref);
      else all->members.erase(ref);
      changed();
    }
    if (!isConnected) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip(member ? "Part of All MIDI In: untick to leave it out" : "Tick to add it to All MIDI In");
    ImGui::SameLine();
    portLabel(midi::Direction::In, ref, isConnected,
              midi::isControlSurfacePort(ref.name)
                  ? "\nA control port (DAW remote, mixer or control surface):\nleft out of All MIDI In unless you tick it"
                  : "");
    ImGui::PopID();
  }
  if (rows.empty()) ImGui::TextDisabled("No MIDI inputs connected");

  ImGui::Dummy(ImVec2(0, 8));
  caption("MIDI OUTPUTS");
  ImGui::TextDisabled("Right-click to name the instrument");
  ImGui::Separator();
  std::vector<midi::PortRef> outs;
  for (const auto& p : engine_.outputs()) outs.push_back(p.ref);
  for (const auto& t : rig_.tracks)  // outputs the tracks use but that are not connected now
    if (!t.out.port.name.empty() && !connected(t.out.port, engine_.outputs()) && !std::ranges::contains(outs, t.out.port))
      outs.push_back(t.out.port);
  for (const auto& ref : outs) {
    ImGui::PushID(("out" + ref.label()).c_str());
    ImGui::Dummy(ImVec2(lightW + 2 + ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    portLabel(midi::Direction::Out, ref, connected(ref, engine_.outputs()), "");
    ImGui::PopID();
  }
  if (outs.empty()) ImGui::TextDisabled("No MIDI outputs connected");
  ImGui::EndChild();
}

void MidiView::drawCubaseMenu() {
  if (!ImGui::BeginPopup("##cubase")) return;
  static std::vector<midi::CubaseSetup> setups;
  if (ImGui::IsWindowAppearing()) setups = midi::findCubaseSetups();
  if (setups.empty()) ImGui::TextDisabled("No Cubase or Nuendo found");
  for (const auto& s : setups) {
    ImGui::TextDisabled("%s", s.app.c_str());
    for (bool replace : {false, true}) {
      if (!ImGui::MenuItem(std::format("{}##{}{}", replace ? "Replace all port names" : "Fill in missing port names",
                                       s.app, replace).c_str()))
        continue;
      auto names = midi::loadCubasePortSetup(s.file);
      if (!names) {
        status_ = names.error();
        continue;
      }
      const int n = midi::importCubaseNames(rig_, *names, engine_.inputs(), engine_.outputs(), replace);
      status_ = n == 0 ? std::format("{}: no new port names", s.app)
                       : std::format("{}: {} port name{} imported", s.app, n, n == 1 ? "" : "s");
      if (n > 0) changed();
    }
  }
  ImGui::Separator();
  ImGui::TextDisabled("Names from Cubase's Studio > MIDI Port Setup (\"Show As\")");
  ImGui::EndPopup();
}

void MidiView::drawTrack(midi::Track& t, std::size_t index, std::size_t count, float height) {
  const auto& style = ImGui::GetStyle();
  const auto colors = stripColors(parseRgb(t.color), kTrackFallback, false);
  const auto* profile = rig_.profile(t.profile);
  ImGui::PushID(t.id.c_str());
  ImGui::BeginChild("##track", ImVec2(kTrackWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;
  const float half = (w - style.ItemSpacing.x) * 0.5f;

  // Header: name and output, in the track color, with the output activity light.
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  const bool outLit = lit("track:" + t.id, engine_.trackActivity(t.id));
  dl->AddCircleFilled(ImVec2(hp.x + w - 7, hp.y + 7), 3.5f, outLit ? kLightOn : IM_COL32(0, 0, 0, 90));
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(t.name.empty() ? t.id : t.name, w, colors.text);
  centeredText(t.out.port.name.empty()
                   ? "no output"
                   : rig_.displayName(midi::Direction::Out, t.out.port) + (t.outChannel ? std::format(" ch {}", t.outChannel) : ""),
               w, colors.subText);
  drawHeaderMenu(t, index, count);
  ImGui::Dummy(ImVec2(0, 4));

  // On / Mute / Solo
  const float third = (w - style.ItemSpacing.x * 2) / 3.0f;
  if (ui::toggle("On", t.enabled, ImVec2(third, 0), kOnColor)) {
    t.enabled = !t.enabled;
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Track on/off");
  ImGui::SameLine();
  if (ui::toggle("M", t.mute, ImVec2(third, 0), kMuteColor)) {
    t.mute = !t.mute;
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mute");
  ImGui::SameLine();
  if (ui::toggle("S", t.solo, ImVec2(third, 0), kSoloColor)) {
    t.solo = !t.solo;
    changed();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Solo: only soloed tracks play");

  // IN: port or group, and channel
  ImGui::Dummy(ImVec2(0, 2));
  caption("PLAYED FROM");
  {
    const std::string label = sourceLabel(rig_, t.in);
    const bool missing = t.in.kind == midi::Source::Kind::Port && !connected(t.in.port, engine_.inputs());
    ImGui::SetNextItemWidth(w);
    if (ImGui::BeginCombo("##in", fitText(label + (missing ? " (off)" : ""), w - 24).c_str(), ImGuiComboFlags_HeightLarge)) {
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
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Input: %s%s", label.c_str(), missing ? " (not connected)" : "");
    if (channelCombo("##inch", &t.inChannel, w, "Any channel", "Plays whatever channel arrives")) changed();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Only play what arrives on this channel");
  }

  // OUT: port and channel
  ImGui::Dummy(ImVec2(0, 2));
  caption("PLAYS");
  {
    const bool none = t.out.port.name.empty();
    const bool missing = !none && !connected(t.out.port, engine_.outputs());
    const std::string label =
        none ? "(no output)" : rig_.displayName(midi::Direction::Out, t.out.port) + (missing ? " (off)" : "");
    ImGui::SetNextItemWidth(w);
    if (ImGui::BeginCombo("##out", fitText(label, w - 24).c_str(), ImGuiComboFlags_HeightLarge)) {
      for (const auto& p : engine_.outputs()) {
        const bool control = midi::isControlSurfacePort(p.ref.name);
        const auto name = rig_.displayName(midi::Direction::Out, p.ref);
        std::string item = name == p.ref.label() ? name : std::format("{}   ({})", name, p.ref.label());
        if (control) item += "  (control port)";
        if (ImGui::Selectable(item.c_str(), t.out.port == p.ref)) {
          t.out.port = p.ref;
          // Pick the instrument's profile (by the name you gave the port, or the port's own) if the track has none.
          if (t.profile.empty()) {
            const auto* pp = midi::profileForPort(rig_.profiles, rig_.portName(midi::Direction::Out, p.ref));
            if (!pp) pp = midi::profileForPort(rig_.profiles, p.ref.name);
            if (pp) t.profile = pp->id;
          }
          changed();
        }
      }
      if (missing) ImGui::TextDisabled("%s (not connected)", label.c_str());
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Output: %s", label.c_str());
    if (channelCombo("##outch", &t.outChannel, w, "Same channel", "Sends on the channel it came in on")) changed();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Channel the sound module listens on");
  }

  drawSoundSection(t, w);

  // KEYS: transpose and key range
  ImGui::Dummy(ImVec2(0, 2));
  caption("KEYS");
  {
    const float btn = ImGui::GetFrameHeight() * 1.2f;
    if (ImGui::Button("-12", ImVec2(btn, 0)) && t.transpose > -48) {
      t.transpose = std::max(-48, t.transpose - 12);
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Octave down");
    ImGui::SameLine(0, 2);
    ImGui::SetNextItemWidth(w - btn * 2 - 4);
    if (ImGui::DragInt("##tr", &t.transpose, 0.15f, -48, 48, t.transpose == 0 ? "0 st" : "%+d st"))
      changed();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Transpose in semitones (st); drag, or double-click to type");
    ImGui::SameLine(0, 2);
    if (ImGui::Button("+12", ImVec2(btn, 0)) && t.transpose < 48) {
      t.transpose = std::min(48, t.transpose + 12);
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Octave up");

    const auto lo = midi::noteName(t.lowNote), hi = midi::noteName(t.highNote);
    ImGui::SetNextItemWidth(half);
    if (ImGui::DragInt("##lo", &t.lowNote, 0.2f, 0, t.highNote, lo.c_str())) changed();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lowest key this track plays (for splits)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(half);
    if (ImGui::DragInt("##hi", &t.highNote, 0.2f, t.lowNote, 127, hi.c_str())) changed();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Highest key this track plays (for splits)");
  }

  // VELOCITY: scale and offset
  ImGui::Dummy(ImVec2(0, 2));
  caption("VELOCITY");
  ImGui::SetNextItemWidth(half);
  if (ImGui::DragInt("##vs", &t.velScale, 0.5f, 0, 400, "%d%%")) changed();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Velocity scale: 100%% = as played");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(half);
  if (ImGui::DragInt("##vo", &t.velOffset, 0.3f, -127, 127, "%+d")) changed();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Added to every velocity");

  ImGui::Dummy(ImVec2(0, 2));
  if (ImGui::Button("Message filter...", ImVec2(w, 0))) ImGui::OpenPopup("##filter");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Which kinds of MIDI message this track passes on");
  drawFilterPopup(t);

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
      if (ui::knob("pan", &v, d, text.c_str(), t.pan < 0 ? IM_COL32(90, 90, 100, 255) : 0, true, 64.0f / 127.0f)) {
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
    if (ui::fader("vol", &v, ImVec2(w, faderH), t.volume < 0 ? IM_COL32(90, 90, 100, 255) : colors.header, {},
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
    centeredText(profile ? std::format("{}: no volume", profile->name) : "-", w);
  }
  panel.end();

  ImGui::EndChild();
  ImGui::PopID();
}

void MidiView::drawSoundSection(midi::Track& t, float w) {
  const auto* profile = rig_.profile(t.profile);
  ImGui::Dummy(ImVec2(0, 2));
  caption("SOUND");
  ImGui::SetNextItemWidth(w);
  if (ImGui::BeginCombo("##profile", fitText(profile ? shortName(*profile) : "Generic", w - 24).c_str(),
                        ImGuiComboFlags_HeightLarge)) {
    if (ImGui::Selectable("Generic", !profile)) {
      t.profile.clear();
      changed();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("No patch list; program and bank are typed in as numbers");
    ImGui::Separator();
    using List = const std::vector<midi::InstrumentProfile>*;
    for (List list : std::array<List, 2>{&rig_.profiles, &midi::builtinProfiles()})
      for (const auto& p : *list)
        if (ImGui::Selectable(p.name.c_str(), profile == &p)) {
          t.profile = p.id;
          changed();
        }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Instrument: %s\nIts patch list, and whether it responds to volume and pan",
                      profile ? profile->name.c_str() : "Generic");

  if (profile && !profile->programChange) {
    ImGui::TextDisabled("%s", fitText("No program change", w).c_str());
    return;
  }
  if (ImGui::Button(fitText(patchText(profile, t), w - 8).c_str(), ImVec2(w, 0))) {
    search_.fill('\0');
    ImGui::OpenPopup("##patch");
  }
  const auto* cur = currentPatch(profile, t);
  if (cur && patchUnavailable(profile, *cur)) {  // the chosen patch's expansion isn't loaded: it won't play
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRect(a, b, IM_COL32(230, 160, 60, 255), 3.0f, 0, 1.5f);
  }
  if (ImGui::IsItemHovered()) {
    std::string tip = patchText(profile, t);
    if (cur) tip += std::format("\n{}{}", cur->group, cur->category.empty() ? "" : "  -  " + cur->category);
    if (cur && patchUnavailable(profile, *cur)) tip += "\nIts expansion isn't loaded on the INTEGRA-7: it won't play";
    tip += "\nClick to choose a patch";
    ImGui::SetTooltip("%s", tip.c_str());
  }
  drawPatchPopup(t);
}

void MidiView::drawPatchPopup(midi::Track& t) {
  ImGui::SetNextWindowSizeConstraints(ImVec2(320, 120), ImVec2(520, 560));
  if (!ImGui::BeginPopup("##patch")) return;
  const auto* profile = rig_.profile(t.profile);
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

void MidiView::drawFilterPopup(midi::Track& t) {
  if (!ImGui::BeginPopup("##filter")) return;
  ImGui::TextDisabled("This track passes on:");
  auto& p = t.pass;
  const std::array items{std::tuple{"Notes", &p.notes, "Note on and off"},
                         std::tuple{"Controllers (CC)", &p.cc, "Mod wheel, sustain pedal, knobs ..."},
                         std::tuple{"Pitch bend", &p.pitchBend, ""},
                         std::tuple{"Aftertouch", &p.aftertouch, "Channel and polyphonic pressure"},
                         std::tuple{"Program change", &p.program, "Patch changes sent from the keyboard"},
                         std::tuple{"System exclusive (sysex)", &p.sysex, "Device-specific data; off by default"},
                         std::tuple{"Clock and transport", &p.realtime, "MIDI clock, start/stop; off by default"}};
  for (auto [label, flag, tip] : items) {
    if (ImGui::Checkbox(label, flag)) changed();
    if (*tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
  }
  ImGui::EndPopup();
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
  ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(40, 40, 46, 255));
  if (ImGui::Button(rig_.tracks.empty() ? "+  Add a MIDI track\n\nPlay a keyboard\nthrough a sound module" : "+\nAdd\ntrack",
                    ImVec2(rig_.tracks.empty() ? 200.0f : 64.0f, std::min(height, 160.0f))))
    addTrack();
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("A new MIDI track: from All MIDI In to a sound module");
}

}  // namespace oqm::desktop
