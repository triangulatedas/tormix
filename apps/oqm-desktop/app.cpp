#include "app.hpp"

#include <algorithm>
#include <array>
#include <format>

#include <imgui.h>

#include "widgets.hpp"

namespace oqm::desktop {

namespace {

using namespace std::chrono_literals;

constexpr float kStripWidth = 84.0f;
constexpr float kMixStripWidth = 96.0f;
constexpr auto kAutosaveDelay = 1s;

constexpr ImU32 kPhantomColor = IM_COL32(230, 80, 80, 255);
constexpr ImU32 kPadColor = IM_COL32(230, 180, 70, 255);
constexpr ImU32 kMuteColor = IM_COL32(235, 90, 70, 255);
constexpr ImU32 kSoloColor = IM_COL32(240, 210, 60, 255);
constexpr ImU32 kLinkColor = IM_COL32(110, 170, 240, 255);

ImU32 kindColor(ChannelKind kind) {
  switch (kind) {
    case ChannelKind::Analog: return IM_COL32(70, 120, 200, 255);
    case ChannelKind::Digital: return IM_COL32(70, 160, 110, 255);
    case ChannelKind::Playback: return IM_COL32(150, 100, 190, 255);
    case ChannelKind::Other: break;
  }
  return IM_COL32(120, 120, 120, 255);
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

// Shorten text with ".." so it fits `width` pixels.
std::string fitText(const std::string& text, float width) {
  if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
  std::string s = text;
  while (!s.empty() && ImGui::CalcTextSize((s + "..").c_str()).x > width) s.pop_back();
  return s + "..";
}

float headerHeight() {
  return ImGui::GetTextLineHeight() * 2 + ImGui::GetStyle().ItemSpacing.y * 2 + 6;
}

bool on(const MixerSession& s, const std::string& id) { return s.getFloat(id).value_or(0.0f) >= 0.5f; }

void centeredText(const std::string& text, float width, ImU32 color = 0) {
  const std::string fitted = fitText(text, width - 4.0f);
  const float w = ImGui::CalcTextSize(fitted.c_str()).x;
  const ImVec2 pos = ImGui::GetCursorPos();
  ImGui::SetCursorPosX(pos.x + std::max(0.0f, (width - w) * 0.5f));
  if (color) ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextUnformatted(fitted.c_str());
  if (fitted != text && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text.c_str());
  if (color) ImGui::PopStyleColor();
}

}  // namespace

App::App(std::unique_ptr<IMixerBackend> backend, std::filesystem::path layoutFile)
    : session_(std::move(backend)), layoutFile_(std::move(layoutFile)) {
  if (auto loaded = surface::LayoutStore::load(layoutFile_)) layouts_ = std::move(*loaded);
  else status_ = "layout ignored: " + loaded.error().message;
  if (auto r = session_.start(); !r) status_ = "backend failed to start: " + r.error().message;
}

App::~App() { saveLayout(); }

std::string App::windowTitle() const {
  if (const auto& m = session_.model()) return std::format("Open Quantum Mixer - {}", m->info.name);
  return "Open Quantum Mixer";
}

void App::update() {
  session_.update();
  if (const auto& m = session_.model(); m && preparedDevice_ != m->info.id) {
    layouts_.forDevice(m->info.id).ensureDefaults(*m);
    preparedDevice_ = m->info.id;
  } else if (!m) {
    preparedDevice_.clear();
  }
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

void App::floatControl(const std::string& id, bool changed, float value) {
  if (ImGui::IsItemActivated()) session_.beginEdit(id);
  if (changed) (void)session_.set(id, value);
  if (ImGui::IsItemDeactivated()) session_.endEdit(id);
}

void App::toggleControl(const std::string& id, const char* label, float width, unsigned int color) {
  if (!session_.param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const bool isOn = on(session_, id);
  ImGui::PushID(id.c_str());
  if (ui::toggle(label, isOn, ImVec2(width, 0), color)) (void)session_.set(id, isOn ? 0.0f : 1.0f);
  ImGui::PopID();
}

void App::draw() {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus;
  ImGui::Begin("##main", nullptr, flags);

  const auto& model = session_.model();
  if (!model) {
    ImGui::TextUnformatted(std::format("Connecting to the {} backend...", session_.backendName()).c_str());
    if (!session_.log().empty()) ImGui::TextDisabled("%s", session_.log().back().text.c_str());
    ImGui::End();
    return;
  }
  auto& layout = layouts_.forDevice(model->info.id);

  drawToolbar(*model, layout);
  ImGui::Separator();
  const float statusH = ImGui::GetFrameHeightWithSpacing();
  const float stripsH = ImGui::GetContentRegionAvail().y - statusH;
  drawStrips(*model, layout, stripsH);
  drawStatusBar();
  ImGui::End();

  if (showChannels_) drawChannelWindow(*model, layout);
}

void App::drawToolbar(const DeviceModel& m, surface::DeviceLayout& layout) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(m.info.name.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s", m.info.backend.c_str());

  // Mix selector
  ImGui::SameLine(0, 24);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Mix");
  ImGui::SameLine();
  const auto current = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string currentLabel = current == m.mixes.end() ? layout.mix : current->label;
  ImGui::SetNextItemWidth(170);
  if (ImGui::BeginCombo("##mix", currentLabel.c_str())) {
    for (const auto& mix : m.mixes) {
      if (ImGui::Selectable(std::format("{}##{}", mix.label, mix.id).c_str(), mix.id == layout.mix)) {
        layout.mix = mix.id;
        markLayoutDirty();
      }
    }
    ImGui::EndCombo();
  }

  // Presets
  ImGui::SameLine(0, 24);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("View");
  for (const auto& [name, set] : layout.presets) {
    ImGui::SameLine();
    const bool active = name == layout.activePreset;
    const auto label = active && layout.presetModified ? name + "*" : name;
    if (ui::toggle(std::format("{}##preset", label).c_str(), active, ImVec2(0, 0), IM_COL32(200, 200, 210, 255))) {
      layout.applyPreset(name);
      markLayoutDirty();
    }
  }
  if (layout.presetModified && !layout.activePreset.empty()) {
    ImGui::SameLine();
    if (ImGui::Button("Update view")) {
      layout.saveActivePreset();
      markLayoutDirty();
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Save as...")) showSavePreset_ = true;

  ImGui::SameLine(0, 24);
  if (ImGui::Checkbox("Stereo pairs as one strip", &layout.mergeStereo)) markLayoutDirty();
  ImGui::SameLine();
  ImGui::Checkbox("Channels", &showChannels_);

  if (showSavePreset_) {
    ImGui::OpenPopup("Save view");
    showSavePreset_ = false;
  }
  if (ImGui::BeginPopupModal("Save view", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    static std::array<char, 64> name{};
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("Name", name.data(), name.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string n = name.data();
    ImGui::BeginDisabled(n.empty());
    if (ImGui::Button("Save") || (enter && !n.empty())) {
      layout.activePreset = n;
      layout.saveActivePreset();
      markLayoutDirty();
      name.fill('\0');
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

void App::drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const float mixW = kMixStripWidth + ImGui::GetStyle().ItemSpacing.x * 2;
  ImGui::BeginChild("##strips", ImVec2(ImGui::GetContentRegionAvail().x - mixW, height), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const float stripH = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize;
  bool first = true;
  int shown = 0;
  for (const auto& ch : m.inputs) {
    if (!layout.isVisible(ch.number)) continue;
    // A merged pair is drawn by its first channel.
    if (layout.mergeStereo && ch.stereoPartner && *ch.stereoPartner < ch.number && layout.isVisible(*ch.stereoPartner))
      continue;
    if (!first) ImGui::SameLine();
    first = false;
    drawInputStrip(m, layout, ch, stripH);
    ++shown;
  }
  if (shown == 0) ImGui::TextDisabled("No channels visible. Pick a view or open Channels.");
  ImGui::EndChild();

  ImGui::SameLine();
  drawMixStrip(m, layout, height);
}

void App::drawInputStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float height) {
  const int n = ch.number;
  const bool merged = layout.mergeStereo && ch.stereoPartner && *ch.stereoPartner > n && layout.isVisible(*ch.stereoPartner);
  const Channel* partner = nullptr;
  if (merged) {
    auto it = std::ranges::find(m.inputs, *ch.stereoPartner, &Channel::number);
    if (it != m.inputs.end()) partner = &*it;
  }

  ImGui::PushID(n);
  ImGui::BeginChild("##strip", ImVec2(kStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;

  // Header: label, colored by channel kind
  const std::string label = partner ? pairLabel(layout.labelFor(ch), layout.labelFor(*partner)) : layout.labelFor(ch);
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()),
                                            kindColor(ch.kind), 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, IM_COL32(255, 255, 255, 255));
  const auto hw = partner ? pairHardwareLabel(ch.hardwareLabel, partner->hardwareLabel) : ch.hardwareLabel;
  centeredText(hw, w, IM_COL32(220, 220, 230, 200));
  ImGui::Dummy(ImVec2(0, 4));

  // Preamp section (only real analog preamps)
  const std::string in = std::format("input.{}", n);
  if (ch.kind == ChannelKind::Analog && session_.param(in + ".gain")) {
    const auto* gp = session_.param(in + ".gain");
    float g = session_.getFloat(in + ".gain").value_or(0.0f);
    const float d = std::min(w, 46.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    const auto text = formatValue(*gp);
    const bool changed = ui::knob("gain", &g, d, text.c_str());
    floatControl(in + ".gain", changed, g);
    const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    toggleControl(in + ".phantom", "48V", half, kPhantomColor);
    ImGui::SameLine();
    toggleControl(in + ".pad", "PAD", half, kPadColor);
  } else {
    ImGui::Dummy(ImVec2(w, std::min(w, 46.0f) + ImGui::GetTextLineHeight() + ImGui::GetFrameHeightWithSpacing()));
  }

  // Link indicator / toggle
  toggleControl(in + ".link", partner ? "LINKED" : "LINK", w, kLinkColor);

  // Pan (main mix only; a merged stereo pair keeps its L/R pans)
  const std::string send = std::format("mix.{}.input.{}", layout.mix, n);
  if (layout.mix == "main" && !partner && session_.param(send + ".pan")) {
    float p = session_.getFloat(send + ".pan").value_or(0.5f);
    const bool changed = ui::pan("pan", &p, w);
    floatControl(send + ".pan", changed, p);
  } else {
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight() * 0.6f));
  }

  // Mute / solo (channel-wide on the Quantum, stored under the main mix)
  const std::string mainSend = std::format("mix.main.input.{}", n);
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  toggleControl(mainSend + ".mute", "M", half, kMuteColor);
  ImGui::SameLine();
  toggleControl(mainSend + ".solo", "S", half, kSoloColor);

  // Fader for the selected mix
  const std::string levelId = send + ".level";
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const bool changed = ui::fader("level", &v, ImVec2(w, faderH), kindColor(ch.kind));
    floatControl(levelId, changed, v);
    centeredText(formatValue(*lp), w);
  } else {
    ImGui::Dummy(ImVec2(w, faderH));
    centeredText("-", w);
  }

  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawMixStrip(const DeviceModel& m, const surface::DeviceLayout& layout, float height) {
  ImGui::BeginChild("##mixstrip", ImVec2(kMixStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string label = mix == m.mixes.end() ? layout.mix : mix->label;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()),
                                            IM_COL32(90, 90, 100, 255), 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, IM_COL32(255, 255, 255, 255));
  centeredText("mix out", w, IM_COL32(220, 220, 230, 200));
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + layout.mix;
  toggleControl(base + ".mute", "MUTE", w, kMuteColor);
  const std::string levelId = base + ".level";
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const bool changed = ui::fader("mixlevel", &v, ImVec2(w, faderH), IM_COL32(200, 200, 210, 255));
    floatControl(levelId, changed, v);
    centeredText(formatValue(*lp), w);
  }
  ImGui::EndChild();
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
      bool visible = layout.isVisible(ch.number);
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
  const auto& log = session_.log();
  std::string text = status_;
  if (text.empty() && !log.empty()) text = log.back().text;
  ImGui::TextDisabled("%s", text.c_str());
  const auto hint = std::format("Shift = fine  |  wheel adjusts  |  {:.0f} fps", ImGui::GetIO().Framerate);
  ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::CalcTextSize(hint.c_str()).x);
  ImGui::TextDisabled("%s", hint.c_str());
}

}  // namespace oqm::desktop
