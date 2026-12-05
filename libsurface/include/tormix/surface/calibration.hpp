#pragma once
// Calibration: the input levels of an audio interface, stored by name ("Studio", "Live").
// Only what sets an input's level (preamp gain, trim, PAD), never the mix (faders, pan,
// mutes, sends) and never 48V. Each input also has a target: what its loudest real playing
// should peak at. The calibration rests on that measured result; the knobs only hands can
// turn (a Scarlett's gain, a synth's output) are kept as notes the user enters.
// Applied only when the user asks (docs/SCENES.md, "Setup").

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/session.hpp"

namespace tormix::surface {

inline constexpr double kDefaultTargetDb = -10.0;

struct CalibratedInput {
  int number = 0;
  std::string name;                     // the channel's name when stored, to show
  std::map<std::string, float> values;  // "gain", "trim", "pad": normalized, as the device takes them
  double targetDb = kDefaultTargetDb;   // the loudest playing should peak here (dBFS)
  bool operator==(const CalibratedInput&) const = default;
};

// A knob only a hand can turn, where it was: 0 = fully left (7 o'clock), 1 = fully right (5 o'clock).
struct HandKnob {
  std::string device;  // "Scarlett"
  std::string knob;    // "Gain 1"
  float position = 0.5f;
  int input = 0;  // the interface input it feeds (0 = none): the check names this knob
  bool operator==(const HandKnob&) const = default;
};

// A level a device takes over MIDI, where its manual documents one (the INTEGRA-7's System
// Master Level): Tormix reads it on Store and sets it on Apply.
struct DeviceLevel {
  std::string port;                     // the device's MIDI output ("INTEGRA-7")
  std::string name = "Master Level";
  int value = 0;
  int max = 127;
  int input = 0;  // the interface input it comes back on (its row in the check)
  bool operator==(const DeviceLevel&) const = default;
};
// About how many dB a 0..max level is, on the MIDI volume curve (40 log10): Roland documents
// no dB for it, so a correction is a first step and the check measures again.
[[nodiscard]] double levelDb(int value, int max);
// The level that moves `offDb` the other way, or nullopt at the end of its range.
[[nodiscard]] std::optional<int> levelCorrection(int value, int max, double offDb);

struct Calibration {
  std::string name;
  std::string device;  // backend id of the interface ("quantum")
  std::string stored;  // when the levels were read: "2026-12-03 21:40"
  std::vector<CalibratedInput> inputs;
  std::vector<HandKnob> knobs;
  std::vector<DeviceLevel> levels;
  [[nodiscard]] const CalibratedInput* input(int number) const;
  [[nodiscard]] const DeviceLevel* levelFor(int number) const;  // the device level coming back on an input
  [[nodiscard]] HandKnob* knobFor(int number);
  [[nodiscard]] CalibratedInput* input(int number);
  [[nodiscard]] const HandKnob* knobFor(int number) const;  // the first hand knob feeding an input
  bool operator==(const Calibration&) const = default;
};

// The settings of an input that set its level now: "gain" and "pad" while its preamp is
// live (XLR in a combo jack), "trim" on analog inputs. Digital and USB inputs have none.
[[nodiscard]] std::vector<std::string> levelKeys(const MixerSession& session, const Channel& ch);

// Reads the interface now. Inputs other than USB playback; keeps the targets and hand
// knobs of `base` (store again), takes its name and device.
[[nodiscard]] Calibration capture(const MixerSession& session, const Calibration& base, std::string stored);

// What applying would change: live settings that differ from the calibration.
struct LevelChange {
  int number = 0;
  std::string key;  // "trim"
  std::string id;   // "input.3.trim"
  float from = 0.0f, to = 0.0f;
};
[[nodiscard]] std::vector<LevelChange> differences(const Calibration& cal, const MixerSession& session);
// Sets them; the mix stays. Returns the number set.
int apply(const Calibration& cal, MixerSession& session);

// The check: a measured peak against the target.
struct Advice {
  enum class Verdict { Nothing, Low, Ok, High, Clipping } verdict = Verdict::Nothing;
  double offDb = 0.0;  // peak - target
  std::string text;    // "4 dB too loud: turn the Scarlett's Gain 1 down a bit"
};
inline constexpr double kToleranceDb = 1.5;
inline constexpr double kSilenceDb = -60.0;
// `what` names what to turn ("the trim", "the Scarlett's Gain 1"); "" = "the source".
[[nodiscard]] Advice advise(double peakDb, double targetDb, std::string_view what = {});

// Tormix's own correction for `offDb`: the trim (line) or gain (XLR) moved by -offDb, or
// nullopt when the input has neither or it is at its end.
struct Correction {
  std::string key, id;
  float to = 0.0f;
  double movedDb = 0.0;  // what it moves (less than asked at the end of its range)
};
[[nodiscard]] std::optional<Correction> correction(const MixerSession& session, const Channel& ch, double offDb);

// "9 o'clock", "12:30": where a knob points (0..1 over 300 degrees, 7 to 5 o'clock).
[[nodiscard]] std::string clockText(float position);

}  // namespace tormix::surface
