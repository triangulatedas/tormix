#include "widgets.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace oqm::ui {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

float dragStep(float pixels, float range) {
  const float fine = ImGui::GetIO().KeyShift ? 0.2f : 1.0f;
  return pixels / range * fine;
}

bool applyWheel(float* v, float step) {
  if (!ImGui::IsItemHovered()) return false;
  const float wheel = ImGui::GetIO().MouseWheel;
  if (wheel == 0.0f) return false;
  *v = std::clamp(*v + wheel * step * (ImGui::GetIO().KeyShift ? 0.2f : 1.0f), 0.0f, 1.0f);
  return true;
}

}  // namespace

bool knob(const char* id, float* v, float diameter, const char* valueText) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float textH = ImGui::GetTextLineHeight();
  ImGui::InvisibleButton("##knob", ImVec2(diameter, diameter + textH));
  bool changed = false;
  if (ImGui::IsItemActive()) {
    const float dy = ImGui::GetIO().MouseDelta.y;
    if (dy != 0.0f) {
      *v = std::clamp(*v - dragStep(dy, 200.0f), 0.0f, 1.0f);
      changed = true;
    }
  }
  changed |= applyWheel(v, 0.02f);

  auto* dl = ImGui::GetWindowDrawList();
  const float r = diameter * 0.5f;
  const ImVec2 c(pos.x + r, pos.y + r);
  const float a0 = 0.75f * kPi;
  const float a1 = 2.25f * kPi;
  const float av = a0 + (a1 - a0) * *v;
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  dl->AddCircleFilled(c, r - 2.0f, ImGui::GetColorU32(hot ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 32);
  dl->PathArcTo(c, r - 4.0f, a0, a1, 32);
  dl->PathStroke(IM_COL32(70, 70, 80, 255), 0, 3.0f);
  dl->PathArcTo(c, r - 4.0f, a0, av, 32);
  dl->PathStroke(IM_COL32(240, 170, 60, 255), 0, 3.0f);
  dl->AddLine(c, ImVec2(c.x + std::cos(av) * (r - 7.0f), c.y + std::sin(av) * (r - 7.0f)), IM_COL32(235, 235, 235, 255),
              2.0f);
  if (valueText) {
    const ImVec2 ts = ImGui::CalcTextSize(valueText);
    dl->AddText(ImVec2(pos.x + (diameter - ts.x) * 0.5f, pos.y + diameter), ImGui::GetColorU32(ImGuiCol_Text), valueText);
  }
  ImGui::PopID();
  return changed;
}

namespace {

// Bar from the bottom up to `db`: green, yellow above -18 dBFS, red above -6 dBFS.
void drawMeter(ImDrawList* dl, float x0, float x1, float top, float bottom, const MeterView& m) {
  const auto y = [&](float db) {
    const float t = std::clamp((db - kMeterFloorDb) / -kMeterFloorDb, 0.0f, 1.0f);
    return bottom - (bottom - top) * t;
  };
  dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), IM_COL32(18, 18, 22, 255));
  struct Zone {
    float from, to;
    ImU32 color;
  };
  constexpr Zone zones[] = {{kMeterFloorDb, -18.0f, IM_COL32(70, 200, 90, 255)},
                            {-18.0f, -6.0f, IM_COL32(230, 200, 60, 255)},
                            {-6.0f, 0.0f, IM_COL32(235, 70, 60, 255)}};
  for (const auto& z : zones) {
    if (m.db <= z.from) break;
    dl->AddRectFilled(ImVec2(x0, y(std::min(m.db, z.to))), ImVec2(x1, y(z.from)), z.color);
  }
  if (m.peakDb > kMeterFloorDb) {
    const float py = y(m.peakDb);
    dl->AddLine(ImVec2(x0, py), ImVec2(x1, py), m.peakDb >= -0.1f ? IM_COL32(255, 80, 70, 255) : IM_COL32(230, 230, 235, 255),
                2.0f);
  }
}

}  // namespace

