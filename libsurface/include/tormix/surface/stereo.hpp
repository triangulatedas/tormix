#pragma once
// Stereo width of a hardware-linked pair. The Quantum has no width parameter:
// a linked pair's pans are kept symmetric around the centre (see PROTOCOL.md),
//   left pan = 0.5 - width/2,  right pan = 0.5 + width/2
// so width 0 = both centred (mono), width 1 = hard left / hard right.

#include <algorithm>
#include <string>
#include <utility>

namespace tormix::surface {

[[nodiscard]] constexpr float widthFromPans(float leftPan, float rightPan) {
  return std::clamp(rightPan - leftPan, 0.0f, 1.0f);
}

// {left pan, right pan}
[[nodiscard]] constexpr std::pair<float, float> pansForWidth(float width) {
  const float w = std::clamp(width, 0.0f, 1.0f);
  return {0.5f - w * 0.5f, 0.5f + w * 0.5f};
}

}  // namespace tormix::surface
