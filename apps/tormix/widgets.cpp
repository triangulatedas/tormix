#include "widgets.hpp"

#include "theme.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <numbers>

namespace tormix::ui {

std::size_t utf8Prefix(std::string_view s, std::size_t n) {
  if (n >= s.size()) return s.size();
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;  // s[n] would start the cut-off part
  return n;
}

std::string fitText(std::string_view text, float width, float fontSize) {
  auto measure = [&](std::string_view t) {
    const char* end = t.data() + t.size();
    return fontSize > 0.0f ? ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0, t.data(), end).x
                           : ImGui::CalcTextSize(t.data(), end).x;
  };
  if (measure(text) <= width) return std::string(text);
  std::string s;
  for (std::size_t n = utf8Prefix(text, text.size() - 1); n > 0; n = utf8Prefix(text, n - 1)) {
    s.assign(text.substr(0, n));
    s += "..";
    if (measure(s) <= width) return s;
  }
  return "..";
}

ImU32 withAlpha(ImU32 c, float a) {
  const auto alpha = static_cast<ImU32>(std::clamp(a, 0.0f, 1.0f) * static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF));
  return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

ImU32 setAlpha(ImU32 c, unsigned a) { return (c & ~IM_COL32_A_MASK) | ((static_cast<ImU32>(a) & 0xFF) << IM_COL32_A_SHIFT); }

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

// Detent: dragging holds the value at `detent` for kDetentPx of mouse travel on each side,
// so 0 dB / centre is easy to hit. The unsnapped position lives in ImGui storage while dragging.
constexpr float kDetentPx = 14.0f;

float toRaw(float v, float d, float z) { return v < d ? v - z : v > d ? v + z : d; }
float fromRaw(float raw, float d, float z) {
  return std::clamp(raw < d - z ? raw + z : raw > d + z ? raw - z : d, 0.0f, 1.0f);
}

// The control drawn last is being dragged. The press of a double-click, which puts a control back, is
// no drag: the hand's shake while the button is held would move it off again.
bool dragging() { return ImGui::IsItemActive() && ImGui::GetIO().MouseClickedLastCount[ImGuiMouseButton_Left] < 2; }

// `delta` is the normalized change for this frame; `range` the pixels for full travel. Returns true when *v changed.
bool dragDetent(float* v, float delta, float range, float detent) {
  const float before = *v;
  if (detent < 0.0f) {
    *v = std::clamp(*v + delta, 0.0f, 1.0f);
    return *v != before;
  }
  const float z = kDetentPx / range;
  auto* store = ImGui::GetStateStorage();
  const ImGuiID key = ImGui::GetItemID();
  if (ImGui::GetIO().KeyShift) {  // fine adjust: no detent, so values right next to it can be set
    *v = std::clamp(*v + delta, 0.0f, 1.0f);
    store->SetFloat(key, toRaw(*v, detent, z));
    return *v != before;
  }
  float raw = ImGui::IsItemActivated() ? toRaw(*v, detent, z) : store->GetFloat(key, toRaw(*v, detent, z));
  raw = std::clamp(raw + delta, -z, 1.0f + z);
  store->SetFloat(key, raw);
  *v = fromRaw(raw, detent, z);
  return *v != before;
}

// Mouse wheel; a step that would cross the detent stops on it.
bool wheelDetent(float* v, float step, float detent) {
  const float before = *v;
  if (!applyWheel(v, step)) return false;
  if (detent >= 0.0f && before != detent && (before - detent) * (*v - detent) < 0.0f) *v = detent;
  return *v != before;
}

}  // namespace

bool knob(const char* id, float* v, float diameter, const char* valueText, ImU32 arcColor, bool fromCentre, float detent) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float textH = ImGui::GetTextLineHeight();
  ImGui::InvisibleButton("##knob", ImVec2(diameter, diameter + textH));
  bool changed = false;
  if (dragging()) {
    const float dy = ImGui::GetIO().MouseDelta.y;
    if (dy != 0.0f || ImGui::IsItemActivated()) changed = dragDetent(v, -dragStep(dy, 200.0f), 200.0f, detent);
  }
  changed |= wheelDetent(v, 0.02f, detent);

  auto* dl = ImGui::GetWindowDrawList();
  const float r = diameter * 0.5f;
  const ImVec2 c(pos.x + r, pos.y + r);
  const float a0 = 0.75f * kPi;
  const float a1 = 2.25f * kPi;
  const float av = a0 + (a1 - a0) * *v;
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  dl->AddCircleFilled(c, r - 2.0f, ImGui::GetColorU32(hot ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 32);
  dl->PathArcTo(c, r - 4.0f, a0, a1, 32);
  dl->PathStroke(theme::kKnobTrack, 0, 3.0f);
  const float aStart = fromCentre ? (a0 + a1) * 0.5f : a0;
  dl->PathArcTo(c, r - 4.0f, std::min(aStart, av), std::max(aStart, av), 32);
  dl->PathStroke(arcColor ? arcColor : theme::kKnobArc, 0, 3.0f);
  if (detent >= 0.0f) {  // detent mark just outside the arc
    const float ad = a0 + (a1 - a0) * detent;
    dl->AddCircleFilled(ImVec2(c.x + std::cos(ad) * (r + 0.5f), c.y + std::sin(ad) * (r + 0.5f)), 1.6f,
                        *v == detent ? theme::kDetent : theme::kKnobTick);
  }
  dl->AddLine(c, ImVec2(c.x + std::cos(av) * (r - 7.0f), c.y + std::sin(av) * (r - 7.0f)), theme::kKnobPointer,
              2.0f);
  if (valueText) {
    const ImVec2 ts = ImGui::CalcTextSize(valueText);
    dl->AddText(ImVec2(pos.x + (diameter - ts.x) * 0.5f, pos.y + diameter), ImGui::GetColorU32(ImGuiCol_Text), valueText);
  }
  ImGui::PopID();
  return changed;
}

namespace {

}  // namespace

void meterBar(ImDrawList* dl, ImVec2 a, ImVec2 b, const MeterView& v, bool vertical, const MeterStyle& style) {
  // Where `db` is along the bar: from the bottom up, or from the left.
  const auto at = [&](float db) {
    const float t = std::clamp((db - kMeterFloorDb) / -kMeterFloorDb, 0.0f, 1.0f);
    return vertical ? b.y - (b.y - a.y) * t : a.x + (b.x - a.x) * t;
  };
  dl->AddRectFilled(a, b, theme::kSurfaceWell, style.rounding);
  struct Zone {
    float from, to;
    ImU32 color;
  };
  constexpr Zone zones[] = {{kMeterFloorDb, -18.0f, theme::kMeterGreen},
                            {-18.0f, -6.0f, theme::kMeterYellow},
                            {-6.0f, 0.0f, theme::kMeterRed}};
  for (const auto& z : zones) {
    if (v.db <= z.from) break;
    const float from = at(z.from), to = at(std::min(v.db, z.to));
    if (vertical) dl->AddRectFilled(ImVec2(a.x, to), ImVec2(b.x, from), z.color);
    else dl->AddRectFilled(ImVec2(from, a.y), ImVec2(to, b.y), z.color);
  }
  if (v.peakDb > kMeterFloorDb) {
    const float at0 = at(v.peakDb);
    const ImU32 col = style.clipColor && v.peakDb >= -0.1f ? theme::kMeterClip : theme::kMeterPeak;
    if (vertical) dl->AddLine(ImVec2(a.x, at0), ImVec2(b.x, at0), col, style.peakThickness);
    else dl->AddLine(ImVec2(at0, a.y), ImVec2(at0, b.y), col, style.peakThickness);
  }
}

bool fader(const char* id, float* v, ImVec2 size, ImU32 accent, std::span<const MeterView> meters, float detent, bool record) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##fader", size);
  bool changed = false;
  const float capH = std::max(14.0f, size.y * 0.06f);
  const float travel = std::max(1.0f, size.y - capH);
  if (dragging()) {
    const float dy = ImGui::GetIO().MouseDelta.y;
    if (dy != 0.0f || ImGui::IsItemActivated()) changed = dragDetent(v, -dragStep(dy, travel), travel, detent);
  }
  if (detent >= 0.0f && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    changed = *v != detent;
    *v = detent;
  }
  changed |= wheelDetent(v, 0.01f, detent);

  auto* dl = ImGui::GetWindowDrawList();
  const float cx = pos.x + size.x * 0.5f;
  const float top = pos.y + capH * 0.5f;
  const float bottom = pos.y + size.y - capH * 0.5f;
  // track + fill
  dl->AddRectFilled(ImVec2(cx - 2.0f, top), ImVec2(cx + 2.0f, bottom), theme::kSurfaceSlot, 2.0f);
  const float capY = bottom - travel * *v;
  dl->AddRectFilled(ImVec2(cx - 2.0f, capY), ImVec2(cx + 2.0f, bottom), accent, 2.0f);
  // scale ticks
  for (int i = 0; i <= 10; ++i) {
    const float y = bottom - travel * static_cast<float>(i) / 10.0f;
    const float w = (i % 5 == 0) ? 8.0f : 4.0f;
    dl->AddLine(ImVec2(cx - 6.0f - w, y), ImVec2(cx - 6.0f, y), theme::kFaderTick);
  }
  if (detent >= 0.0f) {  // 0 dB mark, both sides of the track
    const float y = bottom - travel * detent;
    const ImU32 col = *v == detent ? theme::kDetent : theme::kFaderLabel;
    dl->AddLine(ImVec2(cx - 18.0f, y), ImVec2(cx - 5.0f, y), col, 2.0f);
    dl->AddLine(ImVec2(cx + 5.0f, y), ImVec2(cx + 9.0f, y), col, 2.0f);
  }
  // cap
  const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
  const float capW = std::min(size.x - 8.0f, 34.0f);
  const ImVec2 c0(cx - capW * 0.5f, capY - capH * 0.5f);
  const ImVec2 c1(cx + capW * 0.5f, capY + capH * 0.5f);
  dl->AddRectFilled(c0, c1, hot ? theme::kFaderCapHot : theme::kFaderCap, theme::kRadiusFrame);
  if (record) dl->AddLine(ImVec2(c0.x + 3.0f, capY), ImVec2(c1.x - 3.0f, capY), theme::kStateRecord, 3.5f);
  else dl->AddLine(ImVec2(c0.x + 3.0f, capY), ImVec2(c1.x - 3.0f, capY), theme::kFaderCapLine, 2.0f);
  // meters, right-aligned in the space beside the cap
  constexpr float kBarW = 5.0f;
  constexpr float kGap = 2.0f;
  float x = pos.x + size.x - 1.0f;
  for (auto it = meters.rbegin(); it != meters.rend(); ++it) {
    meterBar(dl, ImVec2(x - kBarW, top), ImVec2(x, bottom), *it, true);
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
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextOnLit);
  }
  // A label wider than the button (48V and PAD side by side on a strip): drawn smaller, to fit.
  const char* end = label + std::strlen(label);
  if (const char* hash = std::strstr(label, "##")) end = hash;
  const float room = size.x - 2.0f * ImGui::GetStyle().FramePadding.x;
  const float textW = ImGui::CalcTextSize(label, end).x;
  bool clicked = false;
  if (size.x <= 0.0f || textW <= room) {
    clicked = ImGui::Button(label, size);
  } else {
    ImGui::PushID(label);
    clicked = ImGui::Button("##toggle", size);
    ImGui::PopID();
    const float full = ImGui::GetFontSize();
    const float px = std::max(full * 0.72f, full * room / textW);
    const ImVec2 t = ImGui::GetFont()->CalcTextSizeA(px, FLT_MAX, 0.0f, label, end);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    auto* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(a, b, true);
    dl->AddText(ImGui::GetFont(), px, ImVec2(a.x + (b.x - a.x - t.x) * 0.5f, a.y + (b.y - a.y - t.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), label, end);
    dl->PopClipRect();
  }
  if (on) ImGui::PopStyleColor(4);
  return clicked;
}

