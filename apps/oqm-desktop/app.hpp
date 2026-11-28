#pragma once
// The desktop mixer surface: draws the focused device with Dear ImGui.

#include <chrono>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <set>
#include <vector>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "oqm/mixer/session.hpp"
#include "oqm/surface/commands.hpp"
#include "oqm/surface/layout.hpp"
#include "widgets.hpp"

namespace oqm::desktop {

class App {
 public:
  App(std::unique_ptr<IMixerBackend> backend, std::filesystem::path layoutFile);
  ~App();

  void update();  // apply backend events, autosave layout
  void draw();    // one ImGui frame
  void saveLayout();

  [[nodiscard]] std::string windowTitle() const;

 private:
  void drawToolbar(const DeviceModel& m, surface::DeviceLayout& layout);
  void drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height);
  void drawInputStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float height);
  void drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                           float height);
  void drawPreamp(const Channel& ch, float width);
  void drawPan(const Channel& ch, float width, bool enabled);
  void drawWidth(const Channel& ch, float width, bool enabled);  // hardware-linked pair
  void drawLinkButton(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float width);
  void drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height);
  void drawFlipButton(const DeviceModel& m, const surface::DeviceLayout& layout, int firstChannel, float width);
  void drawShortcutsWindow();
  void drawMonitorStrip(float height);  // main out, mute/dim, speakers, phones (device.* params)
  void drawSettingsWindow();
  void drawScenesWindow();
  // Right-click on a strip header: rename on the device and pick its color.
  // `nameIds` are the name params to edit (two for a stereo pair), `colorIds` get the same color.
  void headerMenu(const char* popupId, ImVec2 headerPos, float width, const std::string& title,
                  const std::vector<std::string>& nameIds, const std::vector<std::string>& colorIds);
  void enumCombo(const std::string& id, float width);
  void volumeKnob(const std::string& id, const char* label, float width);
  void handleShortcuts(const DeviceModel& m, surface::DeviceLayout& layout);
  void run(surface::Command command, const DeviceModel& m, surface::DeviceLayout& layout);
  // Mix a strip's fader controls: the chosen aux while that strip is flipped, else the selected mix.
  [[nodiscard]] std::string stripMix(const surface::DeviceLayout& layout, int firstChannel) const;
  [[nodiscard]] bool stripFlipped(const surface::DeviceLayout& layout, int firstChannel) const;
  [[nodiscard]] ImU32 mixColor(const std::string& mixId) const;
  [[nodiscard]] std::string keyFor(const surface::CommandInfo& info) const;  // bound key name, "" = none
  void drawChannelWindow(const DeviceModel& m, surface::DeviceLayout& layout);
  void drawStatusBar();
  [[nodiscard]] std::optional<std::uint32_t> channelColor(int channel) const;  // 0xRRGGBB set on the device
  // Smoothed meter for a device meter id (fast attack, slow fall, peak hold); nullopt if the device has none.
  std::optional<ui::MeterView> meterView(const std::string& id);
  std::vector<ui::MeterView> meterViews(std::initializer_list<std::string> ids);

  // Widget helpers that wire ImGui items to the session with edit ownership.
  void floatControl(const std::string& id, bool changed, float value);
  void toggleControl(const std::string& id, const char* label, float width, unsigned int color);
  // Same, but also drives the software-linked partner (see surface::linkedTargets).
  void linkedFloat(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, bool changed,
                   float value);
  void linkedToggle(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, const char* label,
                    float width, unsigned int color);
  void markLayoutDirty();

  MixerSession session_;
  surface::LayoutStore layouts_;
  std::filesystem::path layoutFile_;
  std::string preparedDevice_;  // device whose layout defaults were ensured
  bool layoutDirty_ = false;
  std::chrono::steady_clock::time_point layoutChanged_{};
  bool showChannels_ = false;
  bool showSavePreset_ = false;
  bool showShortcuts_ = false;
  bool showSettings_ = false;
  bool showScenes_ = false;
  std::string selectedScene_;
  std::array<char, 64> sceneName_{};
  std::array<std::array<char, 32>, 2> nameEdit_{};  // header menu text fields
  std::set<int> flipped_;            // strips (by first channel) flipped to the chosen aux
  std::optional<int> hoveredStrip_;  // strip under the mouse this frame (first channel)
  std::string mixBeforeFlipAll_;     // mix to return to when "flip all" is toggled off
  std::string capturingCommand_;     // shortcuts window: command waiting for a key
  std::string status_;
  struct MeterState {
    float db = -120.0f;
    float peakDb = -120.0f;
    double peakAt = 0.0;  // ImGui time of the last peak
  };
  std::map<std::string, MeterState, std::less<>> meters_;
};

}  // namespace oqm::desktop
