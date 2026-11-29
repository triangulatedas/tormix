#pragma once
// Per-device surface layout: which channels are visible, custom labels,
// selected mix, and named visibility presets. Shared by the desktop UI, the
// web UI and controller banking. Persisted as JSON (layout.json).

#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/types.hpp"

namespace tormix::surface {

inline constexpr std::string_view kPresetTracking = "Tracking";
inline constexpr std::string_view kPresetMixing = "Mixing";
inline constexpr std::string_view kPresetMinimal = "Minimal";

struct ChannelLayout {
  bool visible = true;
  std::string label;  // override; empty = use the device's label
};

struct DeviceLayout {
  std::string mix = "main";
  bool mergeStereo = true;  // show a linked pair as one strip
  bool colorStrips = false; // tint the whole strip with the channel color, not just its header
  std::string lastAux;      // last aux mix shown on the faders; the "Main/aux" toggle key returns to it
  // Aux mixes in use ("active routes"): shown as send knobs on strips and as return (aux master) strips.
  std::set<std::string> activeRoutes;
  bool showSends = false;
  bool showReturns = false;
  std::string activePreset;
  bool presetModified = false;
  std::map<int, ChannelLayout> channels;           // by channel number
  std::map<std::string, std::set<int>> presets;    // name -> visible channels
  // Software-linked pairs, by their first (odd) channel. Levels in every mix
  // (main, aux and phones sends), mute and solo move together; pan and the
  // preamp (gain/48V/pad) stay per channel, so L/R can be placed or swapped
  // freely. The device itself keeps the two channels unlinked.
  std::set<int> softLinks;

  // Partner of `channel` if its pair is software linked (and not hardware linked).
  [[nodiscard]] std::optional<int> softPartner(const DeviceModel& model, int channel) const;
  void setSoftLink(int channel, bool linked);

  [[nodiscard]] bool isVisible(int channel) const;
  void setVisible(int channel, bool visible);
  // Layout label, else device user label, else hardware label.
  [[nodiscard]] std::string labelFor(const Channel& ch) const;

  // Create the built-in presets (if missing) and, for a fresh layout, apply "Mixing".
  void ensureDefaults(const DeviceModel& model);
  bool applyPreset(std::string_view name);
  void saveActivePreset();
};

// Parameter ids a surface should set when the user changes `paramId`:
// the id itself, plus the partner's matching level/mute/solo for a
// software-linked pair.
[[nodiscard]] std::vector<std::string> linkedTargets(const DeviceLayout& layout, const DeviceModel& model,
                                                     std::string_view paramId);

// Built-in preset contents, derived from the device model.
[[nodiscard]] std::set<int> builtinPreset(std::string_view name, const DeviceModel& model);

// The hardware controller (X-Touch) and how the app shares devices with a DAW.
struct ControllerSettings {
  std::string unit;                     // "" = none, "xtouch" = Behringer X-Touch (Mackie Control mode)
  std::string port = "X-Touch INT";     // its MIDI port (input and output of this name)
  bool enabled = false;                 // the user switched it on
  bool releaseForDaw = true;            // let go of the controller while a DAW is running
  bool pauseMidiForDaw = true;          // pause MIDI routing while a DAW is running
  bool operator==(const ControllerSettings&) const = default;
};

// A Focusrite Scarlett used as an ADAT expander for the mixer (read over USB).
struct ExpanderSettings {
  bool enabled = true;    // look for it and show its levels
  int mixerAdatFirst = 1;  // the mixer's ADAT channel its ADAT out 1 arrives on (1 or 9)
  bool operator==(const ExpanderSettings&) const = default;
};

class LayoutStore {
 public:
  [[nodiscard]] DeviceLayout& forDevice(const std::string& deviceId) { return devices_[deviceId]; }

  // Keyboard shortcuts: command id -> key name (as the surface spells it). Missing = default.
  std::map<std::string, std::string> shortcuts;
  // Which view the desktop app shows: "mixer" or "midi".
  std::string view = "mixer";
  ControllerSettings controller;
  ExpanderSettings expander;

  [[nodiscard]] std::string toJson() const;
  static std::expected<LayoutStore, Error> fromJson(std::string_view text);

  std::expected<void, Error> save(const std::filesystem::path& file) const;
  // Missing file -> empty store (not an error).
  static std::expected<LayoutStore, Error> load(const std::filesystem::path& file);

 private:
  std::map<std::string, DeviceLayout> devices_;
};

}  // namespace tormix::surface
