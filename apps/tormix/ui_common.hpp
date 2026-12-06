#pragma once
// Drawing helpers shared by the mixer view (app.cpp) and the MIDI view (midi_view.cpp):
// strip colors, captions, recessed panels and the captioned toolbar groups.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

inline constexpr ImU32 kMuteColor = theme::kStateMute;
inline constexpr ImU32 kSoloColor = theme::kStateSolo;
inline constexpr ImU32 kNeutralOn = theme::kControlOn;

// A palette like Universal Control's (strip colors): palette-01..16 in the tokens.
inline constexpr auto kPalette = theme::kPalette;

// Colors for a strip: the header (device color, or a fallback when no color is set),
// the text on it, and the body tint when strips are colored.
struct StripColors {
  ImU32 header;
  ImU32 text;
  ImU32 subText;
  std::optional<ImU32> body;  // nullopt = default strip background
};

ImU32 fromRgb(std::uint32_t rgb, float scale = 1.0f);
// `rgb` mixed into the strip background; amount 0 = background, 1 = full color.
ImU32 tint(std::uint32_t rgb, float amount);
StripColors stripColors(std::optional<std::uint32_t> rgb, ImU32 fallback, bool colorBody);
// "#RRGGBB" -> 0xRRGGBB; nullopt for anything else.
std::optional<std::uint32_t> parseRgb(const std::string& text);

// Shorten text with ".." so it fits `width` pixels (widgets.hpp); colours with another alpha.
using ui::fitText;
using ui::setAlpha;
using ui::withAlpha;
// `text` into a fixed char buffer for ImGui::InputText: cut to fit (between UTF-8 characters),
// the rest zeroed, so it is always terminated.
void copyToBuffer(std::span<char> buf, std::string_view text);
// A pan position as a knob shows it, from its offset off centre: "C", "L12", "R30".
std::string panText(int offset);
// A place on the tape as the transport shows it: "01:23.4" (tenths) or "1:23" (whole seconds).
std::string tapeClock(double seconds, bool tenths = true);
float buttonWidth(const std::string& label);
float headerHeight();
void centeredText(const std::string& text, float width, ImU32 color = 0);

// Small dim caption ("SENDS", "FADERS"), drawn at a smaller size.
float captionSize();
float captionWidth(const char* text);
void caption(const char* text, float width = 0);

// A recessed panel behind the items emitted between construction and end() (or the end of
// its scope: an early return still closes it).
class Inset {
 public:
  explicit Inset(float width);
  ~Inset() { end(); }
  Inset(const Inset&) = delete;
  Inset& operator=(const Inset&) = delete;
  void end();

 private:
  ImDrawList* dl_;
  float width_;
  bool open_ = true;
};

// Palette buttons; returns true and sets *picked when one is clicked.
bool colorPalette(std::optional<std::uint32_t> current, std::uint32_t* picked);

ui::Seg segPos(std::size_t i, std::size_t n);
float segmentsWidth(const std::vector<std::string>& labels);

// Where the main window's toolbar band was last drawn, kept between frames (by the app) for
// the window buttons and the title-bar drag test.
struct ToolbarBand {
  float leadingInset = 0.0f;   // room kept free at the left of the first row (the macOS window buttons), in points
  float trailingInset = 0.0f;  // and at its right (Tormix's own window buttons, platform_shell.hpp)
  float rowBottom = 0.0f;     // where the first row ended (screen y)
  float bottom = 0.0f;        // where the band ended
  // Where the groups (its controls) were, screen rects as min/max pairs: the rest of the
  // band is empty, where dragging moves the window.
  std::vector<ImVec4> groups;
  [[nodiscard]] bool onControl(float x, float y) const;
};

// The toolbar band at the top of the main window: captioned groups side by side,
// divided by thin lines, wrapping to a new row when the window is too narrow.
//   Toolbar tb(band);  tb.beginGroup("FADERS", w); ...; tb.endGroup();  ...  tb.finish();
class Toolbar {
 public:
  // captions = false: groups have no caption row (an icon toolbar); titles are ignored.
  explicit Toolbar(ToolbarBand& band, bool captions = true);
  // Starts a captioned group of about `width` px: same row with a divider when it fits, else a new row.
  void beginGroup(const char* title, float width);
  void endGroup() { ImGui::EndGroup(); }
  // A group pinned to the right edge (when it fits on the current row); no caption text.
  void beginRightGroup(float width);
  // Draws the band behind the groups and moves the cursor below it.
  void finish();
  // Opens the next popup under the last item.
  static void popupBelowItem();

 private:
  ImDrawList* dl_;
  ImVec2 winPos_;
  float winW_;
  float right_;
  float groupH_;
  bool first_ = true;
  bool firstRow_ = true;  // trailingInset is kept free on the first row only
  bool captions_ = true;
  std::vector<ImVec4> groups_;
  ToolbarBand& band_;
  void noteGroup();  // the group that just ended (the last item)
  [[nodiscard]] float rowRight() const { return right_ - (firstRow_ ? band_.trailingInset : 0.0f); }
};

}  // namespace tormix::desktop
