// Settings > Calibration: the interface's input levels (gain, trim, PAD) under a name, the
// target each input's loudest playing should peak at, a live check against it, and the knobs
// only a hand can turn. Applied only when asked: to the mix now, or to chosen scenes.

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <numbers>

#include "calibration_page.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/platform/levels.hpp"
#include "midi_view.hpp"
#include "tormix/surface/calibration.hpp"

namespace tormix::desktop {

namespace {
using surface::Advice;
using surface::Calibration;

std::string nowText() { return platform::localTime("%Y-%m-%d %H:%M"); }

std::string channelName(const Channel& ch) { return ch.userLabel.empty() ? ch.hardwareLabel : ch.userLabel; }

// "trim +6.0 dB", "gain 20 dB, PAD": the levels in the device's own units.
std::string levelText(const MixerSession& s, const Channel& ch, const std::map<std::string, float>& values) {
  std::string out;
  for (const auto& key : {"gain", "trim", "pad"}) {
    auto it = values.find(key);
    if (it == values.end()) continue;
    const auto* p = s.param(std::format("{}.{}", ch.id, key));
    std::string part;
    if (std::string_view(key) == "pad") {
      if (it->second < 0.5f) continue;
      part = "PAD";
    } else {
      const double db = p ? p->info.min + it->second * (p->info.max - p->info.min) : it->second;
      part = std::string_view(key) == "trim" ? std::format("trim {:+.1f}", db) : std::format("gain {:.0f}", db);  // dB
    }
    out += (out.empty() ? "" : " · ") + part;
  }
  return out.empty() ? std::string("-") : out;
}

std::map<std::string, float> currentValues(const MixerSession& s, const Channel& ch) {
  std::map<std::string, float> v;
  for (const auto& key : surface::levelKeys(s, ch))
    if (auto f = s.getFloat(std::format("{}.{}", ch.id, key))) v[key] = *f;
  return v;
}

bool iconButton(const char* id, ui::Icon icon, const char* tip, bool enabled = true, float size = 0.0f) {
  ImGui::BeginDisabled(!enabled);
  const float sz = size > 0.0f ? size : ImGui::GetFrameHeight() * 1.25f;
  const bool clicked = ui::iconToggle(id, icon, false, ImVec2(sz, sz), kNeutralOn);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tip);
  return clicked;
}

ImU32 verdictColor(Advice::Verdict v) {
  switch (v) {
    case Advice::Verdict::Ok: return theme::kMeterGreen;
    case Advice::Verdict::Low:
    case Advice::Verdict::High: return theme::kStateWarning;
    case Advice::Verdict::Clipping: return theme::kMeterClip;
    case Advice::Verdict::Nothing: break;
  }
  return theme::kTextMuted;
}

// A level bar: the level now, the held peak (tick) and the target (line). Click: forget the peak.
bool peakBar(const char* id, float nowDb, float peakDb, double targetDb, float width) {
  const float h = ImGui::GetFrameHeight() * 0.55f;
  const ImVec2 a = ImGui::GetCursorScreenPos();
  const float pad = (ImGui::GetFrameHeight() - h) * 0.5f;
  const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, ImGui::GetFrameHeight()));
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 p0(a.x, a.y + pad), p1(a.x + width, a.y + pad + h);
  auto x = [&](double db) {
    return p0.x + width * static_cast<float>(std::clamp((db - ui::kMeterFloorDb) / -ui::kMeterFloorDb, 0.0, 1.0));
  };
  dl->AddRectFilled(p0, p1, theme::kSurfaceWell, 2.0f);
  if (nowDb > ui::kMeterFloorDb) {
    const ImU32 col = nowDb >= -0.5f ? theme::kMeterClip : nowDb > targetDb + surface::kToleranceDb ? theme::kMeterYellow : theme::kMeterGreen;
    dl->AddRectFilled(p0, ImVec2(x(nowDb), p1.y), col, 2.0f);
  }
  if (peakDb > ui::kMeterFloorDb) dl->AddLine(ImVec2(x(peakDb), p0.y - 1), ImVec2(x(peakDb), p1.y + 1), theme::kMeterPeak, 2.0f);
  dl->AddLine(ImVec2(x(targetDb), p0.y - 3), ImVec2(x(targetDb), p1.y + 3), theme::kBrandSpark, 1.5f);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Now %.1f dBFS, peak %.1f, target %.1f (orange line)\nClick to forget the peak and measure again",
                      nowDb, peakDb, targetDb);
  return clicked;
}

