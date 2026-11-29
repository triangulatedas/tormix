#pragma once
// Drawing helpers shared by the mixer view (app.cpp) and the MIDI view (midi_view.cpp):
// strip colors, captions, recessed panels and the captioned toolbar groups.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "widgets.hpp"

namespace oqm::desktop {

inline constexpr ImU32 kMuteColor = IM_COL32(235, 90, 70, 255);
inline constexpr ImU32 kSoloColor = IM_COL32(240, 210, 60, 255);
inline constexpr ImU32 kNeutralOn = IM_COL32(205, 205, 215, 255);

// A palette like Universal Control's (strip colors).
inline constexpr std::array<std::uint32_t, 16> kPalette{0xFF2D1E, 0xFF8C1E, 0xF2D21E, 0xB2FF2A, 0x38FC2A, 0x2AFFB2,
                                                       0x2AE5FF, 0x1E8CFF, 0x1415B2, 0x942AFF, 0xD21CF0, 0xFF2ACA,
                                                       0xFF2A94, 0x8C5A3C, 0x9696A0, 0xF0F0F0};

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

// Shorten text with ".." so it fits `width` pixels.
std::string fitText(const std::string& text, float width);
float buttonWidth(const std::string& label);
float headerHeight();
void centeredText(const std::string& text, float width, ImU32 color = 0);

// Small dim caption ("SENDS", "FADERS"), drawn at a smaller size.
float captionSize();
float captionWidth(const char* text);
void caption(const char* text, float width = 0);

// A recessed panel behind the items emitted between construction and end().
class Inset {
 public:
  explicit Inset(float width);
  void end();

 private:
  ImDrawList* dl_;
  float width_;
};

// Palette buttons; returns true and sets *picked when one is clicked.
bool colorPalette(std::optional<std::uint32_t> current, std::uint32_t* picked);

ui::Seg segPos(std::size_t i, std::size_t n);
float segmentsWidth(const std::vector<std::string>& labels);

// The toolbar band at the top of the main window: captioned groups side by side,
// divided by thin lines, wrapping to a new row when the window is too narrow.
//   Toolbar tb;  tb.beginGroup("FADERS", w); ...; tb.endGroup();  ...  tb.finish();
class Toolbar {
 public:
  // captions = false: groups have no caption row (an icon toolbar); titles are ignored.
  explicit Toolbar(bool captions = true);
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
  bool captions_ = true;
};

}  // namespace oqm::desktop
