#pragma once
// Per-device surface layout: which channels are visible, custom labels,
// selected mix, and the channels each of the device's scenes shows. Shared by the desktop UI, the
// web UI and controller banking. Persisted as JSON (layout.json).

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/surface/calibration.hpp"
#include "tormix/mixer/types.hpp"

namespace tormix::surface {

// The desktop app's views, and a device view's pages; saved by these names (appViewName,
// devicePageName), read back with the *From functions (nullopt for an unknown name).
enum class AppView : std::uint8_t { Mixer, Midi, Recorder };
enum class DevicePage : std::uint8_t { Default, Mixer, Routing };
[[nodiscard]] const char* appViewName(AppView v);
[[nodiscard]] std::optional<AppView> appViewFrom(std::string_view name);
[[nodiscard]] const char* devicePageName(DevicePage p);  // "" for Default
[[nodiscard]] std::optional<DevicePage> devicePageFrom(std::string_view name);

struct ChannelLayout {
  bool visible = true;
  std::string label;  // override; empty = use the device's label
};

struct DeviceLayout {
  std::string mix = "main";
  // What the device's view shows when it has both a mixer and routing: the strips or the
  // matrix. Default: routing for an interface without preamps (like the Scarlett 2nd gen),
  // mixer otherwise.
  DevicePage page = DevicePage::Default;
  bool mergeStereo = true;  // show a linked pair as one strip
  bool colorStrips = false; // tint the whole strip with the channel color, not just its header
  std::string lastAux;      // last aux mix shown on the faders; the "Main/aux" toggle key returns to it
  // Aux mixes in use ("active routes"): shown as send knobs on strips and as return (aux master) strips.
  std::set<std::string> activeRoutes;
  bool showSends = false;
  bool showReturns = false;
  // A scene is the device's mix (stored on the device) plus the channels shown (here, by the
  // scene's name). The scene shown now; changed: channels shown or hidden since (unsaved).
  std::string activeScene;
  bool sceneModified = false;
  // "All channels": every channel shown for a moment; changes and recalls nothing. Not saved.
  bool showAll = false;
  std::map<int, ChannelLayout> channels;               // by channel number
  std::map<std::string, std::set<int>> sceneChannels;  // scene name -> channels shown
  // Software-linked pairs, by their first (odd) channel. Levels in every mix
  // (main, aux and phones sends), mute and solo move together; pan and the
  // preamp (gain/48V/pad) stay per channel, so L/R can be placed or swapped
  // freely. The device itself keeps the two channels unlinked.
  std::set<int> softLinks;

  // Partner of `channel` if its pair is software linked (and not hardware linked).
  [[nodiscard]] std::optional<int> softPartner(const DeviceModel& model, int channel) const;
  void setSoftLink(int channel, bool linked);

  // On screen: chosen, or "All channels" is on.
  [[nodiscard]] bool isVisible(int channel) const { return showAll || isChosen(channel); }
  [[nodiscard]] bool isChosen(int channel) const;  // shown by the current scene (or by hand)
  void setVisible(int channel, bool visible);      // the current scene is changed
  [[nodiscard]] std::set<int> chosenChannels(const DeviceModel& model) const;
  // Layout label, else device user label, else hardware label.
  [[nodiscard]] std::string labelFor(const Channel& ch) const;
  // Names for a device's outputs (mixes) kept by Tormix, for devices that can't store names
  // themselves (the Scarlett 2nd gen); by mix id. mixLabelFor: this, else the device's label.
  std::map<std::string, std::string> mixLabels;
  [[nodiscard]] std::string mixLabelFor(const Mix& m) const;