// A small dial on a table row, a frame high: drag up/down (Shift = fine) or the wheel.
// `solid` false = hollow (nothing noted yet). True when *v changed.
bool miniDial(const char* id, float* v, bool solid, ImU32 arc) {
  const float d = ImGui::GetFrameHeight();
  const ImVec2 a = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(id, ImVec2(d, d));
  const auto& io = ImGui::GetIO();
  float nv = *v;
  if (ImGui::IsItemActive() && io.MouseDelta.y != 0.0f) nv -= io.MouseDelta.y * (io.KeyShift ? 0.001f : 0.006f);
  if (ImGui::IsItemHovered()) {
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    if (io.MouseWheel != 0.0f) nv += io.MouseWheel * 0.02f;
  }
  nv = std::clamp(nv, 0.0f, 1.0f);
  const bool changed = nv != *v;
  *v = nv;
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 c(a.x + d * 0.5f, a.y + d * 0.5f);
  const float r = d * 0.36f;
  constexpr float kPi = std::numbers::pi_v<float>;
  // Clock angle: 0 = 7 o'clock (210 degrees from 12), 1 = 5 o'clock; screen angle = clock - 90.
  auto ang = [&](float t) { return (210.0f + t * 300.0f - 90.0f) * kPi / 180.0f; };
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  if (solid) {
    dl->PathArcTo(c, r + 2.5f, ang(0.0f), ang(1.0f), 24);
    dl->PathStroke(theme::kKnobTrack, ImDrawFlags_None, 2.0f);
    dl->PathArcTo(c, r + 2.5f, ang(0.0f), ang(*v), 24);
    dl->PathStroke(arc, ImDrawFlags_None, 2.0f);
    dl->AddCircleFilled(c, r, hot ? theme::kControlHover : theme::kControl, 20);
    dl->AddLine(c, ImVec2(c.x + std::cos(ang(*v)) * r, c.y + std::sin(ang(*v)) * r), theme::kKnobPointer, 2.0f);
  } else {
    dl->AddCircle(c, r, hot ? theme::kText : theme::kTextMuted, 20, 1.2f);
    dl->AddLine(c, ImVec2(c.x + std::cos(ang(*v)) * r * 0.7f, c.y + std::sin(ang(*v)) * r * 0.7f), theme::kTextMuted, 1.2f);
  }
  return changed;
}

// Text into a std::string, through a fixed buffer.
bool editText(const char* id, const char* hint, std::string& text, float width) {
  std::array<char, 48> buf{};
  text.copy(buf.data(), buf.size() - 1);
  ImGui::SetNextItemWidth(width);
  if (!ImGui::InputTextWithHint(id, hint, buf.data(), buf.size())) return false;
  text = buf.data();
  return true;
}
}  // namespace

std::vector<surface::HandKnob> CalibrationPage::suggestedKnobs(const std::string& backend, const DeviceModel& m, const Channel& ch,
                                                   const std::string& instrument) const {
  std::vector<surface::HandKnob> out;
  // Through a link: the Scarlett input its ADAT output carries, or the gear's channel.
  for (const auto& l : layouts_.links) {
    if (l.to != backend) continue;
    const auto first = std::ranges::find(m.inputs, l.toFirst, &Channel::hardwareLabel);
    const auto self = std::ranges::find(m.inputs, ch.number, &Channel::number);
    if (first == m.inputs.end() || self == m.inputs.end()) continue;
    const auto k = self - first;
    if (k < 0 || k >= l.count) continue;
    if (const auto* g = layouts_.gearFor(l.from)) {
      out.push_back({g->name, std::format("Gain {}", k + 1), 0.5f, ch.number});
    } else if (const auto* src = devices_.sessionFor(l.from); src && src->model()) {
      if (const auto* p = src->param(l.fromPrefix + std::to_string(k + 1))) {
        const auto from = formatValue(*p);  // "Analogue in 3"
        const auto at = from.find(" in ");
        if (from.starts_with("Analog") && at != std::string::npos) {
          const auto& dev = src->model()->info.name;
          out.push_back({dev.find("Scarlett") != std::string::npos ? std::string("Scarlett") : dev,
                         std::format("Gain {}", from.substr(at + 4)), 0.5f, ch.number});
        }
      }
    }
    break;
  }
  // The instrument's own output (not a microphone's).
  if (!instrument.empty() && instrument.find("Mic") == std::string::npos && instrument.find("mic") == std::string::npos)
    out.push_back({instrument, "Output", 0.5f, ch.number});
  return out;
}

namespace {

// Store: the interface's levels, and the levels devices take over MIDI that come back on it.
Calibration captureCalibration(const MidiView& midi, MixerSession& s, const DeviceModel& m, const Calibration& base) {
  auto c = surface::capture(s, base, nowText());
  c.levels.clear();
  for (const auto& l : midi.midiLevels()) {
    const auto prefix = std::format("in:{}:", m.info.id);
    if (!l.value || !l.returnChannel.starts_with(prefix)) continue;
    int channel = 0;
    const std::string_view rest = std::string_view(l.returnChannel).substr(prefix.size());
    if (std::from_chars(rest.data(), rest.data() + rest.size(), channel).ec != std::errc{}) continue;
    c.levels.push_back({l.port, l.name, *l.value, l.max, channel});
  }
  return c;
}

// Stored device levels that differ from the device now (known values only): {port, stored value}.
std::vector<std::pair<std::string, int>> midiLevelDiffs(const MidiView& midi, const Calibration& c) {
  std::vector<std::pair<std::string, int>> out;
  for (const auto& l : midi.midiLevels())
    for (const auto& st : c.levels)
      if (st.port == l.port && l.value && *l.value != st.value) out.emplace_back(st.port, st.value);
  return out;
}

// The name popup ("##calname"), opened with `start` in its field.
void openNamePopup(std::array<char, 48>& name, const std::string& start) {
  name.fill(0);
  start.copy(name.data(), name.size() - 1);
  ImGui::OpenPopup("##calname");
}

}  // namespace