namespace {

const char* labelEnd(const char* label) {
  const char* hash = std::strstr(label, "##");
  return hash ? hash : label + std::strlen(label);
}

ImU32 frameColor(bool on, ImU32 onColor) {
  if (on) return onColor;
  if (ImGui::IsItemActive()) return ImGui::GetColorU32(ImGuiCol_FrameBgActive);
  return ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
}

}  // namespace

namespace {
// A segment's background: rounded at the outer ends of its row only.
void segFrame(ImDrawList* dl, ImVec2 p, ImVec2 size, ImU32 bg, Seg pos) {
  const ImDrawFlags corners = pos == Seg::First    ? ImDrawFlags_RoundCornersLeft
                              : pos == Seg::Last   ? ImDrawFlags_RoundCornersRight
                              : pos == Seg::Middle ? ImDrawFlags_RoundCornersNone
                                                   : ImDrawFlags_RoundCornersAll;
  dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, ImGui::GetStyle().FrameRounding + 1.0f, corners);
}
}  // namespace

float segmentWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2;
}

bool segment(const char* label, bool on, ImU32 onColor, Seg pos) {
  const ImVec2 size(segmentWidth(label), ImGui::GetFrameHeight());
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(label, size);
  auto* dl = ImGui::GetWindowDrawList();
  ImU32 bg = frameColor(on, onColor);
  if (on && ImGui::IsItemHovered()) bg = setAlpha(bg, 0xE0);
  segFrame(dl, p, size, bg, pos);
  const ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
  dl->AddText(ImVec2(p.x + (size.x - ts.x) * 0.5f, p.y + (size.y - ts.y) * 0.5f),
              on ? theme::kTextOnLit : ImGui::GetColorU32(ImGuiCol_Text), label, labelEnd(label));
  return clicked;
}

float dropdownWidth(const char* label) { return segmentWidth(label) + ImGui::GetFontSize() * 0.9f; }

bool dropdown(const char* label) {
  const ImVec2 size(dropdownWidth(label), ImGui::GetFrameHeight());
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(label, size);
  auto* dl = ImGui::GetWindowDrawList();
  const ImU32 border = theme::kDropdownBorder;
  if (ImGui::IsItemHovered() || ImGui::IsItemActive())
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ImGui::GetColorU32(ImGuiCol_FrameBgHovered),
                      ImGui::GetStyle().FrameRounding + 1.0f);
  dl->AddRect(p, ImVec2(p.x + size.x, p.y + size.y), border, ImGui::GetStyle().FrameRounding + 1.0f);
  const ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
  const float padX = ImGui::GetStyle().FramePadding.x;
  dl->AddText(ImVec2(p.x + padX, p.y + (size.y - ts.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), label, labelEnd(label));
  const float a = ImGui::GetFontSize() * 0.22f;
  const ImVec2 c(p.x + size.x - padX - a, p.y + size.y * 0.5f + a * 0.3f);
  dl->AddTriangleFilled(ImVec2(c.x - a, c.y - a * 0.6f), ImVec2(c.x + a, c.y - a * 0.6f), ImVec2(c.x, c.y + a * 0.6f),
                        theme::kDropdownCaret);
  return clicked;
}

bool linkIcon(const char* id, bool on, float size, ImU32 onColor) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), frameColor(on, onColor), ImGui::GetStyle().FrameRounding + 1.0f);
  const ImU32 ink = on ? theme::kTextOnLit : theme::kTextCaption;
  const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
  const float len = size * 0.42f;  // one chain link
  const float h = size * 0.30f;
  const float th = std::max(1.5f, size * 0.075f);
  auto link = [&](float cx) {
    dl->AddRect(ImVec2(cx - len * 0.5f, c.y - h * 0.5f), ImVec2(cx + len * 0.5f, c.y + h * 0.5f), ink, h * 0.5f, 0, th);
  };
  if (on) {  // two links hooked into each other
    link(c.x - len * 0.32f);
    link(c.x + len * 0.32f);
  } else {   // pulled apart, with a small break between them
    link(c.x - len * 0.62f);
    link(c.x + len * 0.62f);
    dl->AddLine(ImVec2(c.x - size * 0.06f, c.y - h * 0.85f), ImVec2(c.x - size * 0.02f, c.y - h * 0.45f), ink, th * 0.8f);
    dl->AddLine(ImVec2(c.x + size * 0.06f, c.y + h * 0.85f), ImVec2(c.x + size * 0.02f, c.y + h * 0.45f), ink, th * 0.8f);
  }
  return clicked;
}

bool pan(const char* id, float* v, float width) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetFrameHeight() * 0.6f;
  ImGui::InvisibleButton("##pan", ImVec2(width, h));
  bool changed = false;
  if (dragging()) {
    const float dx = ImGui::GetIO().MouseDelta.x;
    // Pan travel is short, so give it a longer drag range; the detent holds the centre.
    if (dx != 0.0f || ImGui::IsItemActivated()) changed = dragDetent(v, dragStep(dx, 160.0f), 160.0f, 0.5f);
  }
  if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    *v = 0.5f;
    changed = true;
  }
  changed |= wheelDetent(v, 0.02f, 0.5f);

  auto* dl = ImGui::GetWindowDrawList();
  const float cy = pos.y + h * 0.5f;
  const float x0 = pos.x + 3.0f;
  const float x1 = pos.x + width - 3.0f;
  const float mid = (x0 + x1) * 0.5f;
  const float px = x0 + (x1 - x0) * *v;
  dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), theme::kSurfaceSlot, 2.0f);
  dl->AddRectFilled(ImVec2(std::min(mid, px), cy - 2.0f), ImVec2(std::max(mid, px), cy + 2.0f),
                    theme::kPanSpread, 2.0f);
  dl->AddLine(ImVec2(mid, cy - 4.0f), ImVec2(mid, cy + 4.0f), theme::kPanCenter);
  dl->AddCircleFilled(ImVec2(px, cy), 4.5f, theme::kPanThumb);
  ImGui::PopID();
  return changed;
}

bool stereoWidth(const char* id, float* v, float width) {
  ImGui::PushID(id);
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetFrameHeight() * 0.6f;
  ImGui::InvisibleButton("##width", ImVec2(width, h));
  bool changed = false;
  if (dragging()) {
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
  const ImU32 spread = theme::kPanSpread;
  dl->AddRectFilled(ImVec2(x0, cy - 2.0f), ImVec2(x1, cy + 2.0f), theme::kSurfaceSlot, 2.0f);
  dl->AddRectFilled(ImVec2(mid - half, cy - 3.0f), ImVec2(mid + half, cy + 3.0f), spread, 3.0f);
  dl->AddLine(ImVec2(mid, cy - 5.0f), ImVec2(mid, cy + 5.0f), theme::kPanCenter);
  // L and R positions
  dl->AddCircleFilled(ImVec2(mid - half, cy), 4.5f, theme::kPanThumb);
  dl->AddCircleFilled(ImVec2(mid + half, cy), 4.5f, theme::kPanThumb);
  ImGui::PopID();
  return changed;
}


std::span<const InstrumentKind> instrumentKinds() {
  static constexpr InstrumentKind kKinds[] = {
      {"keys", "Keys", Icon::Keyboard},     {"piano", "Piano", Icon::Piano},     {"organ", "Organ", Icon::Organ},
      {"synth", "Synth", Icon::Synth},      {"module", "Synth module (19\" rack)", Icon::SynthModule},      {"guitar", "Guitar", Icon::Guitar},  {"bass", "Bass", Icon::Bass},
      {"drums", "Drums", Icon::Drums},      {"mic", "Voice / mic", Icon::Mic},   {"strings", "Strings", Icon::Strings},
      {"brass", "Brass / wind", Icon::Brass}, {"fx", "Effects / other", Icon::Sparkle},
  };
  return kKinds;
}

std::optional<Icon> kindIcon(std::string_view kind) {
  for (const auto& k : instrumentKinds())
    if (k.id == kind) return k.icon;
  return std::nullopt;
}

bool kindGrid(std::string& kind) {
  const float cell = ImGui::GetFrameHeight() * 1.6f;
  int n = 0;
  bool chosen = false;
  auto choice = [&](std::string_view id, std::optional<Icon> icon, std::string_view name) {
    if (n++ % 4) ImGui::SameLine(0, 2);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(n);
    if (ImGui::InvisibleButton("##k", ImVec2(cell, cell))) {
      kind = std::string(id);
      chosen = true;
      ImGui::CloseCurrentPopup();
    }
    const bool hot = ImGui::IsItemHovered(), cur = kind == id;
    auto* dl = ImGui::GetWindowDrawList();
    if (cur || hot) dl->AddRectFilled(p, ImVec2(p.x + cell, p.y + cell), cur ? theme::kControlOn : theme::kControlButtonHover, theme::kRadiusFrame);
    const ImVec2 c(p.x + cell * 0.5f, p.y + cell * 0.5f);
    const ImU32 ink = cur ? theme::kTextOnLit : theme::kText;
    if (icon) drawIcon(dl, *icon, c, cell * 0.72f, ink, cur ? ink : theme::kBrandSpark);
    else dl->AddCircle(c, cell * 0.16f, ink, 16, 1.5f);
    if (hot) ImGui::SetTooltip("%s", std::string(name).c_str());
    ImGui::PopID();
  };
  for (const auto& k : instrumentKinds()) choice(k.id, k.icon, k.name);
  choice("", std::nullopt, "None: the output's icon (a MIDI socket, or a plug-in rack)");
  return chosen;
}

void drawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float s, ImU32 col) { drawIcon(dl, icon, c, s, col, col); }

void drawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float s, ImU32 col, ImU32 accent) {
  const float th = std::max(1.5f, s * 0.10f);
  switch (icon) {
    case Icon::Power: {
      const float r = s * 0.36f;
      dl->PathArcTo(c, r, -kPi * 0.5f + 0.75f, kPi * 1.5f - 0.75f, 24);
      dl->PathStroke(col, ImDrawFlags_None, th);
      dl->AddLine(ImVec2(c.x, c.y - r - th * 0.5f), ImVec2(c.x, c.y - r * 0.15f), col, th);
      break;
    }
    case Icon::Mute: {
      const float x0 = c.x - s * 0.42f;
      const ImVec2 pts[] = {{x0, c.y - s * 0.14f},          {x0 + s * 0.18f, c.y - s * 0.14f}, {x0 + s * 0.42f, c.y - s * 0.38f},
                            {x0 + s * 0.42f, c.y + s * 0.38f}, {x0 + s * 0.18f, c.y + s * 0.14f}, {x0, c.y + s * 0.14f}};
      dl->AddConvexPolyFilled(pts, 6, col);
      const float xc = c.x + s * 0.24f, d = s * 0.15f;
      dl->AddLine(ImVec2(xc - d, c.y - d), ImVec2(xc + d, c.y + d), col, th);
      dl->AddLine(ImVec2(xc - d, c.y + d), ImVec2(xc + d, c.y - d), col, th);
      break;
    }
    case Icon::Solo: {
      // A spotlight: a dim lamp housing above, a faint beam, and the one spot it lights, bright.
      auto alpha = [&](float f) { return withAlpha(col, f); };
      // The lamp hangs up to the right and points down-left, so its pool of light on the floor
      // is stretched sideways, longer away from the lamp and brightest near it.
      const ImVec2 lampC(c.x + s * 0.26f, c.y - s * 0.28f), spot(c.x - s * 0.08f, c.y + s * 0.30f);
      ImVec2 d(spot.x - lampC.x, spot.y - lampC.y);
      const float len = std::sqrt(d.x * d.x + d.y * d.y);
      d = ImVec2(d.x / len, d.y / len);
      const ImVec2 n(-d.y, d.x);  // across the lamp
      auto at = [&](ImVec2 p, float along, float across) {
        return ImVec2(p.x + d.x * along + n.x * across, p.y + d.y * along + n.y * across);
      };
      const float backW = s * 0.06f, lampW = s * 0.14f, depth = s * 0.09f;
      const ImVec2 lamp[] = {at(lampC, -depth, -backW), at(lampC, -depth, backW), at(lampC, depth, lampW), at(lampC, depth, -lampW)};
      dl->AddConvexPolyFilled(lamp, 4, alpha(0.35f));
      dl->AddPolyline(lamp, 4, alpha(0.6f), ImDrawFlags_Closed, std::max(1.0f, th * 0.6f));
      const float rx = s * 0.36f, ry = s * 0.09f;
      // The beam: from the lamp's mouth (its left and right corners) to the ends of the pool.
      const ImVec2 mouthL = lamp[2].x < lamp[3].x ? lamp[2] : lamp[3], mouthR = lamp[2].x < lamp[3].x ? lamp[3] : lamp[2];
      const ImVec2 beam[] = {mouthL, mouthR, ImVec2(spot.x + rx * 0.8f, spot.y), ImVec2(spot.x - rx, spot.y)};
      dl->AddConvexPolyFilled(beam, 4, alpha(0.22f));
      dl->AddEllipseFilled(spot, ImVec2(rx, ry), alpha(0.75f), 0.0f, 24);
      dl->AddEllipseFilled(ImVec2(spot.x + rx * 0.25f, spot.y), ImVec2(rx * 0.6f, ry * 0.8f), col, 0.0f, 20);
      break;
    }
    case Icon::Lock:
    case Icon::LockOpen: {
      // Closed = "locked on"; open = the shackle lifted, its left leg free.
      const bool open = icon == Icon::LockOpen;
      const float r = s * 0.17f, bodyTop = c.y - s * 0.02f, top = c.y - s * (open ? 0.22f : 0.12f);
      dl->PathArcTo(ImVec2(c.x, top), r, kPi, kPi * 2.0f, 16);
      dl->PathLineTo(ImVec2(c.x + r, bodyTop));
      dl->PathStroke(col, ImDrawFlags_None, th);
      dl->AddLine(ImVec2(c.x - r, top), ImVec2(c.x - r, open ? top + s * 0.06f : bodyTop), col, th);
      dl->AddRectFilled(ImVec2(c.x - s * 0.29f, bodyTop), ImVec2(c.x + s * 0.29f, c.y + s * 0.38f), col, s * 0.06f);
      break;
    }
    case Icon::Mixer: {
      // Three fader slots with their caps at different heights.
      const float caps[] = {-0.12f, 0.16f, -0.02f};
      for (int i = 0; i < 3; ++i) {
        const float x = c.x + (static_cast<float>(i) - 1.0f) * s * 0.27f;
        dl->AddLine(ImVec2(x, c.y - s * 0.36f), ImVec2(x, c.y + s * 0.36f), col, th * 0.7f);
        const float y = c.y + caps[i] * s;
        dl->AddRectFilled(ImVec2(x - s * 0.1f, y - s * 0.07f), ImVec2(x + s * 0.1f, y + s * 0.07f), col, 1.5f);
      }
      break;
    }
    case Icon::Midi: {
      // A 5-pin DIN socket: ring, five pins on the upper arc, the key notch at the bottom.
      const float r = s * 0.38f;
      dl->AddCircle(c, r, col, 28, th);
      for (int i = 0; i < 5; ++i) {
        const float a = kPi + static_cast<float>(i) * kPi / 4.0f;
        dl->AddCircleFilled(ImVec2(c.x + std::cos(a) * r * 0.55f, c.y + std::sin(a) * r * 0.55f + s * 0.04f), s * 0.05f, col, 8);
      }
      dl->AddRectFilled(ImVec2(c.x - s * 0.06f, c.y + r - s * 0.12f), ImVec2(c.x + s * 0.06f, c.y + r), col);
      break;
    }
    case Icon::Plus: {
      const float d = s * 0.30f;
      dl->AddLine(ImVec2(c.x - d, c.y), ImVec2(c.x + d, c.y), col, th * 1.2f);
      dl->AddLine(ImVec2(c.x, c.y - d), ImVec2(c.x, c.y + d), col, th * 1.2f);
      break;
    }
    case Icon::AllTracks:
    case Icon::OneTrack: {
      // Three track strips: all solid, or only the middle (selected) one.
      for (int i = 0; i < 3; ++i) {
        const float x = c.x + (static_cast<float>(i) - 1.0f) * s * 0.27f;
        const ImVec2 a(x - s * 0.09f, c.y - s * 0.32f), b(x + s * 0.09f, c.y + s * 0.32f);
        if (icon == Icon::AllTracks || i == 1) dl->AddRectFilled(a, b, col, 2.0f);
        else dl->AddRect(a, b, col, 2.0f, 0, th * 0.6f);
      }
      break;
    }
    case Icon::Keyboard: {
      const ImVec2 a(c.x - s * 0.42f, c.y - s * 0.28f), b(c.x + s * 0.42f, c.y + s * 0.28f);
      dl->AddRect(a, b, col, 2.0f, 0, th * 0.7f);
      const float kw = (b.x - a.x) / 4.0f;
      for (float i : {1.0f, 2.0f, 3.0f}) {
        dl->AddLine(ImVec2(a.x + kw * i, a.y), ImVec2(a.x + kw * i, b.y), col, th * 0.6f);
        dl->AddRectFilled(ImVec2(a.x + kw * i - kw * 0.28f, a.y), ImVec2(a.x + kw * i + kw * 0.28f, c.y + s * 0.04f), col);
      }
      break;
    }
    case Icon::Gear: {
      const int teeth = 8;
      const float ro = s * 0.40f, ri = s * 0.30f;
      for (int i = 0; i < teeth * 4; ++i) {
        const float a = static_cast<float>(i) * kPi * 2.0f / static_cast<float>(teeth * 4);
        const float r = (i % 4 == 1 || i % 4 == 2) ? ro : ri;
        dl->PathLineTo(ImVec2(c.x + std::cos(a) * r, c.y + std::sin(a) * r));
      }
      dl->PathStroke(col, ImDrawFlags_Closed, th * 0.8f);
      dl->AddCircle(c, s * 0.12f, col, 16, th * 0.8f);
      break;
    }
    case Icon::Panic: {
      // A stop-sign octagon with an exclamation mark.
      const float r = s * 0.40f;
      for (int i = 0; i < 8; ++i) {
        const float a = kPi / 8.0f + static_cast<float>(i) * kPi / 4.0f;
        dl->PathLineTo(ImVec2(c.x + std::cos(a) * r, c.y + std::sin(a) * r));
      }
      dl->PathStroke(col, ImDrawFlags_Closed, th);
      dl->AddLine(ImVec2(c.x, c.y - s * 0.20f), ImVec2(c.x, c.y + s * 0.06f), col, th * 1.1f);
      dl->AddCircleFilled(ImVec2(c.x, c.y + s * 0.17f), th * 0.65f, col, 8);
      break;
    }
    case Icon::Fader: {
      // One fader: slot with a cap.
      dl->AddLine(ImVec2(c.x, c.y - s * 0.38f), ImVec2(c.x, c.y + s * 0.38f), col, th * 0.8f);
      dl->AddRectFilled(ImVec2(c.x - s * 0.20f, c.y - s * 0.02f - s * 0.09f), ImVec2(c.x + s * 0.20f, c.y - s * 0.02f + s * 0.09f), col, 2.0f);
      break;
    }
    case Icon::Eye: {
      const float w = s * 0.42f, h = s * 0.24f;
      for (int i = 0; i <= 16; ++i) {  // upper lid
        const float t = static_cast<float>(i) / 16.0f, x = -1.0f + 2.0f * t;
        dl->PathLineTo(ImVec2(c.x + x * w, c.y - (1.0f - x * x) * h));
      }
      for (int i = 15; i >= 1; --i) {  // lower lid
        const float t = static_cast<float>(i) / 16.0f, x = -1.0f + 2.0f * t;
        dl->PathLineTo(ImVec2(c.x + x * w, c.y + (1.0f - x * x) * h));
      }
      dl->PathStroke(col, ImDrawFlags_Closed, th * 0.8f);
      dl->AddCircleFilled(c, s * 0.11f, col, 12);
      break;
    }
    case Icon::Scenes: {
      // Two stacked cards: stored snapshots.
      const float w = s * 0.30f, h = s * 0.22f, o = s * 0.10f;
      dl->AddRect(ImVec2(c.x - w + o, c.y - h - o), ImVec2(c.x + w + o, c.y + h - o), col, 2.0f, 0, th * 0.7f);
      dl->AddRectFilled(ImVec2(c.x - w - o, c.y - h + o), ImVec2(c.x + w - o, c.y + h + o), col, 2.0f);
      break;
    }
    case Icon::Tape: {
      // Two reels (hubs in the accent), the tape running under them.
      const float r = s * 0.19f, dx = s * 0.22f, y = c.y - s * 0.06f;
      for (const float x : {c.x - dx, c.x + dx}) {
        dl->AddCircle(ImVec2(x, y), r, col, 20, th);
        dl->AddCircleFilled(ImVec2(x, y), r * 0.35f, accent, 10);
      }
      dl->AddLine(ImVec2(c.x - dx, y + r), ImVec2(c.x + dx, y + r), col, th);
      dl->AddLine(ImVec2(c.x - dx - r, y), ImVec2(c.x - dx - r * 0.6f, c.y + s * 0.32f), col, th * 0.8f);
      dl->AddLine(ImVec2(c.x + dx + r, y), ImVec2(c.x + dx + r * 0.6f, c.y + s * 0.32f), col, th * 0.8f);
      dl->AddLine(ImVec2(c.x - dx - r * 0.6f, c.y + s * 0.32f), ImVec2(c.x + dx + r * 0.6f, c.y + s * 0.32f), col, th * 0.8f);
      break;
    }
    case Icon::Rewind:
    case Icon::Forward: {
      // Two triangles pointing the way the tape winds.
      const float d = icon == Icon::Forward ? 1.0f : -1.0f, h = s * 0.22f, w = s * 0.2f;
      for (const float off : {-w * 0.5f, w * 0.5f}) {
        const float x = c.x + off * d;
        const ImVec2 a(x - d * w * 0.5f, c.y - h), b(x + d * w * 0.5f, c.y), e(x - d * w * 0.5f, c.y + h);
        if (d > 0) dl->AddTriangleFilled(a, b, e, col);
        else dl->AddTriangleFilled(a, e, b, col);
      }
      break;
    }
    case Icon::Stop: {
      const float h = s * 0.22f;
      dl->AddRectFilled(ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), col, 1.5f);
      break;
    }
    case Icon::Play: {
      const float h = s * 0.26f;
      dl->AddTriangleFilled(ImVec2(c.x - h * 0.75f, c.y - h), ImVec2(c.x + h * 0.95f, c.y), ImVec2(c.x - h * 0.75f, c.y + h), col);
      break;
    }
    case Icon::Record: dl->AddCircleFilled(c, s * 0.24f, col, 20); break;
    case Icon::Pointer: {
      // A mouse arrow, pointing up and left.
      const ImVec2 tip(c.x - s * 0.22f, c.y - s * 0.36f);
      const ImVec2 pts[] = {tip, {tip.x, tip.y + s * 0.62f}, {tip.x + s * 0.15f, tip.y + s * 0.47f},
                            {tip.x + s * 0.27f, tip.y + s * 0.70f}, {tip.x + s * 0.36f, tip.y + s * 0.65f},
                            {tip.x + s * 0.24f, tip.y + s * 0.43f}, {tip.x + s * 0.45f, tip.y + s * 0.43f}};
      dl->AddConcavePolyFilled(pts, 7, col);
      break;
    }
    case Icon::Razor: {
      // A razor blade: a rounded rectangle with the slot in the middle (accent), and an edge line.
      const ImVec2 a(c.x - s * 0.34f, c.y - s * 0.20f), b(c.x + s * 0.34f, c.y + s * 0.20f);
      dl->AddRect(a, b, col, s * 0.06f, 0, th * 0.9f);
      dl->AddRectFilled(ImVec2(c.x - s * 0.18f, c.y - s * 0.04f), ImVec2(c.x + s * 0.18f, c.y + s * 0.04f), accent, s * 0.04f);
      break;
    }
    case Icon::Trash: {
      const float w = s * 0.24f;
      dl->AddLine(ImVec2(c.x - w - s * 0.06f, c.y - s * 0.24f), ImVec2(c.x + w + s * 0.06f, c.y - s * 0.24f), col, th);
      dl->AddRectFilled(ImVec2(c.x - s * 0.08f, c.y - s * 0.34f), ImVec2(c.x + s * 0.08f, c.y - s * 0.24f), col, 1.0f);
      const ImVec2 bin[] = {{c.x - w, c.y - s * 0.16f}, {c.x + w, c.y - s * 0.16f}, {c.x + w * 0.8f, c.y + s * 0.36f}, {c.x - w * 0.8f, c.y + s * 0.36f}};
      dl->AddPolyline(bin, 4, col, ImDrawFlags_Closed, th * 0.9f);
      for (const float x : {-0.08f, 0.08f}) dl->AddLine(ImVec2(c.x + s * x, c.y - s * 0.06f), ImVec2(c.x + s * x, c.y + s * 0.26f), col, th * 0.7f);
      break;
    }
    case Icon::PreRoll: {
      // Playing up to the punch-in: a play arrow, a dotted run-up, the punch-in line (accent).
      const float h = s * 0.17f, x = c.x - s * 0.36f;
      dl->AddTriangleFilled(ImVec2(x, c.y - h), ImVec2(x + h * 1.3f, c.y), ImVec2(x, c.y + h), col);
      for (const float dx : {-0.08f, 0.06f}) dl->AddCircleFilled(ImVec2(c.x + s * dx, c.y), th * 0.55f, col, 8);
      dl->AddLine(ImVec2(c.x + s * 0.24f, c.y - s * 0.30f), ImVec2(c.x + s * 0.24f, c.y + s * 0.30f), accent, th * 1.1f);
      break;
    }
    case Icon::Metronome: {
      // A metronome: a tapering body with a base line, its arm swung right (accent) with a weight.
      const float top = c.y - s * 0.40f, bot = c.y + s * 0.38f;
      dl->PathLineTo(ImVec2(c.x - s * 0.10f, top));
      dl->PathLineTo(ImVec2(c.x + s * 0.10f, top));
      dl->PathLineTo(ImVec2(c.x + s * 0.30f, bot));
      dl->PathLineTo(ImVec2(c.x - s * 0.30f, bot));
      dl->PathStroke(col, ImDrawFlags_Closed, th);
      dl->AddLine(ImVec2(c.x - s * 0.22f, c.y + s * 0.18f), ImVec2(c.x + s * 0.22f, c.y + s * 0.18f), col, th * 0.8f);
      const ImVec2 pivot(c.x, c.y + s * 0.18f), tip(c.x + s * 0.34f, c.y - s * 0.44f);
      dl->AddLine(pivot, tip, accent, th);
      const ImVec2 w(pivot.x + (tip.x - pivot.x) * 0.62f, pivot.y + (tip.y - pivot.y) * 0.62f);
      dl->AddRectFilled(ImVec2(w.x - s * 0.07f, w.y - s * 0.05f), ImVec2(w.x + s * 0.07f, w.y + s * 0.05f), accent);
      break;
    }
    case Icon::Speaker: {
      // A speaker (box and cone) with two sound waves (accent).
      const float l = c.x - s * 0.34f;
      dl->AddRectFilled(ImVec2(l, c.y - s * 0.11f), ImVec2(l + s * 0.14f, c.y + s * 0.11f), col);
      dl->AddTriangleFilled(ImVec2(l + s * 0.12f, c.y - s * 0.11f), ImVec2(l + s * 0.34f, c.y - s * 0.30f),
                            ImVec2(l + s * 0.34f, c.y + s * 0.30f), col);
      dl->AddTriangleFilled(ImVec2(l + s * 0.12f, c.y - s * 0.11f), ImVec2(l + s * 0.34f, c.y + s * 0.30f),
                            ImVec2(l + s * 0.12f, c.y + s * 0.11f), col);
      const ImVec2 o(c.x - s * 0.02f, c.y);
      dl->PathArcTo(o, s * 0.17f, -kPi * 0.28f, kPi * 0.28f, 10);
      dl->PathStroke(accent, ImDrawFlags_None, th * 0.9f);
      dl->PathArcTo(o, s * 0.32f, -kPi * 0.30f, kPi * 0.30f, 14);
      dl->PathStroke(accent, ImDrawFlags_None, th * 0.9f);
      break;
    }
    case Icon::Lane: {
      // A controller's line over a lane's floor: steps up and down, a point on it (accent).
      const float l = c.x - s * 0.40f, r = c.x + s * 0.40f, base = c.y + s * 0.30f;
      dl->AddLine(ImVec2(l, base), ImVec2(r, base), col, th * 0.8f);
      const std::array<ImVec2, 8> pts{ImVec2(l, c.y + s * 0.12f), ImVec2(l + s * 0.22f, c.y + s * 0.12f),
                                      ImVec2(l + s * 0.22f, c.y - s * 0.22f), ImVec2(l + s * 0.48f, c.y - s * 0.22f),
                                      ImVec2(l + s * 0.48f, c.y - s * 0.02f), ImVec2(l + s * 0.64f, c.y - s * 0.02f),
                                      ImVec2(l + s * 0.64f, c.y - s * 0.34f), ImVec2(r, c.y - s * 0.34f)};
      for (const auto& p : pts) dl->PathLineTo(p);
      dl->PathStroke(col, ImDrawFlags_None, th);
      dl->AddCircleFilled(pts[3], s * 0.08f, accent, 8);
      break;
    }
    case Icon::Calibrate: {
      // Three meter bars of different heights and the target line across them (accent).
      const float base = c.y + s * 0.36f, w = s * 0.16f;
      const std::array<float, 3> h{0.42f, 0.66f, 0.52f};
      for (int i = 0; i < 3; ++i) {
        const float x = c.x + (static_cast<float>(i) - 1.0f) * s * 0.26f - w * 0.5f;
        dl->AddRectFilled(ImVec2(x, base - s * h[static_cast<std::size_t>(i)]), ImVec2(x + w, base), col, 1.0f);
      }
      const float t = base - s * 0.50f;
      dl->AddLine(ImVec2(c.x - s * 0.44f, t), ImVec2(c.x + s * 0.44f, t), accent, th * 1.1f);
      break;
    }
    case Icon::Overdub: {
      // Two takes as strips, the newer (accent) laid over the older and offset: layered, not replaced.
      const float w = s * 0.30f, h = s * 0.10f;
      dl->AddRectFilled(ImVec2(c.x - w - s * 0.06f, c.y + s * 0.02f), ImVec2(c.x + w - s * 0.06f, c.y + s * 0.02f + 2 * h), col, 1.5f);
      dl->AddRectFilled(ImVec2(c.x - w + s * 0.08f, c.y - s * 0.22f), ImVec2(c.x + w + s * 0.08f, c.y - s * 0.22f + 2 * h), accent, 1.5f);
      break;
    }
    case Icon::Piano: {
      // A grand piano from above: the keyboard across the front (black keys in accent), the
      // straight left side, the curved bentside narrowing to the tail.
      const float l = c.x - s * 0.36f, r = c.x + s * 0.36f, front = c.y + s * 0.40f, keys = c.y + s * 0.22f;
      const float tail = c.y - s * 0.44f;
      dl->PathLineTo(ImVec2(l, front));
      dl->PathLineTo(ImVec2(l, tail + s * 0.08f));
      dl->PathBezierCubicCurveTo(ImVec2(l, tail - s * 0.02f), ImVec2(c.x - s * 0.06f, tail - s * 0.02f), ImVec2(c.x - s * 0.02f, tail + s * 0.10f), 8);
      dl->PathBezierCubicCurveTo(ImVec2(c.x + s * 0.04f, keys - s * 0.22f), ImVec2(r, keys - s * 0.18f), ImVec2(r, keys), 10);
      dl->PathLineTo(ImVec2(r, front));
      dl->PathStroke(col, ImDrawFlags_Closed, th * 0.9f);
      dl->AddLine(ImVec2(l, keys), ImVec2(r, keys), col, th * 0.8f);
      for (int i = 1; i <= 4; ++i) {
        const float x = l + (r - l) * static_cast<float>(i) / 5.0f;
        dl->AddLine(ImVec2(x, keys), ImVec2(x, keys + (front - keys) * 0.6f), accent, th * 0.8f);
      }
      break;
    }
    case Icon::Organ: {
      // Two manuals, one above the other (the upper set back), drawbars over them (accent).
      auto manual = [&](float y, float half, float h) {
        const ImVec2 a(c.x - half, y), b(c.x + half, y + h);
        dl->AddRect(a, b, col, 1.5f, 0, th * 0.75f);
        const float kw = (b.x - a.x) / 6.0f;
        for (int i = 1; i < 6; ++i)
          if (i != 3) dl->AddRectFilled(ImVec2(a.x + kw * static_cast<float>(i) - kw * 0.22f, a.y), ImVec2(a.x + kw * static_cast<float>(i) + kw * 0.22f, a.y + h * 0.6f), col);
      };
      manual(c.y - s * 0.10f, s * 0.36f, s * 0.20f);
      manual(c.y + s * 0.18f, s * 0.44f, s * 0.22f);
      for (int i = 0; i < 4; ++i) {
        const float x = c.x + (static_cast<float>(i) - 1.5f) * s * 0.14f;
        dl->AddLine(ImVec2(x, c.y - s * 0.40f), ImVec2(x, c.y - s * (i % 2 ? 0.20f : 0.26f)), accent, th * 0.9f);
      }
      break;
    }
    case Icon::Synth: {
      // A panel with a sawtooth wave (accent) and three knobs.
      const ImVec2 a(c.x - s * 0.42f, c.y - s * 0.32f), b(c.x + s * 0.42f, c.y + s * 0.32f);
      dl->AddRect(a, b, col, s * 0.06f, 0, th * 0.8f);
      const float y0 = c.y + s * 0.04f, y1 = c.y - s * 0.18f;
      dl->PathLineTo(ImVec2(a.x + s * 0.10f, y0));
      dl->PathLineTo(ImVec2(c.x - s * 0.06f, y1));
      dl->PathLineTo(ImVec2(c.x - s * 0.06f, y0));
      dl->PathLineTo(ImVec2(b.x - s * 0.10f, y1));
      dl->PathLineTo(ImVec2(b.x - s * 0.10f, y0));
      dl->PathStroke(accent, ImDrawFlags_None, th * 0.8f);
      for (int i = -1; i <= 1; ++i) dl->AddCircleFilled(ImVec2(c.x + static_cast<float>(i) * s * 0.22f, c.y + s * 0.19f), s * 0.05f, col, 10);
      break;
    }
    case Icon::Guitar:
    case Icon::Bass: {
      // A guitar on a slant: the body (filled for a guitar, an outline for a bass), the neck to
      // the head (a bass's longer), its strings' hole (accent).
      const bool bass = icon == Icon::Bass;
      const ImVec2 lower(c.x - s * 0.18f, c.y + s * 0.18f), upper(c.x - s * 0.04f, c.y + s * 0.04f);
      const float rl = s * (bass ? 0.19f : 0.21f), ru = s * (bass ? 0.13f : 0.15f);
      const float n = bass ? 0.40f : 0.32f;
      dl->AddLine(upper, ImVec2(c.x + s * n, c.y - s * n), col, th * 1.1f);
      dl->AddRectFilled(ImVec2(c.x + s * n - s * 0.05f, c.y - s * n - s * 0.05f), ImVec2(c.x + s * n + s * 0.07f, c.y - s * n + s * 0.07f), col, 1.5f);
      if (bass) {
        dl->AddCircle(lower, rl, col, 20, th * 0.9f);
        dl->AddCircle(upper, ru, col, 16, th * 0.9f);
      } else {
        dl->AddCircleFilled(lower, rl, col, 20);
        dl->AddCircleFilled(upper, ru, col, 16);
      }
      dl->AddCircleFilled(ImVec2((lower.x + upper.x) * 0.5f, (lower.y + upper.y) * 0.5f), s * 0.05f, accent, 10);
      break;
    }
    case Icon::Drums: {
      // A snare drum: the head (an ellipse), the shell with its lugs (accent), the bottom rim.
      const float rx = s * 0.40f, ry = s * 0.12f, top = c.y - s * 0.16f, bottom = c.y + s * 0.20f;
      dl->AddEllipse(ImVec2(c.x, top), ImVec2(rx, ry), col, 0.0f, 24, th * 0.9f);
      dl->AddLine(ImVec2(c.x - rx, top), ImVec2(c.x - rx, bottom), col, th * 0.9f);
      dl->AddLine(ImVec2(c.x + rx, top), ImVec2(c.x + rx, bottom), col, th * 0.9f);
      dl->PathEllipticalArcTo(ImVec2(c.x, bottom), ImVec2(rx, ry), 0.0f, 0.0f, kPi, 16);
      dl->PathStroke(col, ImDrawFlags_None, th * 0.9f);
      for (int i = -1; i <= 1; ++i) {
        const float x = c.x + static_cast<float>(i) * rx * 0.62f;
        const float dy = ry * std::sqrt(1.0f - (x - c.x) * (x - c.x) / (rx * rx));
        dl->AddLine(ImVec2(x, top + dy + s * 0.03f), ImVec2(x, bottom + dy - s * 0.03f), accent, th * 0.9f);
      }
      break;
    }
    case Icon::Mic: {
      // A microphone: the capsule (accent grille), its holder, the stand and its foot.
      const float w = s * 0.13f;
      dl->AddRectFilled(ImVec2(c.x - w, c.y - s * 0.42f), ImVec2(c.x + w, c.y + s * 0.02f), accent, w);
      dl->PathArcTo(ImVec2(c.x, c.y - s * 0.06f), s * 0.22f, 0.0f, kPi, 14);
      dl->PathStroke(col, ImDrawFlags_None, th * 0.9f);
      dl->AddLine(ImVec2(c.x, c.y + s * 0.16f), ImVec2(c.x, c.y + s * 0.36f), col, th);
      dl->AddLine(ImVec2(c.x - s * 0.18f, c.y + s * 0.38f), ImVec2(c.x + s * 0.18f, c.y + s * 0.38f), col, th);
      break;
    }
    case Icon::Strings: {
      // A violin: the body's two halves, the neck up to the scroll, the bow across (accent).
      dl->AddEllipse(ImVec2(c.x - s * 0.06f, c.y + s * 0.20f), ImVec2(s * 0.17f, s * 0.15f), col, 0.0f, 18, th * 0.9f);
      dl->AddEllipse(ImVec2(c.x - s * 0.06f, c.y - s * 0.04f), ImVec2(s * 0.13f, s * 0.11f), col, 0.0f, 16, th * 0.9f);
      dl->AddLine(ImVec2(c.x - s * 0.06f, c.y - s * 0.15f), ImVec2(c.x - s * 0.06f, c.y - s * 0.40f), col, th);
      dl->AddCircleFilled(ImVec2(c.x - s * 0.06f, c.y - s * 0.42f), s * 0.05f, col, 8);
      dl->AddLine(ImVec2(c.x - s * 0.34f, c.y + s * 0.02f), ImVec2(c.x + s * 0.40f, c.y - s * 0.30f), accent, th * 0.8f);
      break;
    }
    case Icon::Brass: {
      // A trumpet: the mouthpiece, the tube to the bell (open to the right), three valves (accent).
      const float y = c.y + s * 0.06f, l = c.x - s * 0.42f, bell = c.x + s * 0.14f, r = c.x + s * 0.42f;
      dl->AddLine(ImVec2(l, y), ImVec2(bell, y), col, th);
      dl->AddLine(ImVec2(bell, y - th * 0.5f), ImVec2(r, y - s * 0.22f), col, th * 0.9f);
      dl->AddLine(ImVec2(bell, y + th * 0.5f), ImVec2(r, y + s * 0.22f), col, th * 0.9f);
      dl->AddLine(ImVec2(r, y - s * 0.22f), ImVec2(r, y + s * 0.22f), col, th * 0.9f);
      dl->AddLine(ImVec2(l, y - s * 0.08f), ImVec2(l, y + s * 0.08f), col, th);
      for (int i = 0; i < 3; ++i) {
        const float x = c.x - s * 0.24f + static_cast<float>(i) * s * 0.13f;
        dl->AddLine(ImVec2(x, y - s * 0.26f), ImVec2(x, y), accent, th * 0.9f);
      }
      break;
    }
    case Icon::SynthModule: {
      // A 19" rack unit: the front panel, its ears with two screw holes each, a display
      // (accent) and a row of knobs.
      const float w = s * 0.48f, h = s * 0.26f;
      const ImVec2 a(c.x - w, c.y - h), b(c.x + w, c.y + h);
      dl->AddRect(a, b, col, s * 0.03f, 0, th * 0.85f);
      const float ear = s * 0.11f;
      dl->AddLine(ImVec2(a.x + ear, a.y), ImVec2(a.x + ear, b.y), col, th * 0.6f);
      dl->AddLine(ImVec2(b.x - ear, a.y), ImVec2(b.x - ear, b.y), col, th * 0.6f);
      for (const float x : {a.x + ear * 0.5f, b.x - ear * 0.5f})
        for (const float y : {c.y - h * 0.5f, c.y + h * 0.5f}) dl->AddCircleFilled(ImVec2(x, y), s * 0.03f, col, 6);
      dl->AddRectFilled(ImVec2(a.x + ear + s * 0.05f, c.y - h * 0.45f), ImVec2(a.x + ear + s * 0.28f, c.y + h * 0.10f), accent, 1.0f);
      for (int i = 0; i < 3; ++i)
        dl->AddCircleFilled(ImVec2(c.x + s * 0.06f + static_cast<float>(i) * s * 0.10f, c.y - h * 0.15f), s * 0.04f, col, 10);
      dl->AddLine(ImVec2(a.x + ear + s * 0.05f, c.y + h * 0.50f), ImVec2(b.x - ear - s * 0.05f, c.y + h * 0.50f), col, th * 0.6f);
      break;
    }
    case Icon::Sparkle: {
      // Effects and the rest: a four-pointed star, a small one beside it (accent).
      auto star = [&](ImVec2 p, float r, ImU32 ink) {
        const float k = r * 0.28f;
        dl->PathLineTo(ImVec2(p.x, p.y - r));
        dl->PathLineTo(ImVec2(p.x + k, p.y - k));
        dl->PathLineTo(ImVec2(p.x + r, p.y));
        dl->PathLineTo(ImVec2(p.x + k, p.y + k));
        dl->PathLineTo(ImVec2(p.x, p.y + r));
        dl->PathLineTo(ImVec2(p.x - k, p.y + k));
        dl->PathLineTo(ImVec2(p.x - r, p.y));
        dl->PathLineTo(ImVec2(p.x - k, p.y - k));
        dl->PathFillConvex(ink);
      };
      star(ImVec2(c.x - s * 0.06f, c.y + s * 0.06f), s * 0.34f, col);
      star(ImVec2(c.x + s * 0.28f, c.y - s * 0.28f), s * 0.14f, accent);
      break;
    }
    case Icon::Combine: {
      // Pieces of two takes (at different heights) dropped into one strip: the comp (accent).
      const float h = s * 0.10f;
      dl->AddRectFilled(ImVec2(c.x - s * 0.36f, c.y - s * 0.34f), ImVec2(c.x - s * 0.04f, c.y - s * 0.34f + 2 * h), col, 1.5f);
      dl->AddRectFilled(ImVec2(c.x + s * 0.04f, c.y - s * 0.14f), ImVec2(c.x + s * 0.36f, c.y - s * 0.14f + 2 * h), col, 1.5f);
      dl->AddRectFilled(ImVec2(c.x - s * 0.36f, c.y + s * 0.16f), ImVec2(c.x + s * 0.36f, c.y + s * 0.16f + 2 * h), accent, 1.5f);
      break;
    }
    case Icon::Bars: {
      // A ruler: a long base, tall bar lines (accent) and short beat ticks between.
      const float l = c.x - s * 0.38f, r = c.x + s * 0.38f, base = c.y + s * 0.22f;
      dl->AddLine(ImVec2(l, base), ImVec2(r, base), col, th);
      for (int i = 0; i <= 8; ++i) {
        const float x = l + (r - l) * static_cast<float>(i) / 8.0f;
        const bool bar = i % 4 == 0;
        dl->AddLine(ImVec2(x, base - (bar ? s * 0.50f : s * 0.18f)), ImVec2(x, base), bar ? accent : col, bar ? th : th * 0.8f);
      }
      break;
    }
    case Icon::Armed: {
      // Back in time: a circling arrow (turning back) around a record dot (accent).
      const float r = s * 0.31f;
      dl->PathArcTo(c, r, kPi * 1.65f, kPi * 3.3f, 24);
      dl->PathStroke(col, ImDrawFlags_None, th * 0.9f);
      // The arrowhead at the arc's start, pointing backwards (anticlockwise).
      const float a = kPi * 1.65f;
      const ImVec2 n(std::cos(a), std::sin(a)), dir(std::sin(a), -std::cos(a));
      const ImVec2 head(c.x + r * n.x, c.y + r * n.y);
      const float l = s * 0.16f, w = s * 0.12f;
      dl->AddTriangleFilled(ImVec2(head.x + dir.x * l, head.y + dir.y * l), ImVec2(head.x + n.x * w, head.y + n.y * w),
                            ImVec2(head.x - n.x * w, head.y - n.y * w), col);
      dl->AddCircleFilled(c, s * 0.12f, accent, 16);
      break;
    }
    case Icon::Loop: {
      // Going round: a rounded loop with an arrow on its top run (going right) and on its
      // bottom run (going left, accent), and a gap before each arrowhead.
      const float w = s * 0.32f, h = s * 0.20f, r = h;
      const float g = s * 0.10f;  // the gap
      dl->PathLineTo(ImVec2(c.x + w - r, c.y - h));
      dl->PathArcTo(ImVec2(c.x + w - r, c.y), r, -kPi * 0.5f, kPi * 0.5f, 10);
      dl->PathLineTo(ImVec2(c.x - g, c.y + h));
      dl->PathStroke(col, ImDrawFlags_None, th);
      dl->PathLineTo(ImVec2(c.x - w + r, c.y + h));
      dl->PathArcTo(ImVec2(c.x - w + r, c.y), r, kPi * 0.5f, kPi * 1.5f, 10);
      dl->PathLineTo(ImVec2(c.x + g, c.y - h));
      dl->PathStroke(accent, ImDrawFlags_None, th);
      const float a = s * 0.15f;
      dl->AddTriangleFilled(ImVec2(c.x + g + a, c.y - h), ImVec2(c.x + g - a * 0.2f, c.y - h - a * 0.8f), ImVec2(c.x + g - a * 0.2f, c.y - h + a * 0.8f), accent);
      dl->AddTriangleFilled(ImVec2(c.x - g - a, c.y + h), ImVec2(c.x - g + a * 0.2f, c.y + h - a * 0.8f), ImVec2(c.x - g + a * 0.2f, c.y + h + a * 0.8f), col);
      break;
    }
    case Icon::Undo:
    case Icon::Redo: {
      // A curved arrow, turning back (undo: to the left).
      const float d = icon == Icon::Redo ? -1.0f : 1.0f;
      const float r = s * 0.24f;
      const ImVec2 cc(c.x + d * s * 0.04f, c.y + s * 0.04f);
      if (d > 0) dl->PathArcTo(cc, r, kPi * 1.0f, kPi * 2.4f, 18);
      else dl->PathArcTo(cc, r, kPi * 0.6f, kPi * 2.0f, 18);
      dl->PathStroke(col, ImDrawFlags_None, th);
      const ImVec2 head(cc.x - d * r, cc.y);
      dl->AddTriangleFilled(ImVec2(head.x - s * 0.13f, head.y - s * 0.02f), ImVec2(head.x + s * 0.13f, head.y - s * 0.02f),
                            ImVec2(head.x, head.y + s * 0.16f), accent);
      break;
    }
    case Icon::Prev:
    case Icon::Next: {
      const float d = icon == Icon::Next ? 1.0f : -1.0f, h = s * 0.26f;
      const ImVec2 pts[] = {{c.x - d * h * 0.8f, c.y - h}, {c.x + d * h * 0.9f, c.y}, {c.x - d * h * 0.8f, c.y + h}};
      if (d > 0) dl->AddTriangleFilled(pts[0], pts[1], pts[2], col);
      else dl->AddTriangleFilled(pts[0], pts[2], pts[1], col);
      break;
    }
    case Icon::Controller: {
      // A small console: outline, a row of knobs, three fader slots with caps.
      const ImVec2 a(c.x - s * 0.42f, c.y - s * 0.32f), b(c.x + s * 0.42f, c.y + s * 0.32f);
      dl->AddRect(a, b, col, 2.5f, 0, th * 0.7f);
      for (int i = 0; i < 3; ++i) {
        const float x = c.x + (static_cast<float>(i) - 1.0f) * s * 0.24f;
        dl->AddCircleFilled(ImVec2(x, a.y + s * 0.14f), s * 0.05f, col, 8);
        dl->AddLine(ImVec2(x, a.y + s * 0.26f), ImVec2(x, b.y - s * 0.06f), col, th * 0.5f);
        const float y = c.y + s * (i == 1 ? 0.02f : 0.12f);
        dl->AddRectFilled(ImVec2(x - s * 0.07f, y - s * 0.04f), ImVec2(x + s * 0.07f, y + s * 0.04f), col, 1.0f);
      }
      break;
    }
    case Icon::Interface: {
      // A rack unit: outline, a row of four jacks, a level LED strip on the left.
      const ImVec2 a(c.x - s * 0.44f, c.y - s * 0.22f), b(c.x + s * 0.44f, c.y + s * 0.22f);
      dl->AddRect(a, b, col, 2.5f, 0, th * 0.7f);
      dl->AddLine(ImVec2(a.x + s * 0.14f, c.y - s * 0.08f), ImVec2(a.x + s * 0.14f, c.y + s * 0.08f), col, th * 0.7f);
      for (int i = 0; i < 4; ++i) {
        const float x = c.x - s * 0.12f + static_cast<float>(i) * s * 0.15f;
        dl->AddCircle(ImVec2(x, c.y), s * 0.055f, col, 10, th * 0.5f);
      }
      break;
    }
    case Icon::More: {
      for (float i : {-1.0f, 0.0f, 1.0f}) dl->AddCircleFilled(ImVec2(c.x + i * s * 0.22f, c.y), s * 0.07f, col, 10);
      break;
    }
    case Icon::Tools: {
      // A wrench: an open ring at the top right, the handle down to the bottom left.
      const ImVec2 head(c.x + s * 0.14f, c.y - s * 0.14f);
      const float r = s * 0.17f;
      dl->PathArcTo(head, r, kPi * 0.05f, kPi * 1.45f, 16);  // open towards the top right
      dl->PathStroke(col, 0, th);
      const float d = r * 0.70710678f;
      dl->AddLine(ImVec2(head.x - d, head.y + d), ImVec2(c.x - s * 0.30f, c.y + s * 0.30f), col, th * 1.2f);
      break;
    }
    case Icon::Backup:
    case Icon::Restore:
    case Icon::Export: {
      // A box with an arrow through its top: down into it (a backup keeps the data), up out
      // of it (a restore sends it back). The top edges run in from the corners to the arrow.
      const float x0 = c.x - s * 0.42f, x1 = c.x + s * 0.42f, y0 = c.y - s * 0.02f, y1 = c.y + s * 0.40f;
      const float shaft = th * 1.2f, gap = shaft * 0.5f + th * 0.6f;
      dl->PathLineTo(ImVec2(c.x - gap, y0));
      dl->PathLineTo(ImVec2(x0, y0));
      dl->PathLineTo(ImVec2(x0, y1));
      dl->PathLineTo(ImVec2(x1, y1));
      dl->PathLineTo(ImVec2(x1, y0));
      dl->PathLineTo(ImVec2(c.x + gap, y0));
      dl->PathStroke(col, ImDrawFlags_None, th);
      // A solid, pointed head on a straight shaft.
      const bool down = icon == Icon::Backup;  // Export: out, as Restore
      const float head = s * 0.22f, half = s * 0.20f;
      const float tip = down ? c.y + s * 0.24f : c.y - s * 0.46f;
      const float base = down ? tip - head : tip + head;
      const float tail = down ? c.y - s * 0.46f : c.y + s * 0.24f;
      dl->AddLine(ImVec2(c.x, tail), ImVec2(c.x, base), accent, shaft);
      dl->AddTriangleFilled(ImVec2(c.x, tip), ImVec2(c.x - half, base), ImVec2(c.x + half, base), accent);
      break;
    }
    case Icon::Names: {
      // A list: a dot and a line per row.
      for (int i = 0; i < 4; ++i) {
        const float y = c.y - s * 0.30f + static_cast<float>(i) * s * 0.20f;
        dl->AddCircleFilled(ImVec2(c.x - s * 0.32f, y), s * 0.065f, accent, 8);
        dl->AddLine(ImVec2(c.x - s * 0.18f, y), ImVec2(c.x + s * (i == 3 ? 0.14f : 0.38f), y), col, th);
      }
      break;
    }
    case Icon::Firmware: {
      // A chip: a square with pins on each side, a dot for pin 1.
      const float r = s * 0.24f;
      dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, 2.0f, 0, th);
      for (int i = -1; i <= 1; ++i) {
        const float o = static_cast<float>(i) * s * 0.13f;
        dl->AddLine(ImVec2(c.x + o, c.y - r), ImVec2(c.x + o, c.y - r - s * 0.12f), col, th * 0.8f);
        dl->AddLine(ImVec2(c.x + o, c.y + r), ImVec2(c.x + o, c.y + r + s * 0.12f), col, th * 0.8f);
        dl->AddLine(ImVec2(c.x - r, c.y + o), ImVec2(c.x - r - s * 0.12f, c.y + o), col, th * 0.8f);
        dl->AddLine(ImVec2(c.x + r, c.y + o), ImVec2(c.x + r + s * 0.12f, c.y + o), col, th * 0.8f);
      }
      dl->AddCircleFilled(ImVec2(c.x - r * 0.45f, c.y - r * 0.45f), s * 0.07f, accent, 8);
      break;
    }
    case Icon::File: {
      // A page with a folded corner.
      const float w = s * 0.30f, h = s * 0.40f, f = s * 0.16f;
      dl->PathLineTo(ImVec2(c.x - w, c.y - h));
      dl->PathLineTo(ImVec2(c.x + w - f, c.y - h));
      dl->PathLineTo(ImVec2(c.x + w, c.y - h + f));
      dl->PathLineTo(ImVec2(c.x + w, c.y + h));
      dl->PathLineTo(ImVec2(c.x - w, c.y + h));
      dl->PathStroke(col, ImDrawFlags_Closed, th);
      const ImVec2 fold[] = {{c.x + w - f, c.y - h}, {c.x + w, c.y - h + f}, {c.x + w - f, c.y - h + f}};
      dl->AddConvexPolyFilled(fold, 3, accent);
      break;
    }
    case Icon::Back: {
      const float d = s * 0.26f;
      // One joined stroke, so the point is sharp.
      dl->PathLineTo(ImVec2(c.x + d * 0.4f, c.y - d));
      dl->PathLineTo(ImVec2(c.x - d * 0.6f, c.y));
      dl->PathLineTo(ImVec2(c.x + d * 0.4f, c.y + d));
      dl->PathStroke(col, ImDrawFlags_None, th * 1.2f);
      break;
    }
    case Icon::Rack: {
      // Three units stacked, each with a knob (a rack of instruments).
      const float w = s * 0.40f, h = s * 0.19f, gap = s * 0.07f;
      for (int i = -1; i <= 1; ++i) {
        const float y = c.y + static_cast<float>(i) * (h + gap);
        dl->AddRect(ImVec2(c.x - w, y - h * 0.5f), ImVec2(c.x + w, y + h * 0.5f), col, s * 0.05f, 0, th * 0.8f);
        dl->AddCircleFilled(ImVec2(c.x + w - h * 0.55f, y), h * 0.20f, accent, 10);
      }
      break;
    }
    case Icon::Out: {
      // An arrow into a module (a box with a jack).
      const float bx = c.x + s * 0.05f, bw = s * 0.34f, bh = s * 0.32f;
      dl->AddRect(ImVec2(bx, c.y - bh), ImVec2(bx + bw, c.y + bh), col, s * 0.06f, 0, th * 0.9f);
      dl->AddCircleFilled(ImVec2(bx + bw * 0.5f, c.y + bh * 0.45f), s * 0.06f, col, 8);
      const float x0 = c.x - s * 0.42f, tip = bx - s * 0.04f;
      dl->AddLine(ImVec2(x0, c.y), ImVec2(tip - s * 0.06f, c.y), accent, th);
      dl->AddTriangleFilled(ImVec2(tip, c.y), ImVec2(tip - s * 0.16f, c.y - s * 0.13f), ImVec2(tip - s * 0.16f, c.y + s * 0.13f), accent);
      break;
    }
    case Icon::Wave: {
      // A sine, one and a half periods; its crest in the accent.
      constexpr int kN = 24;
      for (int i = 0; i <= kN; ++i) {
        const float u = static_cast<float>(i) / kN;
        dl->PathLineTo(ImVec2(c.x - s * 0.42f + u * s * 0.84f, c.y - std::sin(u * 3.0f * kPi) * s * 0.26f));
      }
      dl->PathStroke(col, ImDrawFlags_None, th);
      dl->AddCircleFilled(ImVec2(c.x - s * 0.42f + s * 0.84f / 6.0f, c.y - s * 0.26f), s * 0.07f, accent, 8);
      break;
    }
    case Icon::Curve: {
      // A soft velocity curve in a frame: played in, sent out.
      const float l = c.x - s * 0.36f, b = c.y + s * 0.36f, r = c.x + s * 0.36f, t = c.y - s * 0.36f;
      dl->AddLine(ImVec2(l, t), ImVec2(l, b), col, th * 0.8f);
      dl->AddLine(ImVec2(l, b), ImVec2(r, b), col, th * 0.8f);
      dl->PathLineTo(ImVec2(l, b));
      dl->PathBezierCubicCurveTo(ImVec2(l + s * 0.05f, t + s * 0.15f), ImVec2(c.x, t), ImVec2(r, t), 16);
      dl->PathStroke(accent, ImDrawFlags_None, th);
      break;
    }
    case Icon::Filter: {
      // A funnel: what passes.
      const ImVec2 pts[] = {{c.x - s * 0.40f, c.y - s * 0.32f}, {c.x + s * 0.40f, c.y - s * 0.32f}, {c.x + s * 0.08f, c.y + s * 0.02f},
                            {c.x + s * 0.08f, c.y + s * 0.30f}, {c.x - s * 0.08f, c.y + s * 0.38f}, {c.x - s * 0.08f, c.y + s * 0.02f}};
      for (const auto& p : pts) dl->PathLineTo(p);
      dl->PathStroke(col, ImDrawFlags_Closed, th * 0.9f);
      dl->AddCircleFilled(ImVec2(c.x, c.y - s * 0.16f), s * 0.07f, accent, 8);
      break;
    }
    case Icon::OpenWindow: {
      // A window (title bar line), and an arrow out of its top-right corner.
      const float l = c.x - s * 0.38f, t = c.y - s * 0.30f, r = c.x + s * 0.22f, b = c.y + s * 0.36f;
      dl->PathLineTo(ImVec2(c.x - s * 0.02f, t));
      dl->PathLineTo(ImVec2(l, t));
      dl->PathLineTo(ImVec2(l, b));
      dl->PathLineTo(ImVec2(r, b));
      dl->PathLineTo(ImVec2(r, c.y + s * 0.04f));
      dl->PathStroke(col, ImDrawFlags_None, th);
      dl->AddLine(ImVec2(l, t + s * 0.16f), ImVec2(c.x - s * 0.02f, t + s * 0.16f), col, th * 0.8f);
      const ImVec2 tip(c.x + s * 0.40f, c.y - s * 0.40f);
      dl->AddLine(ImVec2(c.x - s * 0.02f, c.y - s * 0.02f), tip, accent, th);
      dl->PathLineTo(ImVec2(tip.x - s * 0.20f, tip.y));
      dl->PathLineTo(tip);
      dl->PathLineTo(ImVec2(tip.x, tip.y + s * 0.20f));
      dl->PathStroke(accent, ImDrawFlags_None, th);
      break;
    }
    case Icon::Help: {
      dl->AddCircle(c, s * 0.38f, col, 24, th * 0.8f);
      const char* q = "?";
      const ImVec2 ts = ImGui::CalcTextSize(q);
      dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), col, q);
      break;
    }
  }
}

