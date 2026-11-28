#pragma once
// Mixer widgets for Dear ImGui. All values are normalized 0..1.
// Each widget is a single ImGui item, so IsItemActivated()/IsItemDeactivated()
// work right after the call (used for edit ownership).

#include <span>

#include <imgui.h>

namespace oqm::ui {

// Rotary knob, vertical drag (Shift = fine), mouse wheel. Returns true when *v changed.
bool knob(const char* id, float* v, float diameter, const char* valueText);

// One meter bar next to a fader, in dBFS (already smoothed by the caller).
struct MeterView {
  float db = -120.0f;    // current level
  float peakDb = -120.0f;  // peak hold
};
inline constexpr float kMeterFloorDb = -60.0f;  // bottom of the meter scale

// Vertical fader, relative drag (Shift = fine), mouse wheel. Returns true when *v changed.
// `meters` (0-2 bars) are drawn to the right of the fader cap on a -60..0 dBFS scale.
// `capColor` (0 = default grey) marks a fader that controls something other than the strip's usual level.
bool fader(const char* id, float* v, ImVec2 size, ImU32 accent, std::span<const MeterView> meters = {}, ImU32 capColor = 0);

// Latching button drawn "lit" when on. Returns true when clicked.
bool toggle(const char* label, bool on, ImVec2 size, ImU32 onColor);

// Small horizontal pan slider centred on 0.5. Double-click resets to centre.
bool pan(const char* id, float* v, float width);

// Stereo width of a linked pair, 0 = mono .. 1 = full L/R. Draws the L and R
// positions spreading out from the centre. Drag sideways, wheel; double-click = full width.
bool stereoWidth(const char* id, float* v, float width);

}  // namespace oqm::ui
