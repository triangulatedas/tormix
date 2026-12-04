#pragma once
// The desktop mixer surface: every device in use has its own session; the mixer view, the
// X-Touch and the keyboard shortcuts work on the focused one. Drawn with Dear ImGui.

#include <chrono>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <vector>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <span>
#include <string>

#include "tormix/midi/rig_file.hpp"
#include "tormix/mixer/session.hpp"
#include "tormix/surface/commands.hpp"
#include "tormix/surface/help.hpp"
#include "tormix/surface/layout.hpp"
#include "tormix/surface/xtouch.hpp"
#include "controller_screen.hpp"
#include "daw_watch.hpp"
#include "recorder_view.hpp"
#include "soft_synths.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

struct ImGuiWindow;  // imgui_internal.h

namespace tormix::desktop {

class MidiView;
class XTouchLink;

class App {
 public:
  // `backends`: backend ids to use; empty = the devices chosen in the layout (and the
  // switcher can change them). Given ones are fixed for this run (tests, screenshots).
  App(std::vector<std::string> backends, BackendOptions options, std::filesystem::path layoutFile,
      std::filesystem::path rigFile, bool midi = true);
  ~App();

  void update();  // apply backend events, autosave layout
  void draw();    // one ImGui frame
  void saveLayout();

  [[nodiscard]] std::string windowTitle() const;
  void setView(surface::AppView view) { layouts_.view = view; }
  void openAbout() { showAbout_ = true; }
  void showControllerHelp() { openControllerHelp(); }
  void openExport(const std::string& kind = {}) { recorder_.openExport(kind); }
  void openProject(const std::string& page) { recorder_.openProject(page); }
  // Settings, in one window (⌘,): its pages.
  enum class Prefs { General, Devices, Hardware, Midi, Audio, Calibration, Controller, Daw, Shortcuts };
  void openPrefs(Prefs page) {
    showPrefs_ = true;
    prefsPage_ = page;
  }
  // Closing the window leaves Tormix running in the menu bar.
  [[nodiscard]] bool keepRunning() const { return layouts_.keepRunning; }
  // Commands for the window itself, done by the main loop (it owns the window).
  enum class WindowRequest { None, FullScreen, Close };
  WindowRequest takeWindowRequest() { return std::exchange(windowRequest_, WindowRequest::None); }
  void openSysex();
  void openInstruments();
  void openAddDevice();
  // For a window without a system title bar: is (x, y) (points, window coordinates) on an empty
  // part of the toolbar, where dragging moves the window? From the last frame drawn.
  [[nodiscard]] bool titleBarAt(float x, float y) const;
  ToolbarBand& toolbarBand() { return toolbarBand_; }  // main.cpp places the window buttons in it

