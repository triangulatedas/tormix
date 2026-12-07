#pragma once
// What the recorder view's files (recorder_view.cpp, recorder_lanes.cpp, recorder_mixer.cpp,
// recorder_toolbar.cpp, recorder_export_window.cpp) share: the lanes' sizes and the small
// drawing helpers. Internal to the recorder view.

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>

#include <imgui.h>

#include "tormix/midi/tape.hpp"
#include "tormix/platform/levels.hpp"
#include "ui_common.hpp"

#include "platform_shell.hpp"

namespace tormix::desktop::recorder_ui {

inline constexpr float kHeaderWidth = 230.0f;
inline constexpr float kRulerBars = 16.0f;  // and below the time, in bars: bars and beats
inline constexpr float kLaneHeight = 60.0f;
inline constexpr float kSplitter = 6.0f;
inline constexpr float kVelocityHeight = 76.0f;
inline constexpr float kStripFolded = 22.0f;  // the strip folded: its header only
// Where velocity v (0-127) sits in the lower dock's velocity strip, whose bottom is `bottom`.
inline float velocityY(float bottom, int v) { return bottom - 4.0f - (kVelocityHeight - 14.0f) * static_cast<float>(v) / 127.0f; }
inline constexpr float kTakeRow = 26.0f;
inline constexpr float kControlLane = 64.0f;  // a MIDI track's control lane, under its notes and takes
inline constexpr float kTimeBar = 16.0f;
inline constexpr float kDockPad = 6.0f;     // between a dock's frame and what's in it
inline constexpr float kDockTitle = 26.0f;  // the lower dock's top: its frame runs through its title and tabs
inline constexpr double kZoomMin = 1.0, kZoomMax = 48000.0;  // px per second: a sample a pixel at 48 kHz at the closest
inline constexpr double kWaveZoom = 200.0;  // px per second from which audio is drawn from its samples

// A track's colour for what a take holds but doesn't play (trimmed away): dark, nearly grey.
inline ImU32 ghost(ImU32 c) {
  const ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
  const float l = 0.3f * v.x + 0.59f * v.y + 0.11f * v.z;
  auto f = [&](float x) { return (l + (x - l) * 0.35f) * 0.55f; };
  return ImGui::ColorConvertFloat4ToU32(ImVec4(f(v.x), f(v.y), f(v.z), v.w));
}

inline std::string clock(double t, bool tenths = true) { return tapeClock(t, tenths); }

// A tempo marker's chip on the ruler: its text ("96 3/4") and width.
inline std::string chipText(const tormix::midi::TempoMark& m) { return std::format("{:g} {}/{}", m.bpm, m.beats, m.unit); }
inline float chipWidth(const tormix::midi::TempoMark& m) { return ImGui::CalcTextSize(chipText(m).c_str()).x * 0.85f + 10.0f; }

// A waveform's height for a level (0..1): on a dB scale, -48 dB at the middle line and 0 dB
// at the edge, so quiet playing shows as well as the peaks.
inline float waveHeight(float level) {
  constexpr float kFloorDb = -48.0f;
  if (level <= 0.0f) return 0.0f;
  return std::clamp((platform::gainToDb(level) - kFloorDb) / -kFloorDb, 0.0f, 1.0f);
}

// The same scale for a sample (-1..1), keeping its side of the middle line: the wave zoomed
// in stays as tall as the peaks zoomed out.
inline float waveY(float v) { return v < 0 ? -waveHeight(-v) : waveHeight(v); }

inline bool blackKey(int pitch) {
  const int k = pitch % 12;
  return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
}

// Opens Finder with the file selected.
inline void reveal(const std::filesystem::path& p) {
  showInFinder(p.string(), true);
}

}  // namespace tormix::desktop::recorder_ui
