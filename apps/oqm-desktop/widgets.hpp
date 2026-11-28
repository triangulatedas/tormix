#pragma once
// Mixer widgets for Dear ImGui. All values are normalized 0..1.
// Each widget is a single ImGui item, so IsItemActivated()/IsItemDeactivated()
// work right after the call (used for edit ownership).

#include <imgui.h>

namespace oqm::ui {

// Rotary knob, vertical drag (Shift = fine), mouse wheel. Returns true when *v changed.
bool knob(const char* id, float* v, float diameter, const char* valueText);

// Vertical fader, relative drag (Shift = fine), mouse wheel. Returns true when *v changed.
bool fader(const char* id, float* v, ImVec2 size, ImU32 accent);

// Latching button drawn "lit" when on. Returns true when clicked.
bool toggle(const char* label, bool on, ImVec2 size, ImU32 onColor);

// Small horizontal pan slider centred on 0.5. Double-click resets to centre.
bool pan(const char* id, float* v, float width);

// Stereo width of a linked pair, 0 = mono .. 1 = full L/R. Draws the L and R
// positions spreading out from the centre. Drag sideways, wheel; double-click = full width.
bool stereoWidth(const char* id, float* v, float width);

}  // namespace oqm::ui
