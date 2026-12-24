#pragma once
// The desktop mixer surface: every device in use has its own session; the mixer view, the
// X-Touch and the keyboard shortcuts work on the focused one. Drawn with Dear ImGui.
//
// App holds the parts (the devices, the MIDI view, the recorder, the control surfaces, the
// controller help, the reels' links, the settings pages with state of their own ...) and the glue between them. Its methods are in a file
// per area: app.cpp (the frame, the layout, the devices), app_toolbar.cpp, app_mixer_page.cpp,
// app_devices_page.cpp, app_settings.cpp, app_surface.cpp,
// app_commands.cpp and app_recorder.cpp.

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/midi/rig_file.hpp"
#include "tormix/midi/rig_transfer.hpp"
#include "tormix/mixer/device_settings.hpp"
#include "tormix/mixer/session.hpp"
#include "tormix/surface/calibration.hpp"
#include "tormix/surface/commands.hpp"
#include "tormix/surface/layout.hpp"
#include "tormix/surface/xtouch.hpp"
#include "cabling.hpp"
#include "calibration_page.hpp"
#include "controller_help.hpp"
#include "controller_screen.hpp"
#include "daw_watch.hpp"
#include "device_set.hpp"
#include "file_dialog.hpp"
#include "key_bindings.hpp"
#include "loopback_sends.hpp"
#include "meter_smoothing.hpp"
#include "recorder_view.hpp"
#include "reel_links.hpp"
#include "rig_transfer_page.hpp"
#include "soft_synths.hpp"
#include "surface_bridge.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

struct ImGuiWindow;  // imgui_internal.h

namespace tormix::desktop {

class MidiView;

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
  void showControllerHelp() { help_.open(); }
  void showSymbols();  // the selected track's symbol grid (screenshots)
  void browseSound();  // the selected track's sound browser (screenshots)
  void selectRecorderTrack(const std::string& name) { recorder_.selectNamed(name); }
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
  enum class WindowRequest { None, FullScreen, Close, Minimize, Maximize };  // Maximize: or restore
  // Tormix's own window buttons at the right end of the toolbar (platform_shell.hpp,
  // kOwnWindowButtons): shown or not (not in full screen), and whether the window is
  // maximised (the middle one then restores). main.cpp sets it every frame.
  void setWindowButtons(bool shown, bool maximized) {
    windowButtons_ = shown;
    windowMaximized_ = maximized;
  }
  WindowRequest takeWindowRequest() { return std::exchange(windowRequest_, WindowRequest::None); }
  void openSysex();
  // The user wants to quit: true when nothing speaks against it. False while firmware is being sent
  // to a device: the window asks first (show it), and takeQuit() is true once they say yes.
  bool mayQuit();
  bool takeQuit() { return std::exchange(quitAnyway_, false); }
  // A device settings file to import: the focused device's settings page asks what it changes.
  void importSettings(const std::filesystem::path& file);
  // Opens a rig file's import window (Settings > General) once MIDI has started.
  void importRigLater(std::filesystem::path file) { rigTransfer_.importRigLater(std::move(file)); }
  void openInstruments();
  void openAddDevice();
  // For a window without a system title bar: is (x, y) (points, window coordinates) on an empty
  // part of the toolbar, where dragging moves the window? From the last frame drawn.
  [[nodiscard]] bool titleBarAt(float x, float y) const;
  // Tormix's own maximise button (points, window coordinates), from the last frame; and how
  // the system's mouse is on it (systemMaximizeButton in platform_shell.hpp).
  [[nodiscard]] bool maximizeButtonAt(float x, float y) const {
    return windowButtons_ && x >= maximizeButton_.x && x < maximizeButton_.z && y >= maximizeButton_.y && y < maximizeButton_.w;
  }
  void setMaximizeButtonState(int state) { maximizeState_ = state; }
  ToolbarBand& toolbarBand() { return toolbarBand_; }  // main.cpp places the window buttons in it
  void unfoldRigSections() { cabling_.unfoldRigSections = true; }  // screenshots: every section of the devices picture