struct CalibrationPage::DeviceLevelList {
  std::vector<MidiView::MidiLevel> list;
};

// A row of the inputs table: an input or stereo pair, and what sets its level.
struct CalibrationPage::CalibrationRow {
  const Channel* ch = nullptr;
  const Channel* partner = nullptr;   // a stereo pair's second half
  std::vector<const Channel*> chans;  // ch, and the partner
  surface::CalibratedInput* in = nullptr;  // in the calibration; nullptr: not yet
  double target = surface::kDefaultTargetDb;
  std::vector<std::string> keys;                      // what Tormix sets on the interface ("gain", "trim", "pad")
  const MidiView::MidiLevel* midiLevel = nullptr;     // a device's level over MIDI that comes back on it
  std::string name;
  // The knobs only a hand can turn on the way in: suggested ones (`knob`), and as noted in the
  // calibration (`stored`).
  struct Knob {
    surface::HandKnob knob;
    surface::HandKnob* stored = nullptr;
  };
  std::vector<Knob> knobs;
};

std::string CalibrationPage::calibrationDevice(const Calibration* cal) const {
  std::string backend = cal ? cal->device : std::string{};
  if (backend.empty())
    for (const auto& d : devices_)
      if (const auto& m = d.session->model(); m && (d.backend == "quantum" || m->caps.preamps)) {
        backend = d.backend;
        break;
      }
  return backend;
}

void CalibrationPage::draw() {
  auto& cals = layouts_.calibrations;
  if (calIndex_ >= cals.size()) calIndex_ = cals.empty() ? 0 : cals.size() - 1;
  Calibration* cal = cals.empty() ? nullptr : &cals[calIndex_];
  // The interface: the calibration's own, else the first with gains or trims (the Quantum).
  const std::string backend = calibrationDevice(cal);
  MixerSession* s = devices_.sessionFor(backend);
  const DeviceModel* m = s && s->model() ? &*s->model() : nullptr;
  if (ImGui::IsWindowAppearing() || calReadAt_ < 0 || ImGui::GetTime() - calReadAt_ > 5.0) {  // turned on the device?
    midi_.readMidiLevels();
    calReadAt_ = ImGui::GetTime();
  }

  caption("CALIBRATION");
  ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextMuted);
  ImGui::TextWrapped("Input levels only (gain, trim, PAD, and a device's own level over MIDI where it has one), never the mix or 48V. Applied only when you ask.");
  ImGui::PopStyleColor();
  ImGui::Spacing();

  drawCalibrationPicker(cal, backend, s, m);
  const bool ready = cal && m;
  const auto diff = ready ? surface::differences(*cal, *s) : std::vector<surface::LevelChange>{};
  const auto mdiff = ready ? midiLevelDiffs(midi_, *cal) : std::vector<std::pair<std::string, int>>{};
  drawCalibrationActions(cal, backend, s, m, diff, mdiff);

  if (!m) {
    ImGui::Spacing();
    ImGui::TextDisabled("No audio interface with input levels is connected.");
    return;
  }
  drawCalibrationStatus(cal, *m, diff.size() + mdiff.size());
  drawCalibrationTable(cal, backend, *s, *m, diff);
}

void CalibrationPage::drawCalibrationPicker(Calibration*& cal, const std::string& backend, MixerSession* s, const DeviceModel* m) {
  auto& cals = layouts_.calibrations;
  // Which calibration, and what to do with it.
  if (ui::dropButton("##calpick", cal ? cal->name : std::string("None yet"), 180, {.icon = ui::Icon::Calibrate}))
    ImGui::OpenPopup("##calpicklist");
  if (ImGui::BeginPopup("##calpicklist")) {
    for (std::size_t i = 0; i < cals.size(); ++i)
      if (ui::dropItem(std::format("##c{}", i).c_str(), cals[i].name, cals[i].stored, i == calIndex_)) {
        calIndex_ = i;
        calPeak_.clear();
        ImGui::CloseCurrentPopup();
      }
    if (cals.empty()) ImGui::TextDisabled("No calibration yet: + reads the interface");
    ImGui::EndPopup();
  }
  ImGui::SameLine();
  if (iconButton("##calnew", ui::Icon::Plus, "New calibration\nReads the interface's input levels now", m != nullptr)) {
    Calibration c{.name = cals.empty() ? "Studio" : std::format("Calibration {}", cals.size() + 1), .device = backend};
    if (cal) {  // the targets and knobs carry over: a "live" one starts from the "studio" one
      for (const auto& in : cal->inputs) c.inputs.push_back({.number = in.number, .targetDb = in.targetDb});
      c.knobs = cal->knobs;
    }
    cals.push_back(captureCalibration(midi_, *s, *m, c));
    calIndex_ = cals.size() - 1;
    cal = &cals.back();
    markLayoutDirty();
    status_ = std::format("Calibration \"{}\" stored from {}", cal->name, m->info.name);
    openNamePopup(calName_, cal->name);
  }
}