  // Repairs a layout for the device's model (a mix that no longer exists, ...).
  void ensureDefaults(const DeviceModel& model);
  // The scene was recalled: show its channels (every channel when it has none stored yet).
  void sceneRecalled(const std::string& name, const DeviceModel& model);
  // The scene was stored: it keeps the channels chosen now.
  void sceneStored(const std::string& name, const DeviceModel& model);
  void sceneDeleted(const std::string& name);
};

// Parameter ids a surface should set when the user changes `paramId`:
// the id itself, plus the partner's matching level/mute/solo for a
// software-linked pair.
[[nodiscard]] std::vector<std::string> linkedTargets(const DeviceLayout& layout, const DeviceModel& model,
                                                     std::string_view paramId);

// One control surface (an X-Touch, a KeyLab ...): which unit, on which port.
struct SurfaceSettings {
  std::string unit;                     // a SurfaceModel id ("xtouch", "mackie", "keylab-mk2")
  std::string port = "X-Touch INT";     // its MIDI port (input and output of this name)
  bool enabled = true;                  // the user switched it on
  bool operator==(const SurfaceSettings&) const = default;
};

// The control surfaces (any number at once, each on its own port) and how the app shares
// devices with a DAW.
struct ControllerSettings {
  std::vector<SurfaceSettings> surfaces;
  bool releaseForDaw = true;            // let go of the surfaces while a DAW is running
  bool pauseMidiForDaw = true;          // pause MIDI routing while a DAW is running
  bool operator==(const ControllerSettings&) const = default;
};

// One device's outputs feeding another device's inputs, e.g. a Scarlett's ADAT out 1-8
// arriving on the Quantum's ADAT 1-8. The receiving strips show the sending device's level
// and source, and the toolbar warns when a linked output gets nothing.
struct DeviceLink {
  std::string from;                       // backend id of the sending device ("scarlett2")
  std::string fromPrefix = "route.adat.";  // its routing params, numbered from 1
  int count = 8;
  std::string to;                         // backend id of the receiving device ("quantum")
  std::string toFirst = "ADAT 1";         // hardware label of the first receiving input;
                                          // the next ones follow in device order
  bool operator==(const DeviceLink&) const = default;
};

// Gear Tormix can't talk to but that is cabled into a device (an ADAT preamp, a converter):
// named by the user, with its outputs. A link from it has from = "gear:<id>" and fromPrefix =
// the output's name ("ADAT out"); its outputs are numbered 1..count.
struct GearOutput {
  std::string name;  // "ADAT out"
  int count = 8;
  bool operator==(const GearOutput&) const = default;
};
struct OtherGear {
  std::string id;    // "ultragain"
  std::string name;  // "Ultragain"
  std::vector<GearOutput> outputs;
  bool operator==(const OtherGear&) const = default;
};
inline constexpr std::string_view kGearPrefix = "gear:";

class LayoutStore {
 public:
  [[nodiscard]] DeviceLayout& forDevice(const std::string& deviceId) { return devices_[deviceId]; }

  // Keyboard shortcuts: command id -> key name (as the surface spells it). Missing = default.
  std::map<std::string, std::string> shortcuts;
  // Which view the desktop app shows.
  AppView view = AppView::Mixer;
  // The frame rate at the right of the status bar.
  bool showFps = true;
  // Closing the window leaves Tormix running in the menu bar (routing and the controller go on).
  bool keepRunning = true;
  // Where the recorder keeps its reels (projects); "" = the default (~/Music/Tormix).
  std::string projectsFolder;
  // The sends to loopbacks Tormix turned on to record other apps ({device id, send param}).
  std::set<std::pair<std::string, std::string>> loopbackSends;
  ControllerSettings controller;
  // Devices in use, by backend id, in toolbar order; and the one the mixer view shows.
  std::vector<std::string> devices{"quantum", "scarlett2"};
  std::string focus;
  std::vector<DeviceLink> links;
  std::vector<OtherGear> gear;
  [[nodiscard]] const OtherGear* gearFor(std::string_view linkFrom) const;  // for "gear:<id>"; else nullptr
  // The interfaces' input levels, by name ("Studio", "Live"); applied only by hand.
  std::vector<Calibration> calibrations;

  [[nodiscard]] std::string toJson() const;
  static std::expected<LayoutStore, Error> fromJson(std::string_view text);

  std::expected<void, Error> save(const std::filesystem::path& file) const;
  // Missing file -> empty store (not an error).
  static std::expected<LayoutStore, Error> load(const std::filesystem::path& file);

 private:
  std::map<std::string, DeviceLayout> devices_;
};

}  // namespace tormix::surface
