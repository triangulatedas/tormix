#include "ui_common.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <cfloat>
#include <charconv>

namespace tormix::desktop {

namespace {
constexpr float kGroupGap = theme::kSpaceGroup;
constexpr ImU32 kDivider = theme::kBorderDivider;
}  // namespace

ImU32 fromRgb(std::uint32_t rgb, float scale) {
  auto ch = [&](int shift) { return static_cast<int>(static_cast<float>((rgb >> shift) & 0xFF) * scale); };
  return IM_COL32(ch(16), ch(8), ch(0), 255);
}

ImU32 tint(std::uint32_t rgb, float amount) {
  const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
  auto mix = [&](int shift, float b) {
    const float c = static_cast<float>((rgb >> shift) & 0xFF) / 255.0f;
    return b + (c - b) * amount;
  };
  return ImGui::GetColorU32(ImVec4(mix(16, bg.x), mix(8, bg.y), mix(0, bg.z), 1.0f));
}

StripColors stripColors(std::optional<std::uint32_t> rgb, ImU32 fallback, bool colorBody) {
  if (!rgb) return {fallback, theme::kText, theme::kHeaderSubtext, std::nullopt};
  const float luma = (0.2126f * static_cast<float>((*rgb >> 16) & 0xFF) + 0.7152f * static_cast<float>((*rgb >> 8) & 0xFF) +
                      0.0722f * static_cast<float>(*rgb & 0xFF)) / 255.0f;
  const bool light = luma > 0.6f;  // dark text on yellow, light green, ...
  StripColors c{fromRgb(*rgb), light ? theme::kTextOnLit : theme::kText,
                light ? theme::kHeaderSubtextOnLight : theme::kHeaderSubtextOnDark, std::nullopt};
  if (colorBody) c.body = tint(*rgb, 0.32f);
  return c;
}

std::optional<std::uint32_t> parseRgb(const std::string& text) {
  if (text.size() != 7 || text[0] != '#') return std::nullopt;
  std::uint32_t v = 0;
  auto [ptr, ec] = std::from_chars(text.data() + 1, text.data() + 7, v, 16);
  if (ec != std::errc{} || ptr != text.data() + 7) return std::nullopt;
  return v;
}

std::string tapeClock(double t, bool tenths) {
  // In whole tenths (or seconds) first, so 59.97 shows as 01:00.0 and not 00:60.0.
  t = std::max(0.0, t);
  if (!tenths) {
    const auto whole = static_cast<long long>(t);
    return std::format("{}:{:02}", whole / 60, whole % 60);
  }
  const auto d = std::llround(t * 10.0);
  return std::format("{:02}:{:02}.{}", d / 600, (d / 10) % 60, d % 10);
}

void copyToBuffer(std::span<char> buf, std::string_view text) {
  if (buf.empty()) return;
  const auto n = ui::utf8Prefix(text, buf.size() - 1);
  std::ranges::fill(std::ranges::copy(text.substr(0, n), buf.begin()).out, buf.end(), '\0');
}

std::string panText(int offset) {
  return offset == 0 ? std::string("C") : offset < 0 ? std::format("L{}", -offset) : std::format("R{}", offset);
}

float buttonWidth(const std::string& label) {
  return ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
}

float headerHeight() { return ImGui::GetTextLineHeight() * 2 + ImGui::GetStyle().ItemSpacing.y * 2 + 6; }

void centeredText(const std::string& text, float width, ImU32 color) {
  const std::string fitted = fitText(text, width - 4.0f);
  const float w = ImGui::CalcTextSize(fitted.c_str()).x;
  const ImVec2 pos = ImGui::GetCursorPos();
  ImGui::SetCursorPosX(pos.x + std::max(0.0f, (width - w) * 0.5f));
  if (color) ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextUnformatted(fitted.c_str());
  if (fitted != text && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text.c_str());
  if (color) ImGui::PopStyleColor();
}

float captionSize() { return ImGui::GetFontSize() * 0.72f; }
float captionWidth(const char* text) { return ImGui::GetFont()->CalcTextSizeA(captionSize(), FLT_MAX, 0, text).x; }
void caption(const char* text, float width) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float x = width > 0 ? p.x + (width - captionWidth(text)) * 0.5f : p.x;
  ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), captionSize(), ImVec2(x, p.y), theme::kTextCaption, text);
  ImGui::Dummy(ImVec2(width > 0 ? width : captionWidth(text), captionSize()));
}

Inset::Inset(float width) : dl_(ImGui::GetWindowDrawList()), width_(width) {
  dl_->ChannelsSplit(2);
  dl_->ChannelsSetCurrent(1);
  ImGui::BeginGroup();
}

void Inset::end() {
  if (!open_) return;
  open_ = false;
  ImGui::EndGroup();
  const ImVec2 a = ImGui::GetItemRectMin();
  const ImVec2 b = ImGui::GetItemRectMax();
  constexpr float pad = 3.0f;
  dl_->ChannelsSetCurrent(0);
  dl_->AddRectFilled(ImVec2(a.x - pad, a.y - pad), ImVec2(a.x + width_ + pad, b.y + pad), theme::kSurfaceInset, theme::kRadiusInset);
  dl_->ChannelsMerge();
}