void CalibrationPage::drawCalibrationActions(Calibration*& cal, const std::string& backend, MixerSession* s, const DeviceModel* m,
                                 const std::vector<surface::LevelChange>& diff,
                                 const std::vector<std::pair<std::string, int>>& mdiff) {
  auto& cals = layouts_.calibrations;
  const bool ready = cal && m;
  ImGui::SameLine();
  if (iconButton("##calstore", ui::Icon::Backup, "Store\nRead the interface's input levels into this calibration now", ready)) {
    *cal = captureCalibration(midi_, *s, *m, *cal);
    markLayoutDirty();
    status_ = std::format("Calibration \"{}\" stored", cal->name);
  }
  ImGui::SameLine();
  if (iconButton("##calapply", ui::Icon::Restore,
                 "Apply now\nSet the inputs' gain, trim and PAD (and the devices' MIDI levels) to this calibration.\nFaders, pan, mutes and sends stay.",
                 ready && (!diff.empty() || !mdiff.empty()) && !calJob_)) {
    int n = surface::apply(*cal, *s);
    for (const auto& [port, value] : mdiff) {
      midi_.setMidiLevel(port, value);
      ++n;
    }
    status_ = std::format("Calibration \"{}\" applied: {} setting{} changed", cal->name, n, n == 1 ? "" : "s");
  }
  ImGui::SameLine();
  const bool hasScenes = m && !s->scenes().empty();
  if (iconButton("##calscenes", ui::Icon::Scenes,
                 "Apply to scenes...\nRecall each scene you tick, set its input levels, store it again,\nthen return to the scene you were on",
                 ready && hasScenes && !calJob_))
    ImGui::OpenPopup("##calscenelist");
  ImGui::SameLine();
  if (iconButton("##calrename", ui::Icon::Names, "Rename", cal != nullptr && !calJob_)) openNamePopup(calName_, cal->name);
  ImGui::SameLine();
  if (iconButton("##caldelete", ui::Icon::Trash, "Delete this calibration", cal != nullptr && !calJob_)) ImGui::OpenPopup("##caldel");
  ImGui::SameLine();
  if (iconButton("##calpeaks", ui::Icon::Undo, "Forget the measured peaks\nThen play each source at its loudest", !calPeak_.empty()))
    calPeak_.clear();

  if (ImGui::BeginPopup("##calname")) {
    caption("NAME");
    ImGui::SetNextItemWidth(200);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("##n", calName_.data(), calName_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string name = calName_.data();
    const bool taken = std::ranges::any_of(cals, [&](const Calibration& c) { return &c != cal && c.name == name; });
    if (taken) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "That name is taken");
    if (enter && cal && !name.empty() && !taken) {
      cal->name = name;
      markLayoutDirty();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("##caldel")) {
    if (cal) ImGui::Text("Delete \"%s\"? The interface keeps its levels.", cal->name.c_str());
    if (iconButton("##caldelyes", ui::Icon::Trash, "Delete it") && cal) {
      status_ = std::format("Calibration \"{}\" deleted", cal->name);
      cals.erase(cals.begin() + static_cast<std::ptrdiff_t>(calIndex_));
      calIndex_ = 0;
      cal = cals.empty() ? nullptr : &cals[0];
      markLayoutDirty();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("##calscenelist")) {
    caption("APPLY TO SCENES");
    for (const auto& sc : s->scenes()) {
      bool on = calScenes_.contains(sc);
      if (ImGui::Checkbox(sc.c_str(), &on)) {
        if (on) calScenes_.insert(sc);
        else calScenes_.erase(sc);
      }
    }
    std::vector<std::string> picked;
    for (const auto& sc : s->scenes())
      if (calScenes_.contains(sc)) picked.push_back(sc);
    ImGui::Spacing();
    if (iconButton("##calscenego", ui::Icon::Scenes,
                   s->lastScene().empty()
                       ? "Apply\nEach ticked scene is recalled, gets these input levels and is stored again.\nIts faders and sends stay as they were.\nThe mix now is not a known scene: you end on the last one."
                       : "Apply\nEach ticked scene is recalled, gets these input levels and is stored again.\nIts faders and sends stay as they were.\nUnsaved changes to the mix now are lost.",
                   cal && !picked.empty())) {
      calJob_ = CalibrationJob{.calibration = cal->name, .device = backend, .returnTo = s->lastScene(), .scenes = picked};
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu ticked", picked.size());
    ImGui::EndPopup();
  }
}

void CalibrationPage::drawCalibrationStatus(const Calibration* cal, const DeviceModel& m, std::size_t differences) {
  // Where it stands.
  ImGui::Spacing();
  if (calJob_) {
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Applying to scenes: %zu of %zu (%s)",
                       std::min(calJob_->next + 1, calJob_->scenes.size()), calJob_->scenes.size(),
                       calJob_->next < calJob_->scenes.size() ? calJob_->scenes[calJob_->next].c_str() : "returning");
  } else if (cal) {
    ImGui::TextDisabled("Stored %s on %s.", cal->stored.c_str(), m.info.name.c_str());
    ImGui::SameLine();
    const std::size_t n = differences;
    if (n == 0) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kMeterGreen), "The rig matches it.");
    else
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%zu setting%s differ%s from it now.", n,
                         n == 1 ? "" : "s", n == 1 ? "s" : "");
  } else {
    ImGui::TextDisabled("Set each input so its loudest playing peaks near -10 dBFS, then + stores the levels.");
  }
  ImGui::Spacing();
}