 private:
  // ---- the parts (declared in this order: built and torn down in it) ----
  DeviceSet devices_;  // destroyed after midi_ and the recorder: the sessions outlive them
  bool fixedDevices_ = false;  // devices given on the command line: the list can't change
  std::unique_ptr<MidiView> midi_;
  // After midi_: destroyed first, as it points at midi_'s deck and its hooks reach into it.
  RecorderView recorder_;
  surface::LayoutStore layouts_;
  std::filesystem::path layoutFile_;
  ControllerHelp help_;      // after midi_: it inspects its inputs
  ReelLinks reels_;          // after midi_, devices_ and layouts_
  Cabling cabling_;          // Settings > Devices: the picture of the cables
  CalibrationPage calibration_;   // Settings > Calibration; after midi_
  RigTransferPage rigTransfer_;   // Settings > General: the rig in a file; after midi_
  SurfaceBridge surfaces_;   // the control surfaces
  KeyBindings keys_;         // the keys bound to commands
  MeterSmoothing meters_;    // the meters' fall and peak hold
  LoopbackSends loopbacks_;  // the recorder's USB tracks of other apps, sent to loopbacks
  DawWatch dawWatch_;        // a running DAW takes the controllers and the MIDI routing
  bool dawNotified_ = false;  // the system was told Tormix paused for the DAW (and is told when it quits)
  std::string dawNotifiedName_;

  // ---- app.cpp: the frame, the layout, the devices, floating windows ----
  PageShare share();  // what the pages with their own state work on
  [[nodiscard]] bool midiView() const { return layouts_.view == surface::AppView::Midi; }
  [[nodiscard]] bool recorderView() const { return layouts_.view == surface::AppView::Recorder; }
  [[nodiscard]] MixerSession& session() { return devices_.session(); }  // the focused device's
  [[nodiscard]] const MixerSession& session() const { return devices_.session(); }
  void syncDevices();  // sessions for layouts_.devices
  void applyFocus(std::size_t i);  // a focus request, applied in update()
  void markLayoutDirty();
  // A parameter change on a device; a failure (not connected, refused) shows in the status line.
  bool setParam(MixerSession& s, std::string_view id, ParamValue value);
  bool setParam(std::string_view id, ParamValue value) { return setParam(session(), id, value); }
  // Floating windows open under the toolbar button that opened them.
  void anchorWindow(const bool* flag);  // after drawing the button
  void placeWindow(const bool* flag);   // before the window's Begin
  void liftFloatingWindows();
  std::string status_;
  // The Quantum's mixer mode while its mixer was on: what "Enable mixer" goes back to.
  std::optional<std::size_t> mixerModeOn_;
  // A device's settings page: its settings into a file, and a file's to write to it once the
  // user has seen what they change (drawSettingsTransfer).
  FileDialog exportSettings_, importSettings_;
  std::string transferDevice_;  // the device (its backend id) the open dialog was asked for
  void takeTransferFiles();     // every frame: the files chosen in these
  std::optional<DeviceSettings> importing_;
  std::string importingFile_;
  bool askImport_ = false;
  std::vector<float> outputPeaks_;  // Tormix's own output, per channel, this frame (linear)
  std::pair<std::string, std::string> streamMixerFor_;  // the stream device and device ids it was found for
  // When status_ last changed (ImGui time): a new message shows in every view for a while,
  // since many come from actions that don't belong to the view shown (reel links, slots).
  std::string statusSeen_;
  double statusChangedAt_ = -1e9;
  std::string midiStatusSeen_;  // the MIDI page's own line, and when it last changed
  double midiStatusChangedAt_ = -1e9;
  bool devicesChanged_ = false;  // Settings > Devices changed the list: syncDevices() at the next update()
  bool layoutDirty_ = false;
  std::chrono::steady_clock::time_point layoutChanged_{};
  std::chrono::steady_clock::time_point lastFrame_{};
  WindowRequest windowRequest_ = WindowRequest::None;
  bool showAbout_ = false;
  bool askQuit_ = false, quitAnyway_ = false;  // mayQuit()
  void drawQuitQuestion();
  std::map<const bool*, std::pair<ImVec2, ImVec2>> anchors_;  // flag -> position, pivot
  // The main window (drawn beneath everything) and its draw list, for liftFloatingWindows().
  ImDrawList* mainDrawList_ = nullptr;
  ::ImGuiWindow* mainWindow_ = nullptr;