 private:
  [[nodiscard]] bool midiView() const { return layouts_.view == surface::AppView::Midi; }
  [[nodiscard]] bool recorderView() const { return layouts_.view == surface::AppView::Recorder; }
  void drawViewSwitch(Toolbar& tb);
  void drawOutputsSection(float width);
  void drawPageSwitch(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout);
  void drawToolbar(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout);
  void drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height);
  void drawInputStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float height);
  void drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                           float height);
  // `partner`: the other channel of a hardware-linked pair shown in the same strip.
  void drawPreamp(const Channel& ch, float width, const Channel* partner = nullptr);
  // An analog input with a working preamp (gain, 48V, pad). The Quantum's line inputs have a
  // preamp value that does nothing (preampactive off): they get the trim, as in Universal Control.
  [[nodiscard]] bool hasPreamp(int number, ChannelKind kind);
  // A trim that works: the Quantum reports one on its ADAT inputs too, but there it does
  // nothing (greyed out in Universal Control); only its analog inputs have one.
  [[nodiscard]] bool hasTrim(int number, ChannelKind kind);
  // Channels fed by another device's outputs (a DeviceLink): that output's level and source.
  void drawLinkMeters(const Channel& ch, const Channel* partner, float width);
  void drawPan(const Channel& ch, float width, bool enabled);
  void drawWidth(const Channel& ch, float width, bool enabled);  // hardware-linked pair
  void drawLinkButton(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float size);
  void drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height);
  // Send knobs for the active routes (two per row); `firstChannel` is the strip's (first) channel.
  void drawSends(const DeviceModel& m, const surface::DeviceLayout& layout, int firstChannel, float width);
  // Aux master strip ("return") for an active route.
  void drawReturnStrip(surface::DeviceLayout& layout, const Mix& mix, float height);
  [[nodiscard]] std::vector<const Mix*> activeRoutes(const DeviceModel& m, const surface::DeviceLayout& layout) const;

  void drawMonitorStrip(float height);  // main out, mute/dim, speakers, phones (device.* params)

  // A scene: the device's mix (on the device) and the channels shown (in the layout).
  void recallScene(const DeviceModel& m, surface::DeviceLayout& layout, const std::string& name);
  void storeScene(const DeviceModel& m, surface::DeviceLayout& layout, const std::string& name);
  // Right-click on a strip header: rename on the device and pick its color.
  // `nameIds` are the name params to edit (two for a stereo pair), `colorIds` get the same color.
  // `extra`: more items at the end of the menu (e.g. the channel's Record mark).
  void headerMenu(const char* popupId, ImVec2 headerPos, float width, const std::string& title,
                  const std::vector<std::string>& nameIds, const std::vector<std::string>& colorIds,
                  const std::function<void()>& extra = {});
  void enumCombo(const std::string& id, float width);
  void volumeKnob(const std::string& id, const char* label, float width);
  // `m`/`layout` are null when no mixer is connected (mixer commands are skipped then).
  void handleShortcuts(const DeviceModel* m, surface::DeviceLayout* layout);
  // The bound keys parsed once: rebuilt when the bindings change, not every frame.
  struct Chord {
    surface::Command command;
    ImGuiKey key = ImGuiKey_None;
    bool cmd = false, ctrl = false, opt = false, shift = false;
  };
  std::vector<Chord> chords_;
  std::optional<decltype(surface::LayoutStore::shortcuts)> chordsFrom_;  // the bindings chords_ was parsed from
  void run(surface::Command command, const DeviceModel* m, surface::DeviceLayout* layout);
  [[nodiscard]] ImU32 mixColor(const std::string& mixId) const;
  [[nodiscard]] std::string keyFor(const surface::CommandInfo& info) const;  // bound key name, "" = none
  void drawChannelWindow(const DeviceModel& m, surface::DeviceLayout& layout);
  // The mixer strips in the order shown: the first channel of each (a pair is one strip).
  [[nodiscard]] std::vector<const Channel*> shownStrips(const DeviceModel& m, const surface::DeviceLayout& layout) const;
  // X-Touch: messages from it, its feedback, and the strips it shows.
  void updateSurface();
  void applySurface(const surface::SurfaceAction& a);
  [[nodiscard]] surface::SurfaceSnapshot surfaceSnapshot(const surface::XTouch& unit);
  // The aux mix for Flip and an aux encoder: the one on the faders, the last shown, or the first ticked.
  [[nodiscard]] static std::string auxMix(const DeviceModel& m, const surface::DeviceLayout& layout);
  void markOnSurface();
  // The mixer's selected channel (the first of a pair shown as one strip; 0 = none): clicked,
  // stepped by the track commands, picked by the X-Touch's SELECT, shown on the MPC.
  int selectedInput_ = 0;
  std::chrono::steady_clock::time_point lastFrame_{};
  void stripSelection(int n);  // at the end of a strip: click to select, the outline
  int selectedStrip(const DeviceModel& m, const surface::DeviceLayout& layout);
  void stepInput(const DeviceModel& m, const surface::DeviceLayout& layout, int by);
  void toggleSelectedInput(const DeviceModel& m, const surface::DeviceLayout& layout, const char* what);
  NowPlaying mixerScreen();
  NowPlaying recorderScreen();
  // Mixer channels marked to record (audio tracks in the recorder), by "in:<device>:<n>".
  static std::string recordId(const DeviceModel& m, int n);
  void toggleChannelRecord(const DeviceModel& m, const surface::DeviceLayout& layout, int n);
  void recordMenuItem(const DeviceModel& m, const surface::DeviceLayout& layout, int n);
  // Where reels are kept: the user's choice, else ~/Music/Tormix (with the real settings
  // folder; another one, e.g. screenshots, keeps its own Reels/).
  [[nodiscard]] std::filesystem::path defaultProjectsFolder() const;
  [[nodiscard]] std::filesystem::path projectsFolder() const;
  std::optional<RecorderView::AudioSide::ChannelMix> channelMix(const std::string& channel);  // the master export
  std::vector<RecorderView::AudioChoice> audioChoices();
  bool applyRecorderSurface(const surface::SurfaceAction& a);  // a strip in the recorder view
  void recordButton(const DeviceModel& m, const surface::DeviceLayout& layout, int n, float width);  // inside a strip's child window: the "on the X-Touch" bar
  void drawStatusBar();
  [[nodiscard]] std::optional<std::uint32_t> channelColor(int channel) const;  // 0xRRGGBB set on the device
  // Smoothed meter for a device meter id (fast attack, slow fall, peak hold); nullopt if the device has none.
  std::optional<ui::MeterView> meterView(const std::string& id);
  ui::MeterView smoothMeter(const std::string& key, float linear);  // same smoothing, any level source
  std::vector<ui::MeterView> meterViews(std::span<const std::string> ids);
  // A strip's fader for `levelId`: the height left above its value line (`valueH`), the
  // meters of `meterIds` beside it. nullopt (nothing drawn) when the device has no such level.
  struct StripFader {
    const Param* param;
    float value;
    bool changed;
  };
  std::optional<StripFader> stripFader(const char* id, const std::string& levelId, float w, float valueH, ImU32 accent,
                                       std::span<const std::string> meterIds, bool disabled = false, bool record = false);
  // A mix bus's fader (mix strip, return strips): "<base>.level", its L/R meters and value line.
  void busFader(const char* id, const std::string& base, float w, ImU32 accent);

  // Widget helpers that wire ImGui items to the session with edit ownership.
  void floatControl(const std::string& id, bool changed, float value);
  void floatControl(std::span<const std::string> ids, bool changed, float value);  // the same value into each
  // The toggle for `id` (empty room when the device has none); `icon` is drawn instead of the
  // label (mute, solo) when given. True when clicked; *wasOn = its state.
  bool toggleWidget(const std::string& id, const char* label, float width, unsigned int color,
                    std::optional<ui::Icon> icon, bool* wasOn);
  // toggleWidget that sets the parameter when clicked.
  void toggleControl(const std::string& id, const char* label, float width, unsigned int color,
                     std::optional<ui::Icon> icon = std::nullopt);
  // Same, but also drives the software-linked partner (see surface::linkedTargets).
  void linkedFloat(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, bool changed,
                   float value);
  void linkedToggle(const DeviceModel& m, const surface::DeviceLayout& layout, const std::string& id, const char* label,
                    float width, unsigned int color, std::optional<ui::Icon> icon = std::nullopt);
  void markLayoutDirty();
  // A parameter change on a device; a failure (not connected, refused) shows in the status line.
  bool setParam(MixerSession& s, std::string_view id, ParamValue value);
  bool setParam(std::string_view id, ParamValue value) { return setParam(session(), id, value); }
  // The audio interface for software instruments: its USB pairs from the mixer model.
  [[nodiscard]] AudioTarget audioTarget() const;
  void drawPrefsWindow();
  void drawGeneralPrefs();
  void drawControllerPrefs();
  void drawDawPrefs();
  void drawShortcutsTable();
  // Settings > Calibration (calibration_page.cpp): the interface's input levels by name.
  void drawCalibrationPrefs();
  void stepCalibrationJob();  // apply to scenes, a step per frame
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
  bool showPrefs_ = false;
  WindowRequest windowRequest_ = WindowRequest::None;
  bool deviceSettings_ = false;  // the toolbar's gear: the shown device's own settings
  Prefs prefsPage_ = Prefs::General;
  std::string prefsDevice_;  // Prefs::Hardware: whose settings (its backend id: indexes change)
  void drawHardwarePrefs(std::size_t device);
  void drawAddGear();  // "+ Other gear..." under Devices
  std::array<char, 48> gearName_{};
  int gearOutput_ = 0, gearCount_ = 8;
  std::string gearEditing_;
  std::optional<std::pair<std::string, std::string>> cableDrag_;  // a cable being drawn: backend, output prefix
  std::size_t cableEditing_ = 0;                                  // the cable whose menu is open
  std::array<char, 32> sourceRename_{};                           // a routing source's name being typed
  std::set<std::string> openRigSections_;  // "backend/Inputs" ... folded out in the devices picture
 public:
  bool unfoldRigSections = false;  // screenshots: every section open
 private:
  std::map<std::string, std::array<char, 48>> rigNameBufs_;  // their name fields, by "backend/port"
  // Floating windows open under the toolbar button that opened them.
  void anchorWindow(const bool* flag);  // after drawing the button
  void placeWindow(const bool* flag);   // before the window's Begin
  std::map<const bool*, std::pair<ImVec2, ImVec2>> anchors_;  // flag -> position, pivot

  // ---- devices ----
  struct Device {
    std::string backend;  // registry id
    std::unique_ptr<MixerSession> session;
    bool wasConnected = false;  // lost = was connected, isn't now
  };
  std::vector<Device> devices_;
  std::size_t focus_ = 0;
  BackendOptions backendOptions_;
  bool fixedDevices_ = false;
  std::set<std::string> prepared_;  // device ids whose layout defaults were ensured
  // The device the X-Touch controls: the one on screen if it has a mixer, else the last one
  // that had (a routing-only interface has nothing for faders).
  std::string surfaceDevice_;  // its backend id (indexes change when the device list does)
  std::size_t controllerDevice();
  [[nodiscard]] std::optional<std::size_t> deviceIndex(std::string_view backend) const;
  [[nodiscard]] MixerSession& session() { return *devices_[focus_].session; }
  [[nodiscard]] const MixerSession& session() const { return *devices_[focus_].session; }
  // The session of the device on this backend (nullptr: none).
  [[nodiscard]] const MixerSession* sessionFor(std::string_view backend) const;
  [[nodiscard]] MixerSession* sessionFor(std::string_view backend);
  // The session of the first connected device whose model `match`es; with this model id; the
  // first one with scenes (links).
  [[nodiscard]] MixerSession* sessionWhere(const std::function<bool(const DeviceModel&)>& match);
  [[nodiscard]] MixerSession* sessionOf(const std::string& modelId);
  [[nodiscard]] MixerSession* sceneSession();
  // Links (docs/SCENES_PLAN.md): a reel notes what it is recorded with; opening it loads the
  // performance and, when something changed since, asks: as recorded, or as now.
  void noteRecordedWith(const std::filesystem::path& reelDir);
  void openedReel(const std::filesystem::path& reelDir);
  void drawReelLink();
  [[nodiscard]] std::vector<std::string> reelChanges(const midi::RecordedWith& w);
  void applyRecorded(const std::filesystem::path& reelDir, const midi::RecordedWith& w);
  struct ReelLink {
    std::filesystem::path dir;
    midi::RecordedWith with;
    double checkAt = 0;  // ImGui time: compare then (the performance and its scene have loaded)
    std::vector<std::string> changes;
    bool ask = false;
  };
  std::optional<ReelLink> reelLink_;
  [[nodiscard]] std::string deviceName(const Device& d) const;  // model name, else the backend's short name
  void syncDevices();  // sessions for layouts_.devices
  bool devicesChanged_ = false;  // Settings > Devices changed the list: syncDevices() at the next update()
  // The recorder's USB tracks of other apps: each sent to a free loopback of its interface
  // (pre-fader, 0 dB), which is recorded like an input. Sends no longer needed are turned off.
  void connectLoopbacks();
  // A MIDI track's meter on a controller: lit for a moment whenever it plays something.
  float midiMeter(const std::string& track);
  std::map<std::string, std::pair<std::uint32_t, double>> midiSeen_;  // activity count, when it last changed
  std::set<std::pair<std::string, std::string>> loopbackSends_;  // {device id, send param} turned on by Tormix
  void focusDevice(std::size_t i);
  void applyFocus(std::size_t i);  // focusDevice's request, applied in update()
  static constexpr std::size_t kNextDevice = ~std::size_t{0};
  std::optional<std::size_t> focusRequest_;  // a device (or kNextDevice) to focus at the next update()
  // session() reads the focused device: points it at another one for a scope, and back.
  struct FocusOn {
    std::size_t& focus;
    std::size_t was;
    FocusOn(std::size_t& f, std::size_t to) : focus(f), was(std::exchange(f, to)) {}
    ~FocusOn() { focus = was; }
    FocusOn(const FocusOn&) = delete;
    FocusOn& operator=(const FocusOn&) = delete;
  };
  void drawDeviceSwitcher(Toolbar& tb);
  void drawDevicesPopup();
  std::vector<audio::SystemDevice> systemDevices_;  // the devices list's plain interfaces, read now and then
  double systemDevicesAt_ = -10.0;
  void drawRightGroup(Toolbar& tb, const DeviceModel* m);
  // Problems worth a glance (lost device, clock, a linked output fed nothing); first = shown.
  [[nodiscard]] std::vector<std::string> deviceProblems() const;
  struct LinkedSource {
    const MixerSession* session = nullptr;
    std::string paramId;  // the sending device's routing param ("route.adat.3")
    std::string device;   // its name
  };
  [[nodiscard]] std::optional<LinkedSource> linkedSource(const Channel& ch) const;
  // Where the focused device's routing param arrives over a link: {device short name, channel}.
  struct Arrival {
    std::string device;
    std::string label;     // the channel's name there
    std::string hardware;  // its hardware label
  };
  [[nodiscard]] std::optional<Arrival> linkArrival(const std::string& paramId);
  // A device without a mixer (an interface that only routes): a routing matrix, sources
  // (with levels) across, outputs down, a lit cell where they connect. Instead of strips.
  void drawRouterView(const DeviceModel& m, float height);
  std::set<std::string> matrixShown_;        // source groups shown besides inputs ("Playback", "Mix")
  std::pair<int, int> matrixHover_{-1, -1};  // row, source of the cell under the mouse last frame
  std::unique_ptr<MidiView> midi_;
  // After midi_: destroyed first, as it points at midi_'s deck and its hooks reach into it.
  RecorderView recorder_;
  surface::LayoutStore layouts_;
  std::filesystem::path layoutFile_;
  bool layoutDirty_ = false;
  std::chrono::steady_clock::time_point layoutChanged_{};
  bool showChannels_ = false;
  bool showNewScene_ = false;     // "Store as a new scene..." was chosen
  bool showDeleteScene_ = false;
  bool showAbout_ = false;
  // The main window (drawn beneath everything) and its draw list, for liftFloatingWindows().
  ImDrawList* mainDrawList_ = nullptr;
  ::ImGuiWindow* mainWindow_ = nullptr;
  void liftFloatingWindows();
  ToolbarBand toolbarBand_;
  bool toolbarEmptyHovered_ = false;  // last frame: mouse over the toolbar band, on no control
  bool helpMenu_ = false;  // the ? button was clicked: open its menu
  bool toolsMenu_ = false;  // the Tools button was clicked
  bool openRoutes_ = false;  // a strip asked to open the "Aux mixes" checklist
  void showMix(surface::DeviceLayout& layout, const std::string& mixId);  // what the faders control
  std::array<char, 64> sceneName_{};  // a new scene's name
  std::array<std::array<char, 32>, 2> nameEdit_{};  // header menu text fields
  // The controller help (docs/CONTROLLER_HELP_PLAN.md): press a control, see what it does.
  // While it is open, controllers and keys only explain.
  struct HelpCard {
    ui::Icon icon = ui::Icon::Controller;
    std::string device, control;  // "X-Touch", "RECORD"
    std::string title, text;      // what it does
    std::string other;            // with Shift
    std::vector<surface::SurfaceHelp::InView> views;  // where it differs by view: each, the open one first
    std::string keys;             // the computer key for the same ("Shift + R")
    std::string source;           // "built-in", "learned", "plays", "free" ...
  };
  bool helpOpen_ = false, helpOpenNow_ = false;
  std::vector<HelpCard> helpCards_;  // newest last
  int helpShown_ = -1;               // the card shown (-1: the newest)
  void openControllerHelp();
  void closeControllerHelp();
  void controllerHelpKeys();  // first thing in a frame while it is open: the keys are its own
  void drawControllerHelp();
  void addHelpCard(HelpCard card);
  [[nodiscard]] std::string keyTextFor(std::optional<surface::Command> c) const;
  std::string capturingCommand_;     // shortcuts window: command waiting for a key
  std::string learningCommand_;      // ... command waiting for a MIDI message (learn)
  std::string status_;
  struct MeterState {
    float db = -120.0f;
    float peakDb = -120.0f;
    double peakAt = 0.0;  // ImGui time of the last peak
  };
  std::map<std::string, MeterState, std::less<>> meters_;
  // The control surfaces, one per entry in the controller settings, each with its own ports,
  // bank, page and modes. They share the transport and what they control.
  struct Surface {
    std::unique_ptr<XTouchLink> link;
    surface::XTouch unit;
  };
  std::vector<std::unique_ptr<Surface>> surfaces_;
  bool midiAllowed_ = true;
  std::unique_ptr<XTouchLink> portProbe_;  // never opened: lists the ports a surface can use
  std::vector<std::pair<int, int>> surfaceRanges_;  // mixer strips on the surfaces: first, count
  [[nodiscard]] bool anySurfaceConnected() const;
  [[nodiscard]] std::vector<std::string> connectedSurfaceUnits() const;
  void syncSurfaces();  // one surface per setting; ports and models follow the settings
  bool markStrip_ = false;                   // the strip being drawn is on the X-Touch
  std::string sendAux_;                      // SEND encoder mode: the aux mix it sends to
  // Controller and DAW: who has the devices.
  DawWatch dawWatch_;
  std::string dawOverride_;                  // "take over anyway" for this DAW (until it quits)
  bool midiPaused_ = false;
  [[nodiscard]] bool dawHolds() const;      // a DAW runs and the user hasn't taken over

  void drawControllerButtons();             // toolbar: "Paused for ..." and the controller icon
  [[nodiscard]] float controllerButtonsWidth() const;
  [[nodiscard]] const Mix* sendAux(const DeviceModel& m, const surface::DeviceLayout& layout);
};

}  // namespace tormix::desktop