CalibrationPage::CalibrationRow CalibrationPage::calibrationRow(const Channel& ch, Calibration* cal, const std::string& backend, const MixerSession& s,
                                        const DeviceModel& m, const DeviceLevelList& levels) const {
  auto midiLevelOn = [&](int number) -> const MidiView::MidiLevel* {
    const auto id = std::format("in:{}:{}", m.info.id, number);
    for (const auto& l : levels.list)
      if (l.returnChannel == id) return &l;
    return nullptr;
  };
  CalibrationRow row;
  row.ch = &ch;
  if (ch.stereoPartner)
    for (const auto& c : m.inputs)
      if (c.number == *ch.stereoPartner) row.partner = &c;
  const Channel* partner = row.partner;
  row.chans = {&ch};
  if (partner) row.chans.push_back(partner);
  row.in = cal ? cal->input(ch.number) : nullptr;
  row.target = row.in ? row.in->targetDb : surface::kDefaultTargetDb;
  row.keys = surface::levelKeys(s, ch);
  row.midiLevel = midiLevelOn(ch.number) ? midiLevelOn(ch.number) : partner ? midiLevelOn(partner->number) : nullptr;
  row.name = channelName(ch);
  if (partner)
    for (const char* tail : {" L", " l", " 1"})
      if (row.name.size() > 2 && row.name.ends_with(tail)) row.name.resize(row.name.size() - 2);
  // The knobs only a hand can turn on the way in: the ones Tormix knows of (the Scarlett's
  // or the Ultragain's gain, from the links and routing; the instrument's own output), as
  // noted in the calibration, plus any the user added.
  auto& knobs = row.knobs;
  const auto& name = row.name;
  for (auto& k : suggestedKnobs(backend, m, ch, row.midiLevel || !row.keys.empty() ? std::string{} : name))
    knobs.push_back({std::move(k)});
  if (partner)  // the pair's other half: its own gain knob, when it has another
    for (auto& k : suggestedKnobs(backend, m, *partner, {}))
      if (std::ranges::none_of(knobs, [&](const CalibrationRow::Knob& r) { return r.knob.device == k.device && r.knob.knob == k.knob; }))
        knobs.insert(knobs.begin() + 1, {std::move(k)});
  if (!row.keys.empty() && name.find("Mic") == std::string::npos && name.find("mic") == std::string::npos)
    knobs.push_back({{name, "Output", 0.5f, ch.number}});  // a line input: the instrument's own output
  if (cal)
    for (auto& k : cal->knobs) {
      if (k.input != ch.number && !(partner && k.input == partner->number)) continue;
      auto it = std::ranges::find_if(knobs, [&](const CalibrationRow::Knob& r) { return !r.stored && r.knob.device == k.device && r.knob.knob == k.knob; });
      if (it != knobs.end()) it->stored = &k;
      else knobs.push_back({k, &k});
    }
  return row;
}

