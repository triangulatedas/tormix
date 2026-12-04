#include "controller_screen.hpp"

#include <cmath>
#include <cstddef>
#include <vector>

#include "theme.hpp"

// Dear ImGui's copy of stb_truetype, kept private to this file.
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "imstb_truetype.h"

extern const unsigned char tormix_font_ui[];
extern const std::size_t tormix_font_ui_size;

namespace tormix::desktop {
namespace {

// ImGui colours are ABGR; the bitmap wants 0xRRGGBB.
constexpr std::uint32_t rgb(ImU32 c) {
  return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
}

std::vector<char32_t> decodeUtf8(const std::string& s) {
  std::vector<char32_t> out;
  for (std::size_t i = 0; i < s.size();) {
    const auto c = static_cast<unsigned char>(s[i]);
    int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    char32_t cp = n == 0 ? c : n == 1 ? (c & 0x1F) : n == 2 ? (c & 0x0F) : (c & 0x07);
    if (n && i + static_cast<std::size_t>(n) >= s.size()) break;  // cut short
    for (int k = 1; k <= n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]) & 0x3F);
    out.push_back(cp);
    i += static_cast<std::size_t>(n) + 1;
  }
  return out;
}

class Font {
 public:
  Font() { ok_ = stbtt_InitFont(&info_, tormix_font_ui, stbtt_GetFontOffsetForIndex(tormix_font_ui, 0)) != 0; }
  [[nodiscard]] bool ok() const { return ok_; }

  [[nodiscard]] float width(const std::vector<char32_t>& text, float px) const {
    const float scale = stbtt_ScaleForPixelHeight(&info_, px);
    float x = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      int adv = 0, lsb = 0;
      stbtt_GetCodepointHMetrics(&info_, static_cast<int>(text[i]), &adv, &lsb);
      x += static_cast<float>(adv) * scale;
      if (i + 1 < text.size())
        x += static_cast<float>(stbtt_GetCodepointKernAdvance(&info_, static_cast<int>(text[i]), static_cast<int>(text[i + 1]))) * scale;
    }
    return x;
  }

  // Draws `text` with its top at `top`, blended over what is there.
  void draw(midi::screen::Bitmap& b, const std::vector<char32_t>& text, float px, int left, int top, std::uint32_t colour) const {
    const float scale = stbtt_ScaleForPixelHeight(&info_, px);
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&info_, &ascent, &descent, &gap);
    const int baseline = top + static_cast<int>(std::lround(static_cast<float>(ascent) * scale));
    float x = static_cast<float>(left);
    std::vector<unsigned char> glyph;
    for (std::size_t i = 0; i < text.size(); ++i) {
      const int cp = static_cast<int>(text[i]);
      int adv = 0, lsb = 0;
      stbtt_GetCodepointHMetrics(&info_, cp, &adv, &lsb);
      const float shift = x - std::floor(x);
      int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
      stbtt_GetCodepointBitmapBoxSubpixel(&info_, cp, scale, scale, shift, 0, &x0, &y0, &x1, &y1);
      const int w = x1 - x0, h = y1 - y0;
      if (w > 0 && h > 0) {
        glyph.assign(static_cast<std::size_t>(w * h), 0);
        stbtt_MakeCodepointBitmapSubpixel(&info_, glyph.data(), w, h, w, scale, scale, shift, 0, cp);
        const int gx = static_cast<int>(std::floor(x)) + x0, gy = baseline + y0;
        for (int yy = 0; yy < h; ++yy)
          for (int xx = 0; xx < w; ++xx) {
            const unsigned a = glyph[static_cast<std::size_t>(yy * w + xx)];
            if (!a) continue;
            const auto under = b.at(gx + xx, gy + yy);
            auto mix = [&](int s) {
              const unsigned f = (colour >> s) & 0xFF, u = (under >> s) & 0xFF;
              return ((f * a + u * (255 - a)) / 255) << s;
            };
            b.set(gx + xx, gy + yy, mix(16) | mix(8) | mix(0));
          }
      }
      x += static_cast<float>(adv) * scale;
      if (i + 1 < text.size()) x += static_cast<float>(stbtt_GetCodepointKernAdvance(&info_, cp, static_cast<int>(text[i + 1]))) * scale;
    }
  }

  // One line in `maxWidth`: the largest size from `px` down to `minPx` it fits at, else
  // `minPx` with the end cut off and "..." added.
  void line(midi::screen::Bitmap& b, const std::string& s, float px, float minPx, int left, int top, int maxWidth, std::uint32_t colour) const {
    auto text = decodeUtf8(s);
    const auto limit = static_cast<float>(maxWidth);
    float size = px;
    while (size > minPx && width(text, size) > limit) size -= 1.0f;
    if (width(text, size) > limit) {
      const std::vector<char32_t> dots{U'.', U'.', U'.'};
      while (!text.empty()) {
        text.pop_back();
        auto t = text;
        while (!t.empty() && t.back() == U' ') t.pop_back();
        t.insert(t.end(), dots.begin(), dots.end());
        if (width(t, size) <= limit) {
          text = std::move(t);
          break;
        }
      }
    }
    // Smaller text sits lower, so lines keep their baselines roughly where they were.
    draw(b, text, size, left, top + static_cast<int>((px - size) * 0.7f), colour);
  }

 private:
  stbtt_fontinfo info_{};
  bool ok_ = false;
};

const Font& font() {
  static const Font f;
  return f;
}

}  // namespace

midi::screen::Bitmap drawNowPlaying(const NowPlaying& n, int width, int height) {
  midi::screen::Bitmap b(width, height, 0x000000);  // black: the screen's own background
  const auto& f = font();
  if (!f.ok()) return b;
  constexpr int pad = 4;
  const int w = width - 2 * pad;
  f.line(b, n.performance.empty() ? std::string("Tormix") : n.performance, 15, 12, pad, 2, w,
         rgb(n.performance.empty() ? theme::kTextCaption : theme::kBrandSpark));
  b.fillRect(pad, 21, w, 1, rgb(theme::kBrandLine));
  f.line(b, n.track.empty() ? n.none : n.track, 24, 16, pad, 25, w,
         rgb(n.track.empty() ? theme::kTextCaption : theme::kText));
  if (!n.track.empty()) {
    const bool browsing = n.sound.starts_with(">");
    const std::string sound = !n.hasSounds ? std::string("no sounds") : browsing ? n.sound.substr(1) : n.sound;
    f.line(b, sound, 19, 13, pad, 54, w,
           rgb(!n.hasSounds ? theme::kTextCaption : browsing ? theme::kBrandSpark : theme::kBrandElectric));
  }
  return b;
}

}  // namespace tormix::desktop