bool colorPalette(std::optional<std::uint32_t> current, std::uint32_t* picked) {
  bool clicked = false;
  for (std::size_t i = 0; i < kPalette.size(); ++i) {
    const auto rgb = kPalette[i];
    const ImVec4 col(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                     static_cast<float>(rgb & 0xFF) / 255.0f, 1.0f);
    if (i % 8) ImGui::SameLine();
    ImGui::PushID(static_cast<int>(i));
    const bool selected = current == rgb;
    if (selected) ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
    if (ImGui::ColorButton("##c", col, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoAlpha, ImVec2(22, 22))) {
      *picked = rgb;
      clicked = true;
    }
    if (selected) ImGui::PopStyleVar();
    ImGui::PopID();
  }
  return clicked;
}

ui::Seg segPos(std::size_t i, std::size_t n) {
  using ui::Seg;
  return n == 1 ? Seg::Only : i == 0 ? Seg::First : i + 1 == n ? Seg::Last : Seg::Middle;
}

float segmentsWidth(const std::vector<std::string>& labels) {
  float w = 0;
  for (const auto& l : labels) w += ui::segmentWidth(l.c_str()) + 1.0f;
  return w;
}

Toolbar::Toolbar(ToolbarBand& band, bool captions)
    : dl_(ImGui::GetWindowDrawList()),
      winPos_(ImGui::GetWindowPos()),
      winW_(ImGui::GetWindowWidth()),
      captions_(captions),
      band_(band) {
  const auto& style = ImGui::GetStyle();
  right_ = winPos_.x + winW_ - style.WindowPadding.x;
  groupH_ = (captions_ ? captionSize() + style.ItemSpacing.y : 0.0f) + ImGui::GetFrameHeight();
  dl_->ChannelsSplit(2);
  dl_->ChannelsSetCurrent(1);
}

void Toolbar::noteGroup() {
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  groups_.emplace_back(a.x, a.y, b.x, b.y);
}

bool ToolbarBand::onControl(float x, float y) const {
  constexpr float kMargin = 2.0f;
  for (const auto& g : groups)
    if (x >= g.x - kMargin && x <= g.z + kMargin && y >= g.y - kMargin && y <= g.w + kMargin) return true;
  return false;
}

void Toolbar::beginGroup(const char* title, float width) {
  if (!first_) noteGroup();
  if (!first_) {
    if (ImGui::GetItemRectMax().x + kGroupGap + width <= rowRight()) {
      ImGui::SameLine(0, kGroupGap);
      const ImVec2 c = ImGui::GetCursorScreenPos();
      dl_->AddLine(ImVec2(c.x - kGroupGap * 0.5f, c.y + 2), ImVec2(c.x - kGroupGap * 0.5f, c.y + groupH_ - 2), kDivider);
    } else {
      ImGui::Dummy(ImVec2(0, 2));
      firstRow_ = false;
    }
  }
  if (first_ && band_.leadingInset > 0.0f) {
    ImGui::SetCursorScreenPos(ImVec2(std::max(ImGui::GetCursorScreenPos().x, winPos_.x + band_.leadingInset),
                                     ImGui::GetCursorScreenPos().y));
  }
  first_ = false;
  ImGui::BeginGroup();
  if (captions_) caption(title);
}

void Toolbar::beginRightGroup(float width) {
  if (!first_) noteGroup();
  if (ImGui::GetItemRectMax().x + kGroupGap + width <= rowRight()) ImGui::SameLine(rowRight() - winPos_.x - width);
  else firstRow_ = false;
  first_ = false;
  ImGui::BeginGroup();
  if (captions_) caption("");
}

void Toolbar::finish() {
  if (!first_) noteGroup();
  band_.groups = std::move(groups_);
  const auto& style = ImGui::GetStyle();
  const float bottom = ImGui::GetItemRectMax().y + style.WindowPadding.y * 0.75f;
  band_.bottom = bottom;
  band_.rowBottom = std::min(bottom, winPos_.y + style.WindowPadding.y * 1.75f + groupH_);
  dl_->ChannelsSetCurrent(0);
  dl_->AddRectFilled(ImVec2(winPos_.x, winPos_.y), ImVec2(winPos_.x + winW_, bottom), theme::kSurfaceToolbar);
  dl_->AddLine(ImVec2(winPos_.x, bottom), ImVec2(winPos_.x + winW_, bottom), theme::kBorderStrong);
  dl_->ChannelsMerge();
  ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, bottom + style.WindowPadding.y * 0.75f));
}

void Toolbar::popupBelowItem() {
  // Opens towards the window's middle, so it never spills past the window: a button in the
  // right half gets its popup's right edge under its own, and one in the lower half opens
  // upwards, the popup's bottom just above the button.
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const auto* vp = ImGui::GetMainViewport();
  const bool right = (a.x + b.x) * 0.5f > vp->WorkPos.x + vp->WorkSize.x * 0.5f;
  const bool up = (a.y + b.y) * 0.5f > vp->WorkPos.y + vp->WorkSize.y * 0.5f;
  ImGui::SetNextWindowPos(ImVec2(right ? b.x : a.x, up ? a.y - 4 : b.y + 4), ImGuiCond_Always,
                          ImVec2(right ? 1.0f : 0.0f, up ? 1.0f : 0.0f));
}

}  // namespace tormix::desktop
