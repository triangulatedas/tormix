#include "app.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>

#include <imgui.h>

#include "oqm/surface/stereo.hpp"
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
constexpr ImU32 kSoftLinkColor = IM_COL32(240, 160, 70, 255);

ImU32 kindColor(ChannelKind kind) {
  switch (kind) {
    case ChannelKind::Analog: return IM_COL32(70, 120, 200, 255);
    case ChannelKind::Digital: return IM_COL32(70, 160, 110, 255);
    case ChannelKind::Playback: return IM_COL32(150, 100, 190, 255);
    case ChannelKind::Other: break;
  }
  return IM_COL32(120, 120, 120, 255);
}

// Colors for a strip: the header (device color, or one per channel kind when
// no color is set), the text on it, and the body tint when strips are colored.
struct StripColors {
  ImU32 header;
  ImU32 text;
  ImU32 subText;
  std::optional<ImU32> body;  // nullopt = default strip background
};

ImU32 fromRgb(std::uint32_t rgb, float scale = 1.0f) {
  auto ch = [&](int shift) { return static_cast<int>(static_cast<float>((rgb >> shift) & 0xFF) * scale); };
  return IM_COL32(ch(16), ch(8), ch(0), 255);
}

// `rgb` mixed into the strip background; amount 0 = background, 1 = full color.
ImU32 tint(std::uint32_t rgb, float amount) {
  const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
  auto mix = [&](int shift, float b) {
    const float c = static_cast<float>((rgb >> shift) & 0xFF) / 255.0f;
    return b + (c - b) * amount;
  };
  return ImGui::GetColorU32(ImVec4(mix(16, bg.x), mix(8, bg.y), mix(0, bg.z), 1.0f));
}