  // ---- app_toolbar.cpp: the toolbar and the status bar ----
  void drawViewSwitch(Toolbar& tb);
  void drawPageSwitch(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout);
  void drawRightGroup(Toolbar& tb, const DeviceModel* m);
  void drawControllerButtons();  // "Paused for ..." and the controller icon
  [[nodiscard]] float controllerButtonsWidth() const;
  [[nodiscard]] bool dawHolds() const;  // a DAW runs and the user hasn't taken over
  [[nodiscard]] bool pausedForDaw() const;  // ...and Tormix let go of something for it (the toolbar badge)
  void drawStatusBar();
  [[nodiscard]] float windowButtonWidth() const;  // one of the three, in points
  void drawWindowButtons();  // after the toolbar, in the main window
  bool windowButtons_ = false;
  bool windowMaximized_ = false;
  ImVec4 maximizeButton_{};           // last frame: the maximise button (min, max), for the system
  int maximizeState_ = 0;             // the system's mouse on it: 1 hover, 2 pressed
  ToolbarBand toolbarBand_;
  bool popupOpen_ = false;            // last frame: a popup was open (no window drag then)
  std::vector<ImVec4> inFront_;       // last frame: the floating windows' rects (min, max)
  bool helpMenu_ = false;             // the ? button was clicked: open its menu
  bool toolsMenu_ = false;            // the Tools button was clicked
  bool deviceSettings_ = false;       // the gear: the shown device's own settings
  std::string dawOverride_;           // "take over anyway" for this DAW (until it quits)
  bool midiPaused_ = false;           // the MIDI routing is paused while a DAW runs

