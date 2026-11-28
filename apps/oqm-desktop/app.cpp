#include "app.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <utility>

#include <imgui.h>

#include "oqm/surface/stereo.hpp"
#include "widgets.hpp"

namespace oqm::desktop {

namespace {

using namespace std::chrono_literals;

constexpr float kStripWidth = 84.0f;
constexpr float kMixStripWidth = 96.0f;
constexpr float kMonitorStripWidth = 112.0f;
constexpr float kReturnStripWidth = 76.0f;
constexpr ImU32 kDimColor = IM_COL32(240, 200, 90, 255);
constexpr ImU32 kSpeakerColor = IM_COL32(110, 200, 140, 255);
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

  handleShortcuts(*model, layout);
  if (showChannels_) drawChannelWindow(*model, layout);
  if (showShortcuts_) drawShortcutsWindow();
  if (showSettings_) drawSettingsWindow();
  if (showScenes_) drawScenesWindow();
}

void App::drawToolbar(const DeviceModel& m, surface::DeviceLayout& layout) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(m.info.name.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s", m.info.backend.c_str());

  // What the faders control: Main L/R or one of the ticked aux mixes.
  auto mixTitle = [](const Mix& mix) {
    return mix.label == mix.hardwareLabel || mix.hardwareLabel.empty() ? mix.label
                                                                       : std::format("{} ({})", mix.label, mix.hardwareLabel);
  };
  flow(ImGui::CalcTextSize("Faders:").x, 24);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Faders:");
  for (const auto& mix : m.mixes) {
    // Main, the ticked aux mixes, and whatever is shown right now (so the current state is always visible).
    if (mix.id != "main" && !layout.activeRoutes.contains(mix.id) && mix.id != layout.mix) continue;
    flow(buttonWidth(mix.label));
    ImGui::PushID(mix.id.c_str());
    const ImU32 col = mix.id == "main" ? IM_COL32(200, 200, 210, 255) : mixColor(mix.id);
    if (ui::toggle(mix.label.c_str(), layout.mix == mix.id, ImVec2(0, 0), col)) showMix(layout, mix.id);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(mix.id == "main" ? "Faders control the main mix" : "Faders control the sends to %s", mixTitle(mix).c_str());
    ImGui::PopID();
  }
  flow(buttonWidth("Aux mixes..."), 16);
  ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(60, 60, 68, 255));  // a menu, not a mix: set apart from the mix buttons
  if (ImGui::Button("Aux mixes...") || std::exchange(openRoutes_, false)) ImGui::OpenPopup("##auxmixes");
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose the aux mixes you use");
  if (ImGui::BeginPopup("##auxmixes")) {
    ImGui::TextDisabled("Show as fader buttons, sends and returns:");
    for (const auto& mix : m.mixes) {
      if (mix.id == "main") continue;
      bool on = layout.activeRoutes.contains(mix.id);
      if (ImGui::Checkbox(std::format("{}##{}", mixTitle(mix), mix.id).c_str(), &on)) {
        if (on) layout.activeRoutes.insert(mix.id);
        else layout.activeRoutes.erase(mix.id);
        markLayoutDirty();
      }
    }
    ImGui::EndPopup();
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
  for (auto [label, flag] : {std::pair{"Sends", &layout.showSends}, std::pair{"Returns", &layout.showReturns}}) {
    flow(buttonWidth(label));
    if (ui::toggle(label, *flag, ImVec2(0, 0), IM_COL32(200, 200, 210, 255))) {
      *flag = !*flag;
      markLayoutDirty();
    }
  }
  flow(buttonWidth("Scenes"));
  if (ImGui::Button("Scenes")) {
    showScenes_ = !showScenes_;
    if (showScenes_) (void)session_.requestScenes();
  }
  flow(buttonWidth("Shortcuts"));
  if (ImGui::Button("Shortcuts")) showShortcuts_ = !showShortcuts_;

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
  const auto returns = layout.showReturns ? activeRoutes(m, layout) : std::vector<const Mix*>{};
  const float mixW = kMixStripWidth + kMonitorStripWidth + ImGui::GetStyle().ItemSpacing.x * 3 +
                     static_cast<float>(returns.size()) * (kReturnStripWidth + ImGui::GetStyle().ItemSpacing.x);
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

  for (const auto* mix : returns) {
    ImGui::SameLine();
    drawReturnStrip(layout, *mix, height);
  }
  ImGui::SameLine();
  drawMixStrip(m, layout, height);
  ImGui::SameLine();
  drawMonitorStrip(height);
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

ImU32 App::mixColor(const std::string& mixId) const {
  if (auto c = colorOf(session_.param(std::format("mix.{}.color", mixId)))) return fromRgb(*c);
  return IM_COL32(90, 200, 110, 255);  // green, like Universal Control's flipped faders
}

std::vector<const Mix*> App::activeRoutes(const DeviceModel& m, const surface::DeviceLayout& layout) const {
  std::vector<const Mix*> out;
  for (const auto& mix : m.mixes)  // device order
    if (layout.activeRoutes.contains(mix.id)) out.push_back(&mix);
  return out;
}

void App::drawSends(const DeviceModel& m, const surface::DeviceLayout& layout, int firstChannel, float w) {
  const auto routes = activeRoutes(m, layout);
  if (routes.empty()) {
    ImGui::PushID("pickroutes");
    if (ImGui::Button("Aux mixes...", ImVec2(w, 0))) openRoutes_ = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose the aux mixes you use; they get a send knob here");
    ImGui::PopID();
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
    if (const auto* p = session_.param(id)) {
      float v = session_.getFloat(id).value_or(0.0f);
      const float x0 = ImGui::GetCursorPosX();
      ImGui::SetCursorPosX(x0 + (col - d) * 0.5f);
      const std::string name = fitText(mix.label, col);
      bool changed = ui::knob("send", &v, d, name.c_str(), mixColor(mix.id));  // aux name under the knob
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        v = 0.0f;  // double-click: send off (-inf)
        changed = true;
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s send: %s  (double-click = off)", mix.label.c_str(), formatValue(*p).c_str());
      linkedFloat(m, layout, id, changed, v);
    } else {
      ImGui::Dummy(ImVec2(col, d + ImGui::GetTextLineHeight()));
    }
    ImGui::PopID();
    ImGui::EndGroup();
  }
  ImGui::PopID();
}

void App::drawReturnStrip(surface::DeviceLayout& layout, const Mix& mix, float height) {
  const auto colors = stripColors(colorOf(session_.param(std::format("mix.{}.color", mix.id))), IM_COL32(90, 90, 100, 255),
                                  layout.colorStrips);
  ImGui::PushID(mix.id.c_str());
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##return", ImVec2(kReturnStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  if (layout.mix == mix.id) ImGui::GetWindowDrawList()->AddRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()), IM_COL32(255, 255, 255, 220), 3.0f, 0, 2.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(mix.label, w, colors.text);
  centeredText(mix.hardwareLabel != mix.label ? mix.hardwareLabel : "return", w, colors.subText);
  // Left-click the header: show this mix on all faders (like the Mix menu). Right-click: rename/color.
  if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight()))) {
    ImGui::SetTooltip("Click: show %s on all faders  |  right-click: name and color", mix.label.c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) showMix(layout, layout.mix == mix.id ? std::string("main") : mix.id);
  }
  headerMenu("##retmenu", hp, w, mix.hardwareLabel, {"mix." + mix.id + ".name"}, {"mix." + mix.id + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + mix.id;
  toggleControl(base + ".mute", "MUTE", w, kMuteColor);
  toggleControl(base + ".mono", "MONO", w, kLinkColor);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(base + ".level")) {
    float v = session_.getFloat(base + ".level").value_or(0.0f);
    const auto meters = meterViews({base + ".l", base + ".r"});
    const bool changed = ui::fader("retlevel", &v, ImVec2(w, faderH), colors.header, meters);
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

void App::handleShortcuts(const DeviceModel& m, surface::DeviceLayout& layout) {
  const auto& io = ImGui::GetIO();
  if (!capturingCommand_.empty() || io.WantTextInput || io.KeyCtrl || io.KeySuper || io.KeyAlt) return;
  for (const auto& info : surface::kCommands) {
    const ImGuiKey key = keyFromName(keyFor(info));
    if (key != ImGuiKey_None && ImGui::IsKeyPressed(key, false)) run(info.command, m, layout);
  }
}

void App::drawShortcutsWindow() {
  ImGui::SetNextWindowSize(ImVec2(560, 220), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Shortcuts", &showShortcuts_)) {
    ImGui::End();
    return;
  }
  ImGui::TextDisabled("Click a key to change it: press the new key, Backspace to clear, Esc to cancel.");
  if (ImGui::BeginTable("##shortcuts", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
    ImGui::TableSetupColumn("Command");
    ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableSetupColumn("Controller", ImGuiTableColumnFlags_WidthFixed, 100);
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
      if (ui::toggle(capturing ? "press a key..." : key.empty() ? "(none)" : key.c_str(), capturing, ImVec2(-1, 0),
                     IM_COL32(240, 200, 90, 255)))
        capturingCommand_ = capturing ? std::string{} : id;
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
            const std::string name = ImGui::GetKeyName(ik);
            for (const auto& other : surface::kCommands)  // one key, one command
              if (other.id != info.id && keyFor(other) == name) layouts_.shortcuts[std::string(other.id)] = "";
            layouts_.shortcuts[id] = name;
            capturingCommand_.clear();
            markLayoutDirty();
            break;
          }
        }
      }
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("X-Touch: later");
      ImGui::TableNextColumn();
      if (ImGui::SmallButton("Reset")) {
        layouts_.shortcuts.erase(id);
        markLayoutDirty();
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void App::showMix(surface::DeviceLayout& layout, const std::string& mixId) {
  layout.mix = mixId;
  if (mixId != "main") layout.lastAux = mixId;
  markLayoutDirty();
}

void App::run(surface::Command command, const DeviceModel& m, surface::DeviceLayout& layout) {
  switch (command) {
    case surface::Command::ToggleMainAux: {
      if (layout.mix != "main") {
        showMix(layout, "main");
        break;
      }
      // Back to the last aux shown, else the first ticked one.
      std::string target = layout.lastAux;
      if (target.empty())
        for (const auto& mix : m.mixes)
          if (layout.activeRoutes.contains(mix.id)) {
            target = mix.id;
            break;
          }
      if (!target.empty()) showMix(layout, target);
      break;
    }
  }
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

void App::drawPan(const Channel& ch, float w, bool enabled) {
  // One pan per channel on the Quantum; it applies to every mix (PROTOCOL.md "Aux mixes").
  const std::string id = std::format("mix.main.input.{}.pan", ch.number);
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
      // Universal Control also sends the width itself, as stereopan on both channels.
      for (const int n : {first, second})
        if (const auto id = std::format("input.{}.x.stereopan", n); session_.param(id)) (void)session_.set(id, width);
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
  {
    std::vector<std::string> ids{ch.id};
    if (const int pn = partner ? partner->number : ch.stereoPartner.value_or(0); pn > 0) ids.push_back(std::format("input.{}", pn));
    std::vector<std::string> names, cols;
    for (const auto& i : ids) {
      names.push_back(i + ".name");
      cols.push_back(i + ".color");
    }
    headerMenu("##hdrmenu", hp, w, hw, names, cols);
  }
  ImGui::Dummy(ImVec2(0, 4));

  drawPreamp(ch, w);
  drawLinkButton(m, layout, ch, w);
  // A hardware-linked pair has a stereo width (its two pans move symmetrically).
  if (ch.stereoPartner) drawWidth(ch, w, true);
  else drawPan(ch, w, true);

  // Mute / solo (channel-wide on the Quantum, stored under the main mix)
  const std::string mainSend = std::format("mix.main.input.{}", n);
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  linkedToggle(m, layout, mainSend + ".mute", "M", half, kMuteColor);
  ImGui::SameLine();
  linkedToggle(m, layout, mainSend + ".solo", "S", half, kSoloColor);
  if (layout.showSends) drawSends(m, layout, n, w);

  // Fader for the selected mix
  const std::string levelId = std::format("mix.{}.input.{}.level", layout.mix, n);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const auto meters = partner ? meterViews({std::format("input.{}", n), std::format("input.{}", partner->number)})
                                : meterViews({std::format("input.{}", n)});
    const bool changed =
        ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters);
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
  headerMenu("##hdrmenu", hp, w, pairHardwareLabel(a.hardwareLabel, b.hardwareLabel), {a.id + ".name", b.id + ".name"},
             {a.id + ".color", b.id + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  // Per channel: preamps
  drawPreamp(a, col);
  ImGui::SameLine();
  drawPreamp(b, col);

  drawLinkButton(m, layout, a, w);

  // Per channel: pans (main mix), so L/R can be placed or swapped freely
  const bool panOn = true;
  drawPan(a, col, panOn);
  ImGui::SameLine();
  drawPan(b, col, panOn);

  // Shared: mute / solo
  const std::string mainSend = std::format("mix.main.input.{}", a.number);
  const float half = (w - style.ItemSpacing.x) * 0.5f;
  linkedToggle(m, layout, mainSend + ".mute", "M", half, kMuteColor);
  ImGui::SameLine();
  linkedToggle(m, layout, mainSend + ".solo", "S", half, kSoloColor);
  if (layout.showSends) drawSends(m, layout, a.number, w);

  // Shared fader for the selected mix (sets both channels)
  const std::string levelA = std::format("mix.{}.input.{}.level", layout.mix, a.number);
  const std::string levelB = std::format("mix.{}.input.{}.level", layout.mix, b.number);
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelA)) {
    float v = session_.getFloat(levelA).value_or(0.0f);
    const auto meters = meterViews({std::format("input.{}", a.number), std::format("input.{}", b.number)});
    const bool changed =
        ui::fader("level", &v, ImVec2(w, faderH), colors.header, meters);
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

void App::drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height) {
  const auto colors = stripColors(colorOf(session_.param(std::format("mix.{}.color", layout.mix))),
                                  IM_COL32(90, 90, 100, 255), layout.colorStrips);
  if (colors.body) ImGui::PushStyleColor(ImGuiCol_ChildBg, *colors.body);
  ImGui::BeginChild("##mixstrip", ImVec2(kMixStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  if (colors.body) ImGui::PopStyleColor();
  const float w = ImGui::GetContentRegionAvail().x;
  const auto mix = std::ranges::find(m.mixes, layout.mix, &Mix::id);
  const std::string label = mix == m.mixes.end() ? layout.mix : mix->label;
  // Second line: the physical outputs when the mix has its own name, else "mix out".
  const std::string sub =
      mix != m.mixes.end() && !mix->hardwareLabel.empty() && mix->hardwareLabel != mix->label ? mix->hardwareLabel : "mix out";
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), colors.header, 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText(label, w, colors.text);
  centeredText(sub, w, colors.subText);
  headerMenu("##mixmenu", hp, w, mix != m.mixes.end() ? mix->hardwareLabel : layout.mix, {"mix." + layout.mix + ".name"},
             {"mix." + layout.mix + ".color"});
  ImGui::Dummy(ImVec2(0, 4));

  const std::string base = "mix." + layout.mix;
  toggleControl(base + ".mute", "MUTE", w, kMuteColor);
  if (layout.mix != "main") {  // aux mixes only
    toggleControl(base + ".mono", "MONO", w, kLinkColor);
  }
  const std::string levelId = base + ".level";
  const float valueH = ImGui::GetTextLineHeightWithSpacing();
  const float faderH = std::max(60.0f, ImGui::GetContentRegionAvail().y - valueH);
  if (const auto* lp = session_.param(levelId)) {
    float v = session_.getFloat(levelId).value_or(0.0f);
    const auto meters = meterViews({base + ".l", base + ".r"});
    const bool changed = ui::fader("mixlevel", &v, ImVec2(w, faderH), IM_COL32(200, 200, 210, 255), meters);
    floatControl(levelId, changed, v);
    centeredText(formatValue(*lp), w);
  }
  ImGui::EndChild();
}

void App::enumCombo(const std::string& id, float width) {
  const auto* p = session_.param(id);
  if (!p || p->info.enumLabels.empty()) {
    ImGui::Dummy(ImVec2(width, ImGui::GetFrameHeight()));
    return;
  }
  const auto& labels = p->info.enumLabels;
  const auto n = labels.size();
  const float v = session_.getFloat(id).value_or(0.0f);
  const auto current = std::min(n - 1, static_cast<std::size_t>(v * static_cast<float>(n - 1) + 0.5f));
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo(std::format("##{}", id).c_str(), labels[current].c_str())) {
    for (std::size_t i = 0; i < n; ++i)
      if (ImGui::Selectable(labels[i].c_str(), i == current) && n > 1)
        (void)session_.set(id, static_cast<float>(i) / static_cast<float>(n - 1));
    ImGui::EndCombo();
  }
}

void App::volumeKnob(const std::string& id, const char* label, float w) {
  const auto* p = session_.param(id);
  if (!p) return;
  centeredText(label, w, IM_COL32(200, 200, 210, 255));
  float v = session_.getFloat(id).value_or(0.0f);
  const float d = std::min(w, 44.0f);
  const auto text = formatValue(*p);
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (w - d) * 0.5f);
  const bool changed = ui::knob(id.c_str(), &v, d, text.c_str());
  floatControl(id, changed, v);
}

void App::drawMonitorStrip(float height) {
  ImGui::BeginChild("##monitor", ImVec2(kMonitorStripWidth, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  const float w = ImGui::GetContentRegionAvail().x;
  const float half = (w - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  const ImVec2 hp = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(hp, ImVec2(hp.x + w, hp.y + headerHeight()), IM_COL32(60, 60, 70, 255), 3.0f);
  ImGui::Dummy(ImVec2(0, 2));
  centeredText("Monitor", w, IM_COL32(255, 255, 255, 255));
  centeredText("interface", w, IM_COL32(220, 220, 230, 200));
  ImGui::Dummy(ImVec2(0, 4));

  volumeKnob("device.mainOutVolume", "Main Out", w);
  toggleControl("device.mute", "MUTE", half, kMuteColor);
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

  ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY(), ImGui::GetWindowHeight() - ImGui::GetFrameHeightWithSpacing() -
                                                          ImGui::GetStyle().WindowPadding.y));
  if (ImGui::Button("Settings", ImVec2(w, 0))) showSettings_ = !showSettings_;
  ImGui::EndChild();
}

void App::drawSettingsWindow() {
  ImGui::SetNextWindowSize(ImVec2(440, 360), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Device settings", &showSettings_)) {
    ImGui::End();
    return;
  }
  // device.* params that are not on the monitor strip
  struct Row {
    const char* id;
    const char* label;
  };
  constexpr Row rows[] = {
      {"device.mixerMode", "Mixer mode"},
      {"device.spdifSource", "S/PDIF output plays"},
      {"device.mainOutVolumeLink", "Main Out knob controls"},
      {"device.adatEnable", "ADAT"},
      {"device.dimLevel", "Dim level"},
      {"device.muteButtonMode", "Mute button mode"},
      {"device.speakerSelectMode", "Speaker select mode"},
      {"device.ledBrightness", "LED brightness"},
  };
  if (ImGui::BeginTable("##settings", 2, ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthFixed, 170);
    ImGui::TableSetupColumn("Value");
    for (const auto& r : rows) {
      const auto* p = session_.param(r.id);
      if (!p) continue;
      ImGui::PushID(r.id);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(r.label);
      ImGui::TableNextColumn();
      if (p->info.kind == ParamKind::Enum) {
        enumCombo(r.id, -1);
      } else if (p->info.kind == ParamKind::Toggle) {
        bool b = session_.getFloat(r.id).value_or(0.0f) >= 0.5f;
        if (ImGui::Checkbox("##v", &b)) (void)session_.set(r.id, b ? 1.0f : 0.0f);
      } else {
        float v = session_.getFloat(r.id).value_or(0.0f);
        std::string text = formatValue(*p);  // shown on the slider; '%' must be doubled for ImGui
        for (std::size_t i = text.find('%'); i != std::string::npos; i = text.find('%', i + 2)) text.insert(i, "%");
        ImGui::SetNextItemWidth(-1);
        const bool changed = ImGui::SliderFloat("##v", &v, 0.0f, 1.0f, text.c_str());
        floatControl(r.id, changed, v);
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::End();
}

void App::headerMenu(const char* popupId, ImVec2 hp, float w, const std::string& title,
                     const std::vector<std::string>& nameIds, const std::vector<std::string>& colorIds) {
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
      ImGui::IsMouseHoveringRect(hp, ImVec2(hp.x + w, hp.y + headerHeight())) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    for (std::size_t i = 0; i < nameEdit_.size(); ++i) {
      nameEdit_[i].fill('\0');
      const auto* p = i < nameIds.size() ? session_.param(nameIds[i]) : nullptr;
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
    if (!session_.param(nameIds[i])) continue;
    ImGui::PushID(static_cast<int>(i));
    ImGui::SetNextItemWidth(200);
    const bool enter = ImGui::InputText(nameIds.size() > 1 ? (i == 0 ? "L name" : "R name") : "Name", nameEdit_[i].data(),
                                        nameEdit_[i].size(), ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter || ImGui::IsItemDeactivatedAfterEdit()) (void)session_.set(nameIds[i], std::string(nameEdit_[i].data()));
    ImGui::PopID();
  }
  if (!colorIds.empty() && session_.param(colorIds.front())) {
    ImGui::Separator();
    ImGui::TextUnformatted("Color");
    // A palette like Universal Control's.
    constexpr std::array<std::uint32_t, 16> kPalette{0xFF2D1E, 0xFF8C1E, 0xF2D21E, 0xB2FF2A, 0x38FC2A, 0x2AFFB2, 0x2AE5FF, 0x1E8CFF,
                                                    0x1415B2, 0x942AFF, 0xD21CF0, 0xFF2ACA, 0xFF2A94, 0x8C5A3C, 0x9696A0, 0xF0F0F0};
    const auto current = colorOf(session_.param(colorIds.front()));
    for (std::size_t i = 0; i < kPalette.size(); ++i) {
      const auto rgb = kPalette[i];
      const ImVec4 col(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                       static_cast<float>(rgb & 0xFF) / 255.0f, 1.0f);
      if (i % 8) ImGui::SameLine();
      ImGui::PushID(static_cast<int>(i));
      if (current == rgb) ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
      if (ImGui::ColorButton("##c", col, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha, ImVec2(22, 22)))
        for (const auto& id : colorIds) (void)session_.set(id, std::format("#{:06X}", rgb));
      if (current == rgb) ImGui::PopStyleVar();
      ImGui::PopID();
    }
    if (ImGui::Button("No color"))
      for (const auto& id : colorIds) (void)session_.set(id, std::string{});
  }
  ImGui::EndPopup();
}

void App::drawScenesWindow() {
  ImGui::SetNextWindowSize(ImVec2(380, 400), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Scenes", &showScenes_)) {
    ImGui::End();
    return;
  }
  const auto& scenes = session_.scenes();
  if (std::ranges::find(scenes, selectedScene_) == scenes.end()) selectedScene_.clear();
  ImGui::TextDisabled("Stored on the device. Recall changes the whole mixer.");
  if (!session_.lastScene().empty()) ImGui::Text("Last: %s", session_.lastScene().c_str());

  const float buttonsH = ImGui::GetFrameHeightWithSpacing() * 3 + ImGui::GetStyle().ItemSpacing.y * 2;
  if (ImGui::BeginListBox("##scenes", ImVec2(-1, ImGui::GetContentRegionAvail().y - buttonsH))) {
    for (const auto& s : scenes) {
      if (ImGui::Selectable(s.c_str(), s == selectedScene_, ImGuiSelectableFlags_AllowDoubleClick)) {
        selectedScene_ = s;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) ImGui::OpenPopup("Recall scene?");
      }
    }
    if (scenes.empty()) ImGui::TextDisabled("No scenes (or the device has not answered yet).");
    ImGui::EndListBox();
  }

  const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  ImGui::BeginDisabled(selectedScene_.empty());
  if (ImGui::Button("Recall", ImVec2(half, 0))) ImGui::OpenPopup("Recall scene?");
  ImGui::SameLine();
  if (ImGui::Button("Delete", ImVec2(half, 0))) ImGui::OpenPopup("Delete scene?");
  ImGui::EndDisabled();

  ImGui::SetNextItemWidth(-buttonWidth("Save current") - ImGui::GetStyle().ItemSpacing.x);
  const bool enter = ImGui::InputTextWithHint("##name", "new scene name", sceneName_.data(), sceneName_.size(),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  const std::string newName = sceneName_.data();
  const bool validName = !newName.empty() && newName.find('/') == std::string::npos;
  ImGui::BeginDisabled(!validName);
  if ((ImGui::Button("Save current") || enter) && validName) {
    if (std::ranges::find(scenes, newName) != scenes.end()) {
      ImGui::OpenPopup("Overwrite scene?");
    } else {
      (void)session_.storeScene(newName);
      sceneName_.fill('\0');
    }
  }
  ImGui::EndDisabled();
  if (ImGui::Button("Refresh", ImVec2(-1, 0))) (void)session_.requestScenes();

  auto confirm = [&](const char* title, const std::string& text, const char* ok, auto&& action) {
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(text.c_str());
    if (ImGui::Button(ok, ImVec2(120, 0))) {
      action();
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  };
  confirm("Recall scene?", std::format("Recall \"{}\"?\nThis changes every setting on the device.", selectedScene_), "Recall",
          [&] { (void)session_.recallScene(selectedScene_); });
  confirm("Delete scene?", std::format("Delete \"{}\" from the device?", selectedScene_), "Delete",
          [&] { (void)session_.deleteScene(selectedScene_); });
  confirm("Overwrite scene?", std::format("\"{}\" exists. Replace it with the current mix?", newName), "Overwrite", [&] {
    (void)session_.storeScene(newName);
    sceneName_.fill('\0');
  });
  ImGui::End();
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
