#pragma once
// About Tormix: the logo, name and version, who makes it (Triangulated AS), and the
// licenses of the open-source parts that ship inside the app.

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace tormix::desktop {

// The About window; `open` closes it (title-bar x or Close).
void drawAboutWindow(bool* open);

// A PNG (8-bit grey, grey+alpha, RGB or RGBA; not interlaced) as RGBA pixels, top row first.
struct Image {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgba;
};
[[nodiscard]] Image decodePng(std::span<const std::uint8_t> png);
// `img` as an OpenGL texture (linear filtering), for ImGui to draw: its name, 0 for an empty image.
[[nodiscard]] unsigned uploadTexture(const Image& img);

// What ships inside Tormix and under which license (the full text is embedded).
struct License {
  std::string_view name;     // "Dear ImGui"
  std::string_view what;     // "the user interface"
  std::string_view license;  // "MIT"
  std::string_view text;
};
[[nodiscard]] std::span<const License> licenses();

}  // namespace tormix::desktop