void CalibrationPage::drawCalibrationTable(Calibration* cal, const std::string& backend, MixerSession& s, const DeviceModel& m,
                               const std::vector<surface::LevelChange>& diff) {
  // The instruments: a row per input or stereo pair, what sets its level, the target and the check.
  const auto& layout = layouts_.forDevice(m.info.id);
  const DeviceLevelList midiLevels{midi_.midiLevels()};
  constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY |
                                     ImGuiTableFlags_BordersInnerH;
  if (!ImGui::BeginTable("##calinputs", 7, kFlags, ImVec2(0, std::max(150.0f, ImGui::GetContentRegionAvail().y - 4.0f)))) return;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed, 84);
  ImGui::TableSetupColumn("Tormix sets", ImGuiTableColumnFlags_WidthFixed, 120);
  ImGui::TableSetupColumn("By hand", ImGuiTableColumnFlags_WidthFixed);  // fits its widest row
  ImGui::TableSetupColumn("Target", ImGuiTableColumnFlags_WidthFixed, 56);
  ImGui::TableSetupColumn("Peak", ImGuiTableColumnFlags_WidthFixed, 128);
  ImGui::TableSetupColumn("Check", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("##fix", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight() * 1.3f);
  ImGui::TableHeadersRow();
  for (const auto& ch : m.inputs) {
    if (ch.kind == ChannelKind::Playback) continue;
    if (ch.stereoPartner && *ch.stereoPartner < ch.number) continue;  // the pair's second half: in the first's row
    auto lc = layout.channels.find(ch.number);
    if (lc != layout.channels.end() && !lc->second.visible) continue;  // hidden in the mixer: not in use
    auto row = calibrationRow(ch, cal, backend, s, m, midiLevels);
    ImGui::PushID(ch.number);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(fitText(row.name, 82).c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s (%s%s)", row.name.c_str(), ch.hardwareLabel.c_str(),
                        row.partner ? std::format(" + {}", row.partner->hardwareLabel).c_str() : "");
    ImGui::TableNextColumn();
    drawLevelSetters(row, cal, s, m, diff);
    ImGui::TableNextColumn();
    drawHandKnobs(row, cal);
    drawCalibrationCheck(row, cal, s);
    ImGui::PopID();
  }
  ImGui::EndTable();
}

void CalibrationPage::drawLevelSetters(const CalibrationRow& row, const Calibration* cal, const MixerSession& s, const DeviceModel& m,
                           const std::vector<surface::LevelChange>& diff) {
  // What Tormix sets of its level, on one line: the interface's own gain/trim (as text), and the
  // device's level over MIDI (a small dial).
  const Channel& ch = *row.ch;
  const Channel* partner = row.partner;
  const auto* in = row.in;
  const auto* midiLevel = row.midiLevel;
  bool first = true;
  auto next = [&] {
    if (!first) ImGui::SameLine(0, 12);
    first = false;
  };
  if (!row.keys.empty()) {
    next();
    ImGui::AlignTextToFramePadding();
    const bool differs = std::ranges::any_of(diff, [&](const auto& d) {
      return d.number == ch.number || (partner && d.number == partner->number);
    });
    const auto now = levelText(s, ch, currentValues(s, ch));
    const auto stored = in ? levelText(s, ch, in->values) : std::string{};
    if (differs) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", stored.c_str());
    else ImGui::TextUnformatted((in ? stored : now).c_str());
    if (ImGui::IsItemHovered()) {
      const auto tip = differs ? std::format("Stored: {} dB\nNow: {} dB\nApply now sets it back", stored, now)
                       : in    ? std::format("{} dB on the {}: Tormix sets it", stored, m.info.name)
                               : std::format("Not in this calibration yet ({} dB now): Store reads it", now);
      ImGui::SetTooltip("%s", tip.c_str());
    }
  }
  if (midiLevel) {
    next();
    const auto* stored = cal ? cal->levelFor(ch.number) : nullptr;
    if (!stored && cal && partner) stored = cal->levelFor(partner->number);
    if (midiLevel->value) {
      const bool dragging = calDialPort_ == midiLevel->port;
      float v = dragging ? calDial_ : static_cast<float>(*midiLevel->value) / static_cast<float>(midiLevel->max);
      const bool differs = stored && stored->value != *midiLevel->value;
      const bool turned = miniDial("##lvl", &v, true, differs ? theme::kStateWarning : theme::kKnobArc);
      const bool hovered = ImGui::IsItemHovered();
      if (ImGui::IsItemActive()) {
        calDialPort_ = midiLevel->port;
        calDial_ = v;
      } else if (dragging) {
        calDialPort_.clear();
      }
      if (turned) midi_.setMidiLevel(midiLevel->port, static_cast<int>(std::lround(v * static_cast<float>(midiLevel->max))));
      ImGui::SameLine(0, 4);
      ImGui::AlignTextToFramePadding();
      ImGui::Text("%d", *midiLevel->value);
      if (hovered || ImGui::IsItemHovered())
        ImGui::SetTooltip("%s %s: %d of %d\nTormix sets it over MIDI; drag to turn it%s", midiLevel->port.c_str(), midiLevel->name.c_str(),
                          *midiLevel->value, midiLevel->max, stored ? std::format("\nStored: {}", stored->value).c_str() : "\nStore keeps it");
    } else {
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("...");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reading the %s's %s", midiLevel->port.c_str(), midiLevel->name.c_str());
    }
  }
}

