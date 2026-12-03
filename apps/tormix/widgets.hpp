#pragma once
// Mixer widgets for Dear ImGui. All values are normalized 0..1.
// Each widget is a single ImGui item, so IsItemActivated()/IsItemDeactivated()
// work right after the call (used for edit ownership).

#include <optional>
#include <span>
#include <string>

#include <imgui.h>

namespace tormix::ui {

// Rotary knob, vertical drag (Shift = fine), mouse wheel. Returns true when *v changed.
// `arcColor` (0 = orange) colors the value arc; `fromCentre` draws it from 12 o'clock (for -/+ values).
// `detent` (0..1, or < 0 for none): dragging sticks there for a moment, the wheel stops on it.
bool knob(const char* id, float* v, float diameter, const char* valueText, ImU32 arcColor = 0, bool fromCentre = false,
          float detent = -1.0f);

// One meter bar next to a fader, in dBFS (already smoothed by the caller).
struct MeterView {
  float db = -120.0f;    // current level
  float peakDb = -120.0f;  // peak hold
};
inline constexpr float kMeterFloorDb = -60.0f;  // bottom of the meter scale

// Vertical fader, relative drag (Shift = fine), mouse wheel. Returns true when *v changed.
// `meters` (0-2 bars) are drawn to the right of the fader cap on a -60..0 dBFS scale.
// `detent` (0..1, usually 0 dB; < 0 for none): marked on the scale, dragging sticks there for a moment,
// the wheel stops on it, double-click jumps to it. `record`: the cap's line is red (the
// channel is marked to record).
bool fader(const char* id, float* v, ImVec2 size, ImU32 accent, std::span<const MeterView> meters = {},
           float detent = -1.0f, bool record = false);

// Latching button drawn "lit" when on. Returns true when clicked.
bool toggle(const char* label, bool on, ImVec2 size, ImU32 onColor);

// One button of a joined row ("segmented control"). Put ImGui::SameLine(0, 1) between
// segments. Text after "##" is hidden. Returns true when clicked.
enum class Seg { Only, First, Middle, Last };
bool segment(const char* label, bool on, ImU32 onColor, Seg pos);
float segmentWidth(const char* label);

// Small line icons drawn with the draw list (no icon font), for buttons.
enum class Icon {
  Power, Mute, Solo, Lock, LockOpen,                  // track strip
  Mixer, Midi, Plus, AllTracks, OneTrack, Keyboard,   // toolbar
  Gear, Panic, Help,
  Fader, Eye, Scenes, More,                           // mixer toolbar
  Prev, Next,
  Controller,                                         // a hardware control surface
  Interface,                                          // an audio interface (rack unit with jacks)
  Tools,                                              // utilities (a wrench)
  Backup, Restore, Names, Firmware, File,             // SysEx: device data in/out, sound names, update, a file
  Back,                                               // a page back (arrow left)
  Rack,                                               // software instruments: stacked units
  OpenWindow,                                         // a plug-in's own window (a window, an arrow out)
  Out, Wave, Curve, Filter,                           // track settings: output, sound, velocity, messages
  Tape,                                               // the recorder: two reels and the tape
  Rewind, Forward, Stop, Play, Record,                // transport
  Pointer, Razor, Trash, Undo, Redo,                  // editing takes
  PreRoll, Armed, Loop,                               // the recorder: pre-roll, ARMED, loop
  Export,                                             // export: a box with an arrow up out of it
  Metronome,                                          // the click: a metronome with its arm
  Speaker,                                            // listen: a speaker with sound waves
  Bars,                                               // bars on the ruler: a ruler with bar lines
  Lane,                                               // a control lane: a stepped controller line
  Calibrate,                                          // calibration: three meter bars and a target line
};
// A dropdown button for a toolbar: an icon (the logo's colours), a status dot or a colour mark,
// the current choice and a chevron. `width` fixed, so the toolbar doesn't jump. `markBar`
// draws a thin bar under it (e.g. the X-Touch's mark). True when clicked (open your popup).
struct DropStyle {
  std::optional<Icon> icon;
  ImU32 dot = 0;      // a status light before the text (0 = none)
  ImU32 swatch = 0;   // a colour mark before the text (0 = none)
  ImU32 markBar = 0;  // a bar along the bottom (0 = none)
};
bool dropButton(const char* id, const std::string& label, float width, const DropStyle& style = {});
// A row in a dropdown's list: dot or swatch, the name, a caption on the right (dim), ticked
// when it's the current one. True when chosen.
bool dropItem(const char* id, const std::string& label, const std::string& caption, bool current, ImU32 dot = 0,
              ImU32 swatch = 0, ImU32 markBar = 0);

// A big square choice: an icon over a short title (tooltip for the rest). True when clicked.
bool iconTile(const char* id, Icon icon, const char* title, bool selected, float size);
// An icon as a group's label in a toolbar without captions: dim, not clickable.
void iconLabel(Icon icon);
// Draws `icon` centred on `c` within about `size` px.
void drawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 color);
// Two colours, like the logo: the shape in `color`, its moving part (an arrow, list dots, a
// folded corner) in `accent`. Icons without such a part draw all in `color`.
void drawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 color, ImU32 accent);
// A segment (see below) showing an icon; dark icon on the colour when on.
bool iconSegment(const char* id, Icon icon, bool on, ImU32 onColor, Seg pos);
float iconSegmentWidth();
// The same with a short value after the icon ("15"), for a setting worth seeing at a glance.
bool iconSegment(const char* id, Icon icon, const char* value, bool on, ImU32 onColor, Seg pos);
float iconSegmentWidth(const char* value);
// A segment showing a jack plug and its cable, the cable leaving towards the inner edge (a
// plug pointing left leaves right): two side by side read as one patch cable, sagging
// between them. Aux sends | Aux masters. Dark either way: on in full colour, off dimmed.
bool jackSegment(const char* id, bool plugLeft, bool on, ImU32 onColor, Seg pos);
float jackSegmentWidth();
// A toggle (see above) showing an icon.
bool iconToggle(const char* id, Icon icon, bool on, ImVec2 size, ImU32 onColor);

// A dock's frame (the recorder's and the MIDI view's docks): a border, lit along its top.
void dockFrame(ImDrawList* dl, ImVec2 a, ImVec2 b);
// Frames the current child window around its whole rect (call before EndChild).
void frameWindow();

// Button with a down caret, for opening a popup menu. Returns true when clicked.
bool dropdown(const char* label);
float dropdownWidth(const char* label);

// Square button with a chain icon: joined when on, broken when off.
bool linkIcon(const char* id, bool on, float size, ImU32 onColor);

// Small horizontal pan slider centred on 0.5, with a centre detent. Double-click resets to centre.
bool pan(const char* id, float* v, float width);

// Stereo width of a linked pair, 0 = mono .. 1 = full L/R. Draws the L and R
// positions spreading out from the centre. Drag sideways, wheel; double-click = full width.
bool stereoWidth(const char* id, float* v, float width);

}  // namespace tormix::ui