bool dropButton(const char* id, const std::string& label, float width, const DropStyle& st) {
  const ImVec2 size(width, ImGui::GetFrameHeight());
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, size);
  const bool hot = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 q(p.x + size.x, p.y + size.y);
  dl->AddRectFilled(p, q, held ? theme::kControlActive : hot ? theme::kControlHover : theme::kControl, theme::kRadiusFrame);
  const float cy = p.y + size.y * 0.5f, pad = ImGui::GetStyle().FramePadding.x;
  float x = p.x + pad;
  if (st.icon) {
    const float is = size.y * 0.78f;
    drawIcon(dl, *st.icon, ImVec2(x + is * 0.5f, cy), is, theme::kBrandElectric, theme::kBrandSpark);
    x += is + 6.0f;
  }
  if (st.dot) {
    dl->AddCircleFilled(ImVec2(x + 4.0f, cy), 3.5f, st.dot);
    x += 13.0f;
  }
  if (st.swatch) {
    dl->AddRectFilled(ImVec2(x, cy - 6.0f), ImVec2(x + 4.0f, cy + 6.0f), st.swatch, 2.0f);
    x += 11.0f;
  }
  // Chevron at the right.
  const float s = size.y * 0.13f, cx = q.x - pad - s;
  dl->AddTriangleFilled(ImVec2(cx - s, cy - s * 0.5f), ImVec2(cx + s, cy - s * 0.5f), ImVec2(cx, cy + s * 0.6f), theme::kTextMuted);
  const float room = cx - s - 6.0f - x;
  const std::string text = fitText(label, room);
  dl->AddText(ImVec2(x, cy - ImGui::GetTextLineHeight() * 0.5f), theme::kText, text.c_str());
  if (st.markBar) dl->AddRectFilled(ImVec2(p.x + 3, q.y - 2.5f), ImVec2(q.x - 3, q.y), st.markBar, 1.0f);
  return clicked;
}