void CalibrationPage::drawHandKnobs(CalibrationRow& row, Calibration* cal) {
  // The hand knobs: hollow until noted; turning one notes where it points. Right-click: rename or forget.
  const auto& name = row.name;
  auto& knobs = row.knobs;
  bool first = true;
  auto next = [&] {
    if (!first) ImGui::SameLine(0, 12);
    first = false;
  };
  bool listChanged = false;  // cal->knobs grew or shrank: the rest waits for the next frame
  for (std::size_t i = 0; i < knobs.size() && i < 3 && !listChanged; ++i) {
    auto& rk = knobs[i];
    auto& k = rk.stored ? *rk.stored : rk.knob;
    next();
    std::string shortName = k.device == name ? k.knob : k.device;
    if (k.device != name && k.knob.starts_with("Gain ")) shortName += " " + k.knob.substr(5);
    ImGui::PushID(static_cast<int>(i));
    float pos = k.position;
    const bool turned = miniDial("##hand", &pos, rk.stored != nullptr, theme::kTextMuted);
    bool hovered = ImGui::IsItemHovered();
    const bool rightClick = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    ImGui::SameLine(0, 4);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", shortName.c_str());
    hovered = hovered || ImGui::IsItemHovered();
    if (hovered)
      ImGui::SetTooltip("%s %s, turned by hand: %s\nDrag the dial to note where it points (Shift = fine)\nRight-click to rename or forget",
                        k.device.c_str(), k.knob.c_str(), rk.stored ? surface::clockText(k.position).c_str() : "not noted yet");
    if (turned && cal) {
      if (!rk.stored) {
        auto noted = k;
        noted.position = pos;
        cal->knobs.push_back(std::move(noted));
        listChanged = true;
      } else {
        rk.stored->position = pos;
      }
      markLayoutDirty();
    }
    if (rightClick && cal) {
      if (!rk.stored) {
        cal->knobs.push_back(k);
        markLayoutDirty();
        listChanged = true;
      }
      ImGui::OpenPopup("##knobedit");
    }
    if (rk.stored && !listChanged && ImGui::BeginPopup("##knobedit")) {
      caption("THE KNOB");
      if (editText("##dev", "Device", rk.stored->device, 160)) markLayoutDirty();
      if (editText("##knob", "Knob", rk.stored->knob, 160)) markLayoutDirty();
      if (iconButton("##knobdel", ui::Icon::Trash, "Forget this knob")) {
        const auto* gone = rk.stored;
        std::erase_if(cal->knobs, [&](const surface::HandKnob& x) { return &x == gone; });
        markLayoutDirty();
        listChanged = true;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }
  if (first && cal && row.keys.empty() && !row.midiLevel) {  // nothing known: a knob can be noted
    if (iconButton("##knobadd", ui::Icon::Plus, "Note the knob that sets this level by hand", true, ImGui::GetFrameHeight())) {
      cal->knobs.push_back({"Device", "Level", 0.5f, row.ch->number});
      markLayoutDirty();
    }
  }
}

void CalibrationPage::drawCalibrationCheck(const CalibrationRow& row, Calibration* cal, MixerSession& s) {
  const Channel& ch = *row.ch;
  auto* in = row.in;
  const double target = row.target;
  const auto* midiLevel = row.midiLevel;
  ImGui::TableNextColumn();
  if (in) {
    float t = static_cast<float>(in->targetDb);
    ImGui::SetNextItemWidth(52);
    if (ImGui::DragFloat("##target", &t, 0.1f, -30.0f, -1.0f, "%.1f")) {
      in->targetDb = std::round(t * 10.0f) / 10.0f;
      if (row.partner)
        if (auto* p = cal->input(row.partner->number)) p->targetDb = in->targetDb;
      markLayoutDirty();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Target (dBFS): what the loudest playing should peak at.\nDouble-click to type; -10 is the rig's level.");
  } else {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%.1f", target);
  }
  // The live check: the louder side now, and the peak held since the last reset.
  ImGui::TableNextColumn();
  float nowDb = -120.0f;
  for (const auto* c : row.chans) {
    const float lin = s.meter(c->id).value_or(0.0f);
    nowDb = std::max(nowDb, platform::gainToDb(lin));
  }
  float& peak = calPeak_.try_emplace(ch.number, -120.0f).first->second;
  peak = std::max(peak, nowDb);
  if (peakBar("##peak", nowDb, peak, target, 88)) peak = -120.0f;
  ImGui::SameLine(0, 4);
  if (peak > ui::kMeterFloorDb) ImGui::Text("%.1f", peak);
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  std::string what;
  if (std::ranges::contains(row.keys, "gain")) what = "the gain";
  else if (std::ranges::contains(row.keys, "trim")) what = "the trim";
  else if (midiLevel) what = std::format("the {}'s {}", midiLevel->port, midiLevel->name);
  else if (!row.knobs.empty()) what = std::format("the {}'s {}", row.knobs.front().knob.device, row.knobs.front().knob.knob);
  const auto advice = surface::advise(peak, target, what);
  if (advice.verdict != Advice::Verdict::Nothing) {  // silent rows stay empty: play to see
    ImGui::PushStyleColor(ImGuiCol_Text, verdictColor(advice.verdict));
    ImGui::TextWrapped("%s", advice.text.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::TableNextColumn();
  // Tormix turns it itself where it can (not from a clipped peak: that one is unknown).
  if (advice.verdict == Advice::Verdict::High || advice.verdict == Advice::Verdict::Low) {
    if (auto c = surface::correction(s, ch, advice.offDb)) {
      const auto tip = std::format("Set the {} {} {:.1f} dB\nThen play again; Store keeps it", c->key,
                                   c->movedDb > 0 ? "down" : "up", std::abs(c->movedDb));
      if (iconButton("##fix", ui::Icon::Tools, tip.c_str(), true, ImGui::GetFrameHeight())) {
        for (const auto* x : row.chans)
          setParam(s, std::format("{}.{}", x->id, c->key), c->to);
        peak = -120.0f;
      }
    } else if (midiLevel && midiLevel->value && row.keys.empty()) {
      if (auto to = surface::levelCorrection(*midiLevel->value, midiLevel->max, advice.offDb)) {
        const auto tip = std::format("Set the {}'s {} to {} (now {})\nAbout {:.0f} dB; then play again, Store keeps it", midiLevel->port,
                                     midiLevel->name, *to, *midiLevel->value, -advice.offDb);
        if (iconButton("##fix", ui::Icon::Tools, tip.c_str(), true, ImGui::GetFrameHeight())) {
          midi_.setMidiLevel(midiLevel->port, *to);
          peak = -120.0f;
        }
      }
    }
  }
}

bool CalibrationPage::busyWithScenes(const MixerSession& s) {
  if (!calJob_ || devices_.sessionFor(calJob_->device) != &s) return false;
  status_ = "Wait a moment: the calibration is being applied to the scenes";
  return true;
}

// Apply to scenes, a step at a time: recall, let the interface send its values, set the
// input levels, store under the same name; at the end, back to the scene it started on.
void CalibrationPage::step() {
  if (!calJob_) return;
  auto& job = *calJob_;
  MixerSession* s = devices_.sessionFor(job.device);
  auto cal = std::ranges::find(layouts_.calibrations, job.calibration, &Calibration::name);
  if (!s || !s->connected() || cal == layouts_.calibrations.end()) {
    status_ = "Applying the calibration to scenes stopped: the interface or the calibration is gone";
    calJob_.reset();
    return;
  }
  using namespace std::chrono_literals;
  const auto now = std::chrono::steady_clock::now();
  // The device can still load another scene by itself or for another program: that mix must not
  // be stored under this scene's name.
  auto sceneGone = [&] {
    if (s->lastScene() == job.scenes[job.next]) return false;
    status_ = std::format("Applying the calibration to scenes stopped: \"{}\" isn't the scene loaded. It is as it was stored",
                          job.scenes[job.next]);
    calJob_.reset();
    return true;
  };
  switch (job.step) {
    case CalibrationJob::Step::Recall:
      if (job.next > 0 && now - job.at < 700ms) break;  // let the store finish
      if (job.next >= job.scenes.size()) {
        job.step = CalibrationJob::Step::Return;
        break;
      }
      if (auto r = s->recallScene(job.scenes[job.next]); !r) {
        status_ = std::format("Scene \"{}\": {}", job.scenes[job.next], r.error().message);
        calJob_.reset();
        return;
      }
      job.at = now;
      job.step = CalibrationJob::Step::Settle;
      break;
    case CalibrationJob::Step::Settle:  // the recalled values arrive over the network
      if (now - job.at < 2s || (s->lastScene() != job.scenes[job.next] && now - job.at < 10s)) break;
      if (sceneGone()) return;
      job.changed += surface::apply(*cal, *s);
      job.at = now;
      job.step = CalibrationJob::Step::Store;
      break;
    case CalibrationJob::Step::Store:
      if (now - job.at < 700ms) break;
      if (sceneGone()) return;
      if (auto r = s->storeScene(job.scenes[job.next]); !r) {
        status_ = std::format("Scene \"{}\": {}", job.scenes[job.next], r.error().message);
        calJob_.reset();
        return;
      }
      ++job.next;
      job.at = now;
      job.step = CalibrationJob::Step::Recall;
      break;
    case CalibrationJob::Step::Return:
      {
        std::string back = job.returnTo.empty() ? "" : std::format("; back on \"{}\"", job.returnTo);
        if (!job.returnTo.empty() && job.returnTo != job.scenes.back())
          if (auto r = s->recallScene(job.returnTo); !r)
            back = std::format("; \"{}\" not recalled: {}", job.returnTo, r.error().message);
        status_ = std::format("Calibration \"{}\" applied to {} scene{} ({} settings changed){}", job.calibration, job.scenes.size(),
                              job.scenes.size() == 1 ? "" : "s", job.changed, back);
      }
      calJob_.reset();
      return;
    case CalibrationJob::Step::Done: calJob_.reset(); return;
  }
}

}  // namespace tormix::desktop
