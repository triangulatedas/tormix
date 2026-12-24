#pragma once
// Settings > Calibration: the interface's input levels by name.

#include <array>
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "tormix/surface/calibration.hpp"
#include "app_page.hpp"

namespace tormix::desktop {

class MidiView;

class CalibrationPage : AppPage {
 public:
  CalibrationPage(PageShare share, MidiView& midi) : AppPage(std::move(share)), midi_(midi) {}
  void draw();
  void step();  // applying to scenes, a step per frame
  // Whether applying to scenes is going on for `s`: its scenes and mix are left alone until it's done, or another
  // mix would be stored under a scene's name. Says so in the status.
  bool busyWithScenes(const MixerSession& s);

 private:
  // The interface a calibration is for: its own, else the first with gains or trims (the Quantum).
  [[nodiscard]] std::string calibrationDevice(const surface::Calibration* cal) const;
  // The pieces of the page, top to bottom. `cal` (nullptr: none yet) follows a new or deleted one.
  void drawCalibrationPicker(surface::Calibration*& cal, const std::string& backend, MixerSession* s, const DeviceModel* m);
  void drawCalibrationActions(surface::Calibration*& cal, const std::string& backend, MixerSession* s, const DeviceModel* m,
                              const std::vector<surface::LevelChange>& diff, const std::vector<std::pair<std::string, int>>& mdiff);
  void drawCalibrationStatus(const surface::Calibration* cal, const DeviceModel& m, std::size_t differences);
  void drawCalibrationTable(surface::Calibration* cal, const std::string& backend, MixerSession& s, const DeviceModel& m,
                            const std::vector<surface::LevelChange>& diff);
  struct CalibrationRow;   // a row of the table: an input or a stereo pair
  struct DeviceLevelList;  // the devices' levels over MIDI, as read this frame
  [[nodiscard]] CalibrationRow calibrationRow(const Channel& ch, surface::Calibration* cal, const std::string& backend,
                                              const MixerSession& s, const DeviceModel& m, const DeviceLevelList& levels) const;
  // A row's cells: what Tormix sets, the knobs turned by hand, then target, peak, advice and fix.
  void drawLevelSetters(const CalibrationRow& row, const surface::Calibration* cal, const MixerSession& s, const DeviceModel& m,
                        const std::vector<surface::LevelChange>& diff);
  void drawHandKnobs(CalibrationRow& row, surface::Calibration* cal);
  void drawCalibrationCheck(const CalibrationRow& row, surface::Calibration* cal, MixerSession& s);
  // The knobs only hands turn on the way into an input: a linked Scarlett's or gear's gain,
  // the instrument's own output (`instrument` = its name; "" = none).
  [[nodiscard]] std::vector<surface::HandKnob> suggestedKnobs(const std::string& backend, const DeviceModel& m, const Channel& ch,
                                                             const std::string& instrument) const;
  std::size_t calIndex_ = 0;
  std::map<int, float> calPeak_;  // input number -> held peak (dBFS) while the page is open
  double calReadAt_ = -1;         // when the devices' MIDI levels were last asked for
  // The MIDI-level dial being dragged: its port and exact position (the device keeps whole
  // steps, so a slow or fine drag would round back each frame without it).
  std::string calDialPort_;
  float calDial_ = 0.0f;
  std::array<char, 48> calName_{};
  std::set<std::string> calScenes_;  // ticked for "apply to scenes"
  struct CalibrationJob {
    std::string calibration, device, returnTo;
    std::vector<std::string> scenes;
    std::size_t next = 0;
    enum class Step { Recall, Settle, Store, Return, Done } step = Step::Recall;
    std::chrono::steady_clock::time_point at;
    int changed = 0;
  };
  std::optional<CalibrationJob> calJob_;
  MidiView& midi_;
};

}  // namespace tormix::desktop