bool dropItem(const char* id, const std::string& label, const std::string& caption, bool current, ImU32 dot, ImU32 swatch,
              ImU32 markBar) {
  const float h = ImGui::GetFrameHeight();
  // Wide enough for the label, a gap and the caption (a popup sizes itself to its widest item).
  const float need = 4.0f + (dot || swatch ? 14.0f : 0.0f) + ImGui::CalcTextSize(label.c_str()).x +
                     (caption.empty() ? 0.0f : 24.0f + ImGui::CalcTextSize(caption.c_str()).x) + 4.0f;
  const float w = std::max({ImGui::GetContentRegionAvail().x, 220.0f, need});
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool chosen = ImGui::Selectable(id, current, ImGuiSelectableFlags_None, ImVec2(w, h));
  auto* dl = ImGui::GetWindowDrawList();
  const float cy = p.y + h * 0.5f;
  float x = p.x + 4.0f;
  if (current) dl->AddRectFilled(ImVec2(p.x - 4.0f, p.y + 3), ImVec2(p.x - 1.0f, p.y + h - 3), theme::kBrandElectric, 1.5f);
  if (dot) dl->AddCircleFilled(ImVec2(x + 4.0f, cy), 3.5f, dot);
  if (swatch) dl->AddRectFilled(ImVec2(x + 2.0f, cy - 6.0f), ImVec2(x + 6.0f, cy + 6.0f), swatch, 2.0f);
  if (dot || swatch) x += 14.0f;
  dl->AddText(ImVec2(x, cy - ImGui::GetTextLineHeight() * 0.5f), current ? theme::kText : ImGui::GetColorU32(ImGuiCol_Text),
              label.c_str());
  if (!caption.empty()) {
    const float cw = ImGui::CalcTextSize(caption.c_str()).x;
    dl->AddText(ImVec2(p.x + w - cw - 4.0f, cy - ImGui::GetTextLineHeight() * 0.5f), theme::kTextMuted, caption.c_str());
  }
  if (markBar) dl->AddRectFilled(ImVec2(x, p.y + h - 3), ImVec2(x + ImGui::CalcTextSize(label.c_str()).x, p.y + h - 1.5f), markBar, 1.0f);
  return chosen;
}