  // ---- app_mixer_page.cpp: the strips of the focused device ----
  // Options above the strips: the mix on the faders, scenes, the channels shown, the sections.
  void drawToolbar(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout);
  void drawMixMenu(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout);
  void faderMixList(surface::DeviceLayout& layout, const std::vector<const Mix*>& faderMixes);
  void auxChecklist(const DeviceModel& m, surface::DeviceLayout& layout);
  void drawSceneMenu(Toolbar& tb, const DeviceModel& m, surface::DeviceLayout& layout);
  void sceneList(const DeviceModel& m, surface::DeviceLayout& layout);
  void drawNewScene(const DeviceModel& m, surface::DeviceLayout& layout);
  void drawDeleteScene(const DeviceModel& m, surface::DeviceLayout& layout);
  void drawSectionSwitches(Toolbar& tb, surface::DeviceLayout& layout);
  void drawStrips(const DeviceModel& m, surface::DeviceLayout& layout, float height);
  void drawInputStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float height);
  void drawSoftLinkedStrip(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& a, const Channel& b,
                           float height);
  // A strip's lower part: mute, solo, record, the fader and its value. `partner`: the other channel
  // shown in the same strip, linked in the hardware or in software.
  void drawFaderSection(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, const Channel* partner,
                        float w, ImU32 accent, const std::string& blocked);
  // `partner`: the other channel of a hardware-linked pair shown in the same strip.
  void drawPreamp(const Channel& ch, float width, const Channel* partner = nullptr);
  // An analog input with a working preamp (gain, 48V, pad). The Quantum's line inputs have a
  // preamp value that does nothing (preampactive off): they get the trim, as in Universal Control.
  // Tormix's own level on a playback channel of the interface it plays through ("input.N"), if it is one.
  [[nodiscard]] std::optional<float> ownPlaybackLevel(const std::string& meterId) const;
  [[nodiscard]] bool hasPreamp(int number, ChannelKind kind);
  // A trim that works: the Quantum reports one on its ADAT inputs too, but there it does
  // nothing (greyed out in Universal Control); only its analog inputs have one.
  [[nodiscard]] bool hasTrim(int number, ChannelKind kind);
  // Channels fed by another device's outputs (a DeviceLink): that output's level and source.
  void drawLinkMeters(const Channel& ch, const Channel* partner, float width);
  void drawPan(const Channel& ch, float width, bool enabled);
  // The width of a hardware-linked pair (nullopt without pans), and setting it: both pans.
  [[nodiscard]] std::optional<float> stereoWidth(int first, int second) const;
  void setStereoWidth(int first, int second, float width);
  void drawWidth(const Channel& ch, float width, bool enabled);  // hardware-linked pair
  void drawLinkButton(const DeviceModel& m, surface::DeviceLayout& layout, const Channel& ch, float size);
  void drawMixStrip(const DeviceModel& m, surface::DeviceLayout& layout, float height);
  // Send knobs for the active routes (two per row); `firstChannel` is the strip's (first) channel.
  void drawSends(const DeviceModel& m, const surface::DeviceLayout& layout, int firstChannel, float width);
  // The parameters the backend puts on a strip (ParamInfo group "strip:<Section>") whose ids start
  // with `prefix` ("input.3.", "mix.main."), by section. With a layout, an input's soft-linked
  // partner follows.
  void drawStripSections(const DeviceModel& m, const surface::DeviceLayout* layout, const std::string& prefix, float width);
  // Aux master strip ("return") for an active route.
  void drawReturnStrip(surface::DeviceLayout& layout, const Mix& mix, float height);
  [[nodiscard]] std::vector<const Mix*> activeRoutes(const DeviceModel& m, const surface::DeviceLayout& layout) const;
  void drawMonitorStrip(float height);  // main out, mute/dim, speakers, phones (device.* params)
  void drawOutputsSection(float width);
  void drawPlayingMeter(float width);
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
  void drawChannelWindow(const DeviceModel& m, surface::DeviceLayout& layout);
  // The mixer strips in the order shown: the first channel of each (a pair is one strip).
  [[nodiscard]] std::vector<const Channel*> shownStrips(const DeviceModel& m, const surface::DeviceLayout& layout) const;
  void stripSelection(int n);  // at the end of a strip: click to select, the outline
  void markOnSurface();        // at the top of a strip on the controllers' faders: the mark
  [[nodiscard]] ImU32 mixColor(const std::string& mixId) const;
  [[nodiscard]] ImU32 swatchOf(const Mix& mix) const;  // the mix's colour in the menu
  [[nodiscard]] std::optional<std::uint32_t> channelColor(int channel) const;  // 0xRRGGBB set on the device
  // Smoothed meter for a device meter id (fast attack, slow fall, peak hold); nullopt if the device has none.
  std::optional<ui::MeterView> meterView(const std::string& id);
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
  bool showChannels_ = false;     // the Channels window
  bool showNewScene_ = false;     // "Store as a new scene..." was chosen
  bool showDeleteScene_ = false;
  bool openRoutes_ = false;       // a strip asked to open the "Aux mixes" checklist
  std::map<std::string, bool> sectionOpen_;  // strip sections ("input:EQ", "mix:EQ"): open or folded
  struct {
    int frame = -1;
    std::map<std::string, float> last, now;  // "<device>/input:EQ": the tallest strip's, last frame and this one
  } sectionHeights_;
  bool markStrip_ = false;        // the strip being drawn is on the X-Touch
  std::array<char, 64> sceneName_{};               // a new scene's name
  std::array<std::array<char, 32>, 2> nameEdit_{};  // header menu text fields

  // ---- app_devices_page.cpp: the device switcher, Settings > Devices, a device's settings, routing ----
  void drawDeviceSwitcher(Toolbar& tb);
  void drawDevicesPopup();
  void drawInterfaceChoice();  // which interfaces Tormix mixes for
  void drawHardwarePrefs(std::size_t device);
  void drawSettingsTransfer(const DeviceModel& model);
  void exportSettingsTo(const DeviceModel& model, const std::string& path);
  // A device without a mixer (an interface that only routes): a routing matrix, sources
  // (with levels) across, outputs down, a lit cell where they connect. Instead of strips.
  void drawRouterView(const DeviceModel& m, float height);
  struct RouteMatrix;  // what it shows
  void routerFamilies(const RouteMatrix& x);
  void routerSource(RouteMatrix& x, int source);
  void renameSource(const Channel& ch, surface::DeviceLayout& layout);
  bool routerGroup(const RouteMatrix& x, const std::string& g, bool linked);
  void routerLink(const std::vector<const Param*>& ps);
  void routerOutput(RouteMatrix& x, const Param& p, int r);
  void routerCell(RouteMatrix& x, const Param& p, int cur, int r, int source);
  std::vector<audio::SystemDevice> systemDevices_;  // the devices list: every interface that plays, read now and then
  double systemDevicesAt_ = -10.0;
  std::array<char, 32> sourceRename_{};      // a routing source's name being typed
  std::set<std::string> matrixShown_;        // source groups shown besides inputs ("Playback", "Mix")
  std::pair<int, int> matrixHover_{-1, -1};  // row, source of the cell under the mouse last frame

  // ---- app_settings.cpp: the Settings window ----
  void drawPrefsWindow();
  void drawGeneralPrefs();
  void drawControllerPrefs();
  void drawDawPrefs();
  void drawShortcutsTable();
  void stopBinding();  // no command waits for a key or a MIDI message any more
  bool showPrefs_ = false;
  Prefs prefsPage_ = Prefs::General;
  std::string prefsDevice_;       // Prefs::Hardware: whose settings (its backend id: indexes change)
  std::string capturingCommand_;  // shortcuts window: command waiting for a key
  std::string learningCommand_;   // ... command waiting for a MIDI message (learn)
  // A key or MIDI message another command uses already: asked before it moves.
  struct BindingClash {
    std::string command, other;                 // the one being set, the one that has it now
    std::string key;                            // a key ("Cmd+S"), or
    std::optional<midi::MidiTrigger> trigger;  // a MIDI message
  };
  std::optional<BindingClash> clash_;
  void drawBindingClash();

  // ---- app_surface.cpp: what the control surfaces show and what their actions do ----
  void updateSurface();  // a frame on the surfaces, working on the controller's device
  // What the hands on the controllers' faders hold: the values begun, by strip ("" = the master).
  // They end as they began, whatever mix or device is shown when the fader is let go.
  struct Held {
    std::string backend;
    std::vector<std::string> ids;
  };
  std::map<std::string, Held> held_;
  void letGo(const std::string& strip);
  void applySurface(const surface::SurfaceAction& a);
  bool applySurfaceGlobal(const surface::SurfaceAction& a, const DeviceModel* model, surface::DeviceLayout* layout);
  void nudgeAuxLevel(int steps, const DeviceModel& m, const surface::DeviceLayout& layout);
  void recallSceneNumber(int n, const DeviceModel* model, surface::DeviceLayout* layout);
  void surfaceEdit(const surface::SurfaceAction& a, surface::SurfaceAction::Kind k, float v, const std::string& id,
                   const DeviceModel& m, const surface::DeviceLayout& layout);
  void nudge(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
             const std::string& id, float step, float pushTo);
  void applyEncoder(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout);
  void encoderPan(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                  const Channel& channel);
  void encoderTrack(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                    const Channel& channel);
  void encoderSend(const surface::SurfaceAction& a, const DeviceModel& m, const surface::DeviceLayout& layout,
                   const Channel& channel);
  bool applyRecorderSurface(const surface::SurfaceAction& a);  // a strip in the recorder view
  [[nodiscard]] surface::SurfaceSnapshot surfaceSnapshot(const surface::XTouch& unit);
  // What a message from a surface would do, as a card in the controller help.
  void explainSurface(const std::string& port, const surface::XTouch& unit, const midi::Message& msg);
  // The aux mix for Flip and an aux encoder: the one on the faders, the last shown, or the first ticked.
  [[nodiscard]] static std::string auxMix(const DeviceModel& m, const surface::DeviceLayout& layout);
  [[nodiscard]] const Mix* sendAux(const DeviceModel& m, const surface::DeviceLayout& layout);
  NowPlaying mixerScreen();  // the MPC's screen in the mixer view
  std::string sendAux_;      // SEND encoder mode: the aux mix it sends to

  // ---- app_commands.cpp: commands and the mixer's selected channel ----
  // `m`/`layout` are null when no mixer is connected (mixer commands are skipped then).
  void recorderTrack(surface::SurfaceAction::Kind kind);  // mute or solo on the recorder's selected track
  void handleShortcuts(const DeviceModel* m, surface::DeviceLayout* layout);
  void run(surface::Command command, const DeviceModel* m, surface::DeviceLayout* layout);
  // run() by group; false: not one of theirs.
  bool runView(surface::Command command, const DeviceModel* mp, surface::DeviceLayout* lp);
  bool runTransport(surface::Command command);
  void runWind(surface::Command command);
  bool runMixer(surface::Command command, const DeviceModel* mp, surface::DeviceLayout* lp);
  void saveShown(const DeviceModel* mp, surface::DeviceLayout* lp);
  void stepSelected(int by, const DeviceModel* mp, surface::DeviceLayout* lp);
  void toggleSelected(surface::SurfaceAction::Kind kind, const DeviceModel* mp, surface::DeviceLayout* lp);
  // Where the command being run came from: keys and surface buttons can be held (<< >> repeat).
  enum class CommandFrom : std::uint8_t { Other, Keys, Surface };
  CommandFrom commandFrom_ = CommandFrom::Other;
  void showMix(surface::DeviceLayout& layout, const std::string& mixId);  // what the faders control
  int selectedStrip(const DeviceModel& m, const surface::DeviceLayout& layout);
  void stepInput(const DeviceModel& m, const surface::DeviceLayout& layout, int by);
  void toggleSelectedInput(const DeviceModel& m, const surface::DeviceLayout& layout, const char* what);
  // The mixer's selected channel (the first of a pair shown as one strip; 0 = none): clicked,
  // stepped by the track commands, picked by the X-Touch's SELECT, shown on the MPC.
  int selectedInput_ = 0;

  // ---- app_recorder.cpp: the mixer's side of the recorder ----
  // Mixer channels marked to record (audio tracks in the recorder), by "in:<device>:<n>".
  static std::string recordId(const DeviceModel& m, int n);
  void toggleChannelRecord(const DeviceModel& m, const surface::DeviceLayout& layout, int n);
  void recordMenuItem(const DeviceModel& m, const surface::DeviceLayout& layout, int n);
  // A strip's Record button, a third of its width.
  void recordButton(const DeviceModel& m, const surface::DeviceLayout& layout, int n, float width);
  // Where reels are kept: the user's choice, else ~/Music/Tormix (with the real settings
  // folder; another one, e.g. screenshots, keeps its own Reels/).
  [[nodiscard]] std::filesystem::path defaultProjectsFolder() const;
  [[nodiscard]] std::filesystem::path projectsFolder() const;
  std::optional<RecorderView::AudioSide::ChannelMix> channelMix(const std::string& channel);  // the master export
  std::vector<RecorderView::AudioChoice> audioChoices();
  NowPlaying recorderScreen();  // the MPC's screen in the recorder view
};

}  // namespace tormix::desktop