bool fader(const char* id, float* v, ImVec2 size, ImU32 accent, std::span<const MeterView> meters, ImU32 capColor) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##fader", size);
  bool changed = false;
  const float capH = std::max(14.0f, size.y * 0.06f);
  const float travel = std::max(1.0f, size.y - capH);
  if (ImGui::IsItemActive()) {
    const float dy = ImGui::GetIO().MouseDelta.y;
    if (dy != 0.0f) {
      *v = std::clamp(*v - dragStep(dy, travel), 0.0f, 1.0f);
      changed = true;
    }
  }
  changed |= applyWheel(v, 0.01f);

  auto* dl = ImGui::GetWindowDrawList();
  const float cx = pos.x + size.x * 0.5f;
  const float top = pos.y + capH * 0.5f;
  const float bottom = pos.y + size.y - capH * 0.5f;
  // track + fill
  dl->AddRectFilled(ImVec2(cx - 2.0f, top), ImVec2(cx + 2.0f, bottom), IM_COL32(25, 25, 30, 255), 2.0f);
  const float capY = bottom - travel * *v;
  dl->AddRectFilled(ImVec2(cx - 2.0f, capY), ImVec2(cx + 2.0f, bottom), accent, 2.0f);
  // scale ticks
  for (int i = 0; i <= 10; ++i) {
    const float y = bottom - travel * static_cast<float>(i) / 10.0f;
    const float w = (i % 5 == 0) ? 8.0f : 4.0f;
    dl->AddLine(ImVec2(cx - 6.0f - w, y), ImVec2(cx - 6.0f, y), IM_COL32(90, 90, 100, 255));
  }
  // cap
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  const float capW = std::min(size.x - 8.0f, 34.0f);
  const ImVec2 c0(cx - capW * 0.5f, capY - capH * 0.5f);
  const ImVec2 c1(cx + capW * 0.5f, capY + capH * 0.5f);
  const ImU32 capFill = capColor ? capColor : hot ? IM_COL32(205, 205, 215, 255) : IM_COL32(170, 170, 180, 255);
  dl->AddRectFilled(c0, c1, capFill, 3.0f);
  if (capColor && hot) dl->AddRect(c0, c1, IM_COL32(255, 255, 255, 200), 3.0f, 0, 1.5f);
  dl->AddLine(ImVec2(c0.x + 3.0f, capY), ImVec2(c1.x - 3.0f, capY), IM_COL32(30, 30, 30, 255), 2.0f);
  // meters, right-aligned in the space beside the cap
  constexpr float kBarW = 5.0f;
  constexpr float kGap = 2.0f;
  float x = pos.x + size.x - 1.0f;
  for (auto it = meters.rbegin(); it != meters.rend(); ++it) {
    drawMeter(dl, x - kBarW, x, top, bottom, *it);
    x -= kBarW + kGap;
  }
  ImGui::PopID();
  return changed;
}

bool toggle(const char* label, bool on, ImVec2 size, ImU32 onColor) {
  if (on) {
    ImGui::PushStyleColor(ImGuiCol_Button, onColor);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, onColor);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, onColor);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(20, 20, 20, 255));
  }
  const bool clicked = ImGui::Button(label, size);
  if (on) ImGui::PopStyleColor(4);
  return clicked;
}

bool pan(const char* id, float* v, float width) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetFrameHeight() * 0.6f;
  ImGui::InvisibleButton("##pan", ImVec2(width, h));
  bool changed = false;
  if (ImGui::IsItemActive()) {
    const float dx = ImGui::GetIO().MouseDelta.x;
    if (dx != 0.0f) {
      *v = std::clamp(*v + dragStep(dx, width * 1.5f), 0.0f, 1.0f);
      changed = true;
    }
  }
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    *v = 0.5f;
    changed = true;
  }
  changed |= applyWheel(v, 0.02f);

  auto* dl = ImGui::GetWindowDrawList();
  const float cy = pos.y + h * 0.5f;
  const float x0 = pos.x + 3.0f;
  const float x1 = pos.x + width - 3.0f;
  const float mid = (x0 + x1) * 0.5f;
  const float px = x0 + (x1 - x0) * *v;
  dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), IM_COL32(25, 25, 30, 255), 2.0f);
  dl->AddRectFilled(ImVec2(std::min(mid, px), cy - 2.0f), ImVec2(std::max(mid, px), cy + 2.0f),
                    IM_COL32(120, 180, 240, 255), 2.0f);
  dl->AddLine(ImVec2(mid, cy - 4.0f), ImVec2(mid, cy + 4.0f), IM_COL32(110, 110, 120, 255));
  dl->AddCircleFilled(ImVec2(px, cy), 4.5f, IM_COL32(220, 220, 230, 255));
  ImGui::PopID();
  return changed;
}

bool stereoWidth(const char* id, float* v, float width) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetFrameHeight() * 0.6f;
  ImGui::InvisibleButton("##width", ImVec2(width, h));
  bool changed = false;
  if (ImGui::IsItemActive()) {
    const float dx = ImGui::GetIO().MouseDelta.x;
    if (dx != 0.0f) {
      *v = std::clamp(*v + dragStep(dx, width * 0.75f), 0.0f, 1.0f);
      changed = true;
    }
  }
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    *v = 1.0f;
    changed = true;
  }
  changed |= applyWheel(v, 0.02f);

  auto* dl = ImGui::GetWindowDrawList();
  const float cy = pos.y + h * 0.5f;
  const float x0 = pos.x + 5.0f;
  const float x1 = pos.x + width - 5.0f;
  const float mid = (x0 + x1) * 0.5f;
  const float half = (x1 - x0) * 0.5f * *v;
  const ImU32 spread = IM_COL32(120, 180, 240, 255);
  dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), IM_COL32(25, 25, 30, 255), 2.0f);
  dl->AddRectFilled(ImVec2(mid - half, cy - 3.0f), ImVec2(mid + half, cy + 3.0f), spread, 3.0f);
  dl->AddLine(ImVec2(mid, cy - 5.0f), ImVec2(mid, cy + 5.0f), IM_COL32(110, 110, 120, 255));
  // L and R positions
  dl->AddCircleFilled(ImVec2(mid - half, cy), 4.5f, IM_COL32(220, 220, 230, 255));
  dl->AddCircleFilled(ImVec2(mid + half, cy), 4.5f, IM_COL32(220, 220, 230, 255));
  ImGui::PopID();
  return changed;
}

}  // namespace oqm::ui