bool iconTile(const char* id, Icon icon, const char* title, bool selected, float size) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
  const bool hot = ImGui::IsItemHovered();
  auto* dl = ImGui::GetWindowDrawList();
  const ImU32 bg = selected ? theme::kControlOn : hot ? theme::kSurfaceCardHover : theme::kSurfaceCard;
  const ImU32 fg = selected ? theme::kTextOnLit : theme::kText;
  dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), bg, 8.0f);
  dl->AddRect(p, ImVec2(p.x + size, p.y + size), hot ? theme::kBrandElectric : theme::kBorder, 8.0f, 0, hot ? 1.5f : 1.0f);
  const float iconSize = size * 0.42f;
  // The logo's colours: the shape in brand-electric, its moving part in brand-spark.
  if (selected) drawIcon(dl, icon, ImVec2(p.x + size * 0.5f, p.y + size * 0.40f), iconSize, fg);
  else drawIcon(dl, icon, ImVec2(p.x + size * 0.5f, p.y + size * 0.40f), iconSize, theme::kBrandElectric, theme::kBrandSpark);
  const ImVec2 ts = ImGui::CalcTextSize(title);
  dl->AddText(ImVec2(p.x + (size - ts.x) * 0.5f, p.y + size * 0.74f), fg, title);
  return clicked;
}

