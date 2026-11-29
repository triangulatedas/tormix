#include "logo.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "theme.hpp"

namespace tormix::desktop {

namespace {

// A rounded box on the logo's 200-unit grid (the same numbers as tormix-icon.svg).
struct Box {
  float x, y, w, h, r;
  ImU32 color;
  float opacity = 1.0f;
  float minPx = 0.0f;  // left out below this size (detail that only blurs when small)
};

constexpr std::array kShapes{
    Box{3, 3, 194, 194, 47, theme::kBrandLine},       // the tile's edge
    Box{5, 5, 190, 190, 45, theme::kBrandGround},     // the tile
    Box{84, 60, 32, 112, 12, theme::kBrandElectric},  // stem: the fader
    Box{96, 86, 8, 72, 4, theme::kBrandSpark},        // its slot, lit
    Box{38, 34, 124, 40, 12, theme::kBrandElectric},  // bar: the fader cap
    Box{54, 52, 92, 4, 2, theme::kBrandGround, 0.55f, 48.0f},  // grip line on the cap
};

float channel(ImU32 c, int shift) { return static_cast<float>((c >> shift) & 0xFF) / 255.0f; }

// Signed distance from (px, py) to a rounded box, in the same units.
float distance(const Box& b, float px, float py) {
  const float hx = b.w * 0.5f, hy = b.h * 0.5f;
  const float qx = std::abs(px - (b.x + hx)) - hx + b.r;
  const float qy = std::abs(py - (b.y + hy)) - hy + b.r;
  const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
  return outside + std::min(std::max(qx, qy), 0.0f) - b.r;
}

}  // namespace

void drawLogo(ImDrawList* dl, ImVec2 pos, float size) {
  const float k = size / 200.0f;
  for (const auto& b : kShapes) {
    if (size < b.minPx) continue;
    dl->AddRectFilled(ImVec2(pos.x + b.x * k, pos.y + b.y * k), ImVec2(pos.x + (b.x + b.w) * k, pos.y + (b.y + b.h) * k),
                      ImGui::GetColorU32(b.color, b.opacity), b.r * k);
  }
}

std::vector<std::uint8_t> logoPixels(int px, bool appIcon) {
  const auto n = static_cast<std::size_t>(std::max(px, 1));
  const float size = static_cast<float>(n);
  const float body = appIcon ? size * 824.0f / 1024.0f : size;  // the tile's size in pixels
  const float offset = (size - body) * 0.5f;
  const float k = body / 200.0f;  // pixels per unit
  std::vector<std::uint8_t> out(n * n * 4, 0);
  for (std::size_t y = 0; y < n; ++y)
    for (std::size_t x = 0; x < n; ++x) {
      // Pixel centre on the logo grid; composite every shape over the last (premultiplied).
      const float ux = (static_cast<float>(x) + 0.5f - offset) / k;
      const float uy = (static_cast<float>(y) + 0.5f - offset) / k;
      float r = 0, g = 0, bl = 0, a = 0;
      for (const auto& b : kShapes) {
        if (body < b.minPx) continue;
        const float cover = std::clamp(0.5f - distance(b, ux, uy) * k, 0.0f, 1.0f) * b.opacity;
        if (cover <= 0.0f) continue;
        r = channel(b.color, 0) * cover + r * (1 - cover);
        g = channel(b.color, 8) * cover + g * (1 - cover);
        bl = channel(b.color, 16) * cover + bl * (1 - cover);
        a = cover + a * (1 - cover);
      }
      auto* p = &out[(y * n + x) * 4];
      const float un = a > 0 ? 1.0f / a : 0.0f;  // back to straight alpha
      p[0] = static_cast<std::uint8_t>(std::lround(std::clamp(r * un, 0.0f, 1.0f) * 255.0f));
      p[1] = static_cast<std::uint8_t>(std::lround(std::clamp(g * un, 0.0f, 1.0f) * 255.0f));
      p[2] = static_cast<std::uint8_t>(std::lround(std::clamp(bl * un, 0.0f, 1.0f) * 255.0f));
      p[3] = static_cast<std::uint8_t>(std::lround(a * 255.0f));
    }
  return out;
}

}  // namespace tormix::desktop
