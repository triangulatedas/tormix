#include "midi_view_ui.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace tormix::desktop::midiui {

void light(bool on, float size, const char* tip) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float r = size * 0.3f;
  const ImVec2 c(p.x + size * 0.5f, p.y + ImGui::GetFrameHeight() * 0.5f);
  ImGui::GetWindowDrawList()->AddCircleFilled(c, r, on ? kLightOn : kLightOff);
  ImGui::Dummy(ImVec2(size, ImGui::GetFrameHeight()));
  if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
}

namespace {

std::string channelText(int ch, const char* zero) { return ch == 0 ? zero : std::format("Channel {}", ch); }

}  // namespace

std::string shortName(const midi::InstrumentProfile& p) {
  if (!p.manufacturer.empty() && p.name.starts_with(p.manufacturer + " ")) return p.name.substr(p.manufacturer.size() + 1);
  return p.name;
}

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

std::string transposeText(int st) {
  if (st == 0) return "None";
  if (st % 12 == 0) {
    const int o = st / 12;
    return std::format("{:+} octave{}", o, o == 1 || o == -1 ? "" : "s");
  }
  return std::format("{:+} semitone{}", st, st == 1 || st == -1 ? "" : "s");
}

std::string curveText(int c, std::string_view gap) {
  return c == 0 ? "Linear" : c > 0 ? std::format("Soft{}{}", gap, c) : std::format("Hard{}{}", gap, -c);
}

std::string midiPanText(int pan) { return panText(pan < 0 ? 0 : pan - 64); }

Card::Card(const char* id, const char* title, const std::string& summary, float width, bool defaultOpen,
           std::optional<ui::Icon> icon, bool warn) {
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

Card::~Card() {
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

float row(const char* label, float w) {
  const float lw = std::round(w * 0.32f);
  const float x0 = ImGui::GetCursorPosX();
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", label);
  ImGui::SameLine();
  ImGui::SetCursorPosX(x0 + lw);
  return w - lw;
}

}  // namespace tormix::desktop::midiui