float iconSegmentWidth() { return std::round(ImGui::GetFrameHeight() * 1.45f); }

bool iconSegment(const char* id, Icon icon, bool on, ImU32 onColor, Seg pos) {
  const ImVec2 size(iconSegmentWidth(), ImGui::GetFrameHeight());
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, size);
  auto* dl = ImGui::GetWindowDrawList();
  ImU32 bg = frameColor(on, onColor);
  if (ImGui::IsItemHovered()) bg = on ? setAlpha(bg, 0xE0) : ImGui::GetColorU32(ImGuiCol_ButtonHovered);
  segFrame(dl, p, size, bg, pos);
  drawIcon(dl, icon, ImVec2(p.x + size.x * 0.5f, p.y + size.y * 0.5f), size.y * 0.9f,
           on ? theme::kTextOnLit : ImGui::GetColorU32(ImGuiCol_Text));
  return clicked;
}

float iconSegmentWidth(const char* value) {
  return std::round(ImGui::GetFrameHeight() * 1.2f + ImGui::CalcTextSize(value).x + ImGui::GetStyle().FramePadding.x);
}

bool iconSegment(const char* id, Icon icon, const char* value, bool on, ImU32 onColor, Seg pos) {
  if (!value || !*value) return iconSegment(id, icon, on, onColor, pos);
  const ImVec2 size(iconSegmentWidth(value), ImGui::GetFrameHeight());
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, size);
  auto* dl = ImGui::GetWindowDrawList();
  ImU32 bg = frameColor(on, onColor);
  if (ImGui::IsItemHovered()) bg = on ? setAlpha(bg, 0xE0) : ImGui::GetColorU32(ImGuiCol_ButtonHovered);
  segFrame(dl, p, size, bg, pos);
  const ImU32 ink = on ? theme::kTextOnLit : ImGui::GetColorU32(ImGuiCol_Text);
  const float ic = size.y * 0.7f;
  drawIcon(dl, icon, ImVec2(p.x + ic, p.y + size.y * 0.5f), size.y * 0.9f, ink);
  dl->AddText(ImVec2(p.x + ic * 1.75f, p.y + (size.y - ImGui::GetTextLineHeight()) * 0.5f), ink, value);
  return clicked;
}