StripColors stripColors(std::optional<std::uint32_t> rgb, ImU32 fallback, bool colorBody) {
  if (!rgb) return {fallback, IM_COL32(255, 255, 255, 255), IM_COL32(220, 220, 230, 200), std::nullopt};
  const float luma = (0.2126f * static_cast<float>((*rgb >> 16) & 0xFF) + 0.7152f * static_cast<float>((*rgb >> 8) & 0xFF) +
                      0.0722f * static_cast<float>(*rgb & 0xFF)) / 255.0f;
  const bool light = luma > 0.6f;  // dark text on yellow, light green, ...
  StripColors c{fromRgb(*rgb), light ? IM_COL32(20, 20, 25, 255) : IM_COL32(255, 255, 255, 255),
                light ? IM_COL32(20, 20, 25, 190) : IM_COL32(240, 240, 245, 210), std::nullopt};
  if (colorBody) c.body = tint(*rgb, 0.32f);
  return c;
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

// SameLine() if the next item (of `nextWidth` px) still fits on this row, else wrap.
void flow(float nextWidth, float gap = -1.0f) {
  const auto& style = ImGui::GetStyle();
  const float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - style.WindowPadding.x;
  const float spacing = gap >= 0.0f ? gap : style.ItemSpacing.x;
  if (ImGui::GetItemRectMax().x + spacing + nextWidth <= right) ImGui::SameLine(0, gap);
}

float buttonWidth(const std::string& label) {
  return ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
}

float checkboxWidth(const char* label) {
  return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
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
  flow(ImGui::CalcTextSize("Mix").x + ImGui::GetStyle().ItemSpacing.x + 170, 24);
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
  flow(ImGui::CalcTextSize("View").x, 24);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("View");
  for (const auto& [name, set] : layout.presets) {
    const bool active = name == layout.activePreset;
    const auto label = active && layout.presetModified ? name + "*" : name;
    flow(buttonWidth(label));
    if (ui::toggle(std::format("{}##preset", label).c_str(), active, ImVec2(0, 0), IM_COL32(200, 200, 210, 255))) {
      layout.applyPreset(name);
      markLayoutDirty();
    }
  }
  if (layout.presetModified && !layout.activePreset.empty()) {
    flow(buttonWidth("Update view"));
    if (ImGui::Button("Update view")) {
      layout.saveActivePreset();
      markLayoutDirty();
    }
  }
  flow(buttonWidth("Save as..."));
  if (ImGui::Button("Save as...")) showSavePreset_ = true;

  flow(checkboxWidth("Stereo pairs as one strip"), 24);
  if (ImGui::Checkbox("Stereo pairs as one strip", &layout.mergeStereo)) markLayoutDirty();
  flow(checkboxWidth("Color strips"));
  if (ImGui::Checkbox("Color strips", &layout.colorStrips)) markLayoutDirty();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Tint the whole strip with the channel color (set in Universal Control)");
  flow(checkboxWidth("Channels"));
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
    // A pair shown as one strip is drawn by its first visible channel.
    if (auto soft = layout.softPartner(m, ch.number); soft && *soft < ch.number && layout.isVisible(*soft)) continue;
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

void App::linkedFloat(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, bool changed,
                      float value) {
  const auto ids = surface::linkedTargets(layout, m, id);
  if (ImGui::IsItemActivated())
    for (const auto& i : ids) session_.beginEdit(i);
  if (changed)
    for (const auto& i : ids) (void)session_.set(i, value);
  if (ImGui::IsItemDeactivated())
    for (const auto& i : ids) session_.endEdit(i);
}

void App::linkedToggle(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id,
                       const char* label, float width, unsigned int color) {
  if (!session_.param(id)) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const bool isOn = on(session_, id);
  ImGui::PushID(id.c_str());
  if (ui::toggle(label, isOn, ImVec2(width, 0), color))
    for (const auto& i : surface::linkedTargets(layout, m, id)) (void)session_.set(i, isOn ? 0.0f : 1.0f);
  ImGui::PopID();
}

std::optional<std::uint32_t> App::channelColor(int channel) const {
  return colorOf(session_.param(std::format("input.{}.color", channel)));
}

std::optional<ui::MeterView> App::meterView(const std::string& id) {
  constexpr float kFallDbPerSec = 26.0f;
  constexpr float kPeakFallDbPerSec = 15.0f;
  constexpr double kPeakHoldSec = 1.5;
  const auto level = session_.meter(id);
  if (!level) return std::nullopt;
  const float db = *level > 0.0f ? 20.0f * std::log10(*level) : -120.0f;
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

void App::drawPreamp(const Channel& ch, float w) {
  const std::string in = std::format("input.{}", ch.number);
  const float d = std::min(w, 46.0f);
  ImGui::BeginGroup();
  ImGui::PushID(ch.number);
  if (ch.kind == ChannelKind::Analog && session_.param(in + ".gain")) {
    float g = session_.getFloat(in + ".gain").value_or(0.0f);
    const auto text = formatValue(*session_.param(in + ".gain"));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
    const bool changed = ui::knob("gain", &g, d, text.c_str());
    floatControl(in + ".gain", changed, g);
    const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    toggleControl(in + ".phantom", "48V", half, kPhantomColor);
    ImGui::SameLine();
    toggleControl(in + ".pad", "PAD", half, kPadColor);
  } else {
    ImGui::Dummy(ImVec2(w, d + ImGui::GetTextLineHeight() + ImGui::GetFrameHeightWithSpacing()));
  }
  ImGui::PopID();
  ImGui::EndGroup();
}

void App::drawPan(const surface::DeviceLayout& layout, const Channel& ch, float w, bool enabled) {
  const std::string id = std::format("mix.{}.input.{}.pan", layout.mix, ch.number);
  ImGui::PushID(ch.number);
  if (enabled && session_.param(id)) {
    float p = session_.getFloat(id).value_or(0.5f);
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
  if (enabled && session_.param(panL) && session_.param(panR)) {
    float width = surface::widthFromPans(session_.getFloat(panL).value_or(0.0f), session_.getFloat(panR).value_or(1.0f));
    const bool changed = ui::stereoWidth("w", &width, w);
    if (ImGui::IsItemActivated()) {
      session_.beginEdit(panL);
      session_.beginEdit(panR);
    }
    if (changed) {
      const auto [l, r] = surface::pansForWidth(width);
      (void)session_.set(panL, l);
      (void)session_.set(panR, r);
    }
    if (ImGui::IsItemDeactivated()) {
      session_.endEdit(panL);
      session_.endEdit(panR);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Stereo width %.0f%%  (0 = mono, double-click = full)", static_cast<double>(width * 100.0f));
  } else {
    ImGui::Dummy(ImVec2(w, ImGui::GetFrameHeight() * 0.6f));
  }
  ImGui::PopID();
}

void App::drawLinkButton(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float w) {
  const int first = ch.number % 2 == 1 ? ch.number : ch.number - 1;
  const int second = first + 1;
  const bool pairExists = m.input(first) && m.input(second);
  const std::string linkId = std::format("input.{}.link", first);
  const bool canHardware = pairExists && session_.param(linkId);
  const bool hw = ch.stereoPartner.has_value();
  const bool sw = layout.softPartner(m, ch.number).has_value();

  const char* label = hw ? "LINKED" : sw ? "SW LINK" : "LINK";
  if (ui::toggle(label, hw || sw, ImVec2(w, 0), sw ? kSoftLinkColor : kLinkColor) && pairExists)
    ImGui::OpenPopup("##linkmenu");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(hw ? "Linked on the device: everything follows, pans are fixed L/R"
                    : sw ? "Software link: levels, sends, mute and solo follow; pan and preamp stay per channel"
                         : "Link this channel with its neighbour");

  if (ImGui::BeginPopup("##linkmenu")) {
    const auto* a = m.input(first);
    const auto* b = m.input(second);
    ImGui::TextDisabled("%s", pairHardwareLabel(a->hardwareLabel, b->hardwareLabel).c_str());
    ImGui::Separator();
    if (ImGui::MenuItem("Hardware link", "device", hw, canHardware && !hw)) {
      layout.setSoftLink(first, false);
      (void)session_.set(linkId, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Software link", "this app", sw, !sw)) {
      if (hw) (void)session_.set(linkId, 0.0f);  // device unlinks; pans become free
      layout.setSoftLink(first, true);
      // Start from a normal stereo image; each pan can then be moved freely.
      const auto panA = std::format("mix.main.input.{}.pan", first);
      const auto panB = std::format("mix.main.input.{}.pan", second);
      if (session_.param(panA)) (void)session_.set(panA, 0.0f);
      if (session_.param(panB)) (void)session_.set(panB, 1.0f);
      markLayoutDirty();
    }
    if (ImGui::MenuItem("Unlink", nullptr, false, hw || sw)) {
      layout.setSoftLink(first, false);
      if (hw) (void)session_.set(linkId, 0.0f);
      markLayoutDirty();
    }
    ImGui::EndPopup();
  }
}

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
  centeredText(hw, w, colors.subText);
  ImGui::Dummy(ImVec2(0, 4));

  drawPreamp(ch, w);
  drawLinkButton(m, layout, ch, w);
  // A hardware-linked pair has a stereo width (its two pans move symmetrically).
  if (ch.stereoPartner) drawWidth(ch, w, layout.mix == "main");
  else drawPan(layout, ch, w, layout.mix == "main");

  // Mute / solo (channel-wide on the Quantum, stored under the main mix)
  const std::string mainSend = std::format("mix.main.input.{}", n);
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  linkedToggle(m, layout, mainSend + ".mute", "M", half, kMuteColor);
  ImGui::SameLine();
  linkedToggle(m, layout, mainSend + ".solo", "S", half, kSoloColor);

  // Fader for the selected mix
  const std::string levelId = std::format("mix.{}.input.{}.level", layout.mix, n);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const auto meters = partner ? meterViews({std::format("input.{}", n), std::format("input.{}", partner->number)})
                                : meterViews({std::format("input.{}", n)});
    const bool changed = ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters);
    linkedFloat(m, layout, levelId, changed, v);
    centeredText(formatValue(*lp), w);
  } else {
    ImGui::Dummy(ImVec2(w, faderH));
    centeredText("-", w);
  }

  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                              float height) {
  const auto& style = ImGui::GetStyle();
  const auto colors = stripColors(channelColor(a.number), kindColor(a.kind), layout.colorStrips);
  ImGui::PushID(a.number);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##softstrip", ImVec2(kStripWidth * 2 + style.ItemSpacing.x, height), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_NoScrollbar);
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
  ImGui::Dummy(ImVec2(0, 4));

  // Per channel: preamps
  drawPreamp(a, col);
  ImGui::SameLine();
  drawPreamp(b, col);

  drawLinkButton(m, layout, a, w);

  // Per channel: pans (main mix), so L/R can be placed or swapped freely
  const bool panOn = layout.mix == "main";
  drawPan(layout, a, col, panOn);
  ImGui::SameLine();
  drawPan(layout, b, col, panOn);

  // Shared: mute / solo
  const std::string mainSend = std::format("mix.main.input.{}", a.number);
  const float half = (w - style.ItemSpacing.x) * 0.5f;
  linkedToggle(m, layout, mainSend + ".mute", "M", half, kMuteColor);
  ImGui::SameLine();
  linkedToggle(m, layout, mainSend + ".solo", "S", half, kSoloColor);

  // Shared fader for the selected mix (sets both channels)
  const std::string levelA = std::format("mix.{}.input.{}.level", layout.mix, a.number);
  const std::string levelB = std::format("mix.{}.input.{}.level", layout.mix, b.number);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelA)) {
    float v = session_.getFloat(levelA).value_or(0.0f);
    const auto meters = meterViews({std::format("input.{}", a.number), std::format("input.{}", b.number)});
    const bool changed = ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters);
    linkedFloat(m, layout, levelA, changed, v);
    const float vb = session_.getFloat(levelB).value_or(v);
    if (std::abs(vb - v) > 0.002f) {
      centeredText(std::format("{} | {:.3f}", formatValue(*lp), vb), w, IM_COL32(240, 190, 90, 255));
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("L and R levels differ; moving the fader sets both");
    } else {
      centeredText(formatValue(*lp), w);
    }
  }
  ImGui::EndChild();
  ImGui::PopID();
}

void App::drawMixStrip(const DeviceModel& m, const surface::DeviceLayout& layout, float height) {
  const auto colors = stripColors(colorOf(session_.param(std::format("mix.{}.color", layout.mix))),
                                  IM_COL32(90, 90, 100, 255), layout.colorStrips);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##mixstrip", ImVec2(kMixStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string label = mix == m.mixes.end() ? layout.mix : mix->label;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, colors.text);
  centeredText("mix out", w, colors.subText);
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + layout.mix;
  toggleControl(base + ".mute", "MUTE", w, kMuteColor);
  const std::string levelId = base + ".level";
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    // Only the main mix's output meters are known so far (PROTOCOL.md "Meters").
    const auto meters = layout.mix == "main" ? meterViews({"mix.main.l", "mix.main.r"}) : std::vector<ui::MeterView>{};
    const bool changed = ui::fader("mixlevel", &v, ImVec2(w, faderH), IM_COL32(200, 200, 210, 255), meters);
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
