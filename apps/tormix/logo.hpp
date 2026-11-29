#pragma once
// The Tormix logo: a solid T whose stem is a fader, its slot lit orange, on the brand
// ground (design system: "B · Solid T fader"). One geometry for every use; the drawing in
// design/logo/tormix-icon.svg is the same shapes.

#include <cstdint>
#include <vector>

#include <imgui.h>

namespace tormix::desktop {

// Drawn with ImGui, top-left at `pos`, `size` px square.
void drawLogo(ImDrawList* dl, ImVec2 pos, float size);

// RGBA pixels, top row first, `px` square (anti-aliased). appIcon: with the margin macOS
// app icons have (the body 824 of 1024), for the Dock and the .icns.
[[nodiscard]] std::vector<std::uint8_t> logoPixels(int px, bool appIcon);

}  // namespace tormix::desktop