float jackSegmentWidth() { return std::round(ImGui::GetFrameHeight() * 1.7f); }

bool jackSegment(const char* id, bool plugLeft, bool on, Seg pos) {
  const ImVec2 size(jackSegmentWidth(), ImGui::GetFrameHeight());
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::InvisibleButton(id, size);
  auto* dl = ImGui::GetWindowDrawList();
  // Always dark: on = the cable in full colour, off = dimmed.
  const ImU32 bg = ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_ButtonHovered : ImGuiCol_FrameBg);
  segFrame(dl, p, size, bg, pos);
  auto dim = [on](ImU32 c) { return on ? c : setAlpha(c, 0x55); };
  const ImU32 body = dim(theme::kBrandElectric);
  const ImU32 wire = dim(theme::kBrandSpark);
  // In units of 1/20 of the height; the plug points out, its cable sags to the inner edge.
  const float u = size.y / 20.0f, cy = p.y + size.y * 0.5f - 1.5f * u;
  const float dir = plugLeft ? 1.0f : -1.0f;  // from the tip towards the cable
  const float tipX = plugLeft ? p.x + 3.0f * u : p.x + size.x - 3.0f * u;
  auto x = [&](float units) { return tipX + dir * units * u; };
  auto box = [&](float a, float b, float half, float r, ImU32 c) {
    dl->AddRectFilled(ImVec2(std::min(x(a), x(b)), cy - half * u), ImVec2(std::max(x(a), x(b)), cy + half * u), c, r * u);
  };
  const ImVec2 tip[5] = {ImVec2(x(0), cy), ImVec2(x(1.4f), cy - 1.4f * u), ImVec2(x(2.8f), cy - 1.4f * u),
                         ImVec2(x(2.8f), cy + 1.4f * u), ImVec2(x(1.4f), cy + 1.4f * u)};
  dl->AddConvexPolyFilled(tip, 5, wire);
  box(3.4f, 4.4f, 1.4f, 0.2f, body);   // ring
  box(5.0f, 10.0f, 1.4f, 0.3f, body);  // sleeve
  box(10.0f, 12.0f, 2.1f, 0.3f, body); // collar
  box(12.0f, 19.0f, 3.3f, 1.2f, body); // handle
  const ImVec2 a(x(19.0f), cy);
  const ImVec2 e(plugLeft ? p.x + size.x + 0.5f : p.x - 0.5f, cy + 4.0f * u);
  dl->AddBezierCubic(a, ImVec2(a.x + (e.x - a.x) * 0.45f, cy), ImVec2(e.x - (e.x - a.x) * 0.35f, e.y), e, wire, 1.5f * u);
  return clicked;
}

bool iconToggle(const char* id, Icon icon, bool on, ImVec2 size, ImU32 onColor) {
  const bool clicked = toggle(id, on, size, onColor);
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const ImU32 col = on ? theme::kTextOnLit : ImGui::GetColorU32(ImGuiCol_Text, 0.85f);
  drawIcon(ImGui::GetWindowDrawList(), icon, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), std::min(b.x - a.x, b.y - a.y) * 0.95f, col);
  return clicked;
}


void iconLabel(Icon icon) {
  const float h = ImGui::GetFrameHeight();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(h * 0.9f, h));
  drawIcon(ImGui::GetWindowDrawList(), icon, ImVec2(p.x + h * 0.45f, p.y + h * 0.5f), h * 0.85f,
           ImGui::GetColorU32(ImGuiCol_TextDisabled));
}

void dockFrame(ImDrawList* dl, ImVec2 a, ImVec2 b) {
  dl->AddRect(a, b, theme::kBorderFloating, theme::kRadiusPanel, 0, 1.5f);
  const ImU32 lit = withAlpha(theme::kBorderStrong, 0.5f);
  dl->AddLine(ImVec2(a.x + theme::kRadiusPanel, a.y + 1.5f), ImVec2(b.x - theme::kRadiusPanel, a.y + 1.5f), lit);
}

void frameWindow() {
  auto* dl = ImGui::GetWindowDrawList();
  const ImVec2 a = ImGui::GetWindowPos();
  const ImVec2 b(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight());
  dl->PushClipRect(a, b, false);
  dockFrame(dl, ImVec2(a.x + 0.5f, a.y + 0.5f), ImVec2(b.x - 0.5f, b.y - 0.5f));
  dl->PopClipRect();
}

}  // namespace tormix::ui
