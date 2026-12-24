#pragma once
// The X-Touch as a control surface for the app (docs/CONTROLLERS.md). Pure logic: the app
// hands it a snapshot of what the strips show, and the unit's messages; it returns what the
// app should do, and the messages that make the unit show the snapshot (only what changed).
//
// It owns the surface's own state: which page is on the faders, the bank (first strip
// shown), touched faders. Everything else (levels, mutes, names) belongs to the app.

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/surface/commands.hpp"
#include "tormix/surface/mackie.hpp"

namespace tormix::surface {

// A Mackie Control unit, and what it has beyond the plain protocol (faders, buttons,
// encoders with rings, the text display): the X-Touch's scribble-strip colours and
// 7-segment displays. The surface leaves out what a model doesn't have.
struct SurfaceModel {
  std::string_view id;           // saved in the layout ("xtouch")
  std::string_view name;         // shown ("Behringer X-Touch")
  bool colors = false;           // scribble-strip colours (the X-Touch's extension)
  bool sevenSegment = false;     // timecode and assignment displays
  bool display = true;           // Mackie scribble-strip text
  bool arturiaLcd = false;       // Arturia's 2 x 16 display (its own SysEx, as Arturia's DAW scripts send it)
  bool motors = true;            // motor faders: they are sent the app's levels
  bool rings = true;             // LED rings round the encoders (the KeyLab shows them as its own Pan screen)
  bool touch = true;             // fader touch is reported (and means a hand on the fader)
  bool trackButtons = false;     // Channel < > select the previous/next track (as in Cubase), not move the faders by one
  bool modeButtons = false;      // Left/Right: the previous/next encoder mode (no Encoder Assign buttons)
  bool jogSounds = false;        // the jog wheel browses the selected track's sounds, its push loads one
  bool auxEncoder = false;       // a 9th encoder (CC 24, as the KeyLab sends it): the aux mix's level
  bool meters = true;            // LED level meters on the strips
  // The select buttons also work as F1-F8 (a long press switches; Save, then one, stores):
  // a unit without F keys. `arturiaColors`: their colour tells which (Arturia's SysEx).
  bool selectSlots = false;
  bool arturiaColors = false;
  std::string_view defaultPort;  // its usual port name ("" = choose)
  // Buttons that send another Mackie note than their label says: {sent, meant}; meant -1 =
  // a free button the surface leaves alone (commands can still be learned onto it).
  struct Remap {
    int sent = -1, meant = -1;
  };
  std::array<Remap, 8> remap{};
  // What is printed on buttons whose label isn't the Mackie name of the note they send
  // (the help shows it): {sent, label}.
  struct Label {
    int sent = -1;
    std::string_view label;
  };
  std::array<Label, 12> labels{};
  [[nodiscard]] constexpr std::string_view labelOf(int sent) const {
    for (const auto& l : labels)
      if (l.sent >= 0 && l.sent == sent) return l.label;
    return {};
  }
  [[nodiscard]] constexpr std::optional<int> button(int sent) const {
    for (const auto& r : remap)
      if (r.sent >= 0 && r.sent == sent) return r.meant;
    return sent;
  }
  // The note that lights the button meaning `meant`; nullopt when no button means it (its
  // note belongs to a button with another label).
  [[nodiscard]] constexpr std::optional<int> light(int meant) const {
    for (const auto& r : remap)
      if (r.sent >= 0 && r.meant == meant) return r.sent;
    for (const auto& r : remap)
      if (r.sent >= 0 && r.sent == meant) return std::nullopt;
    return meant;
  }
};
inline constexpr std::array kSurfaceModels{
    SurfaceModel{.id = "xtouch", .name = "Behringer X-Touch", .colors = true, .sevenSegment = true, .defaultPort = "X-Touch INT"},
    SurfaceModel{.id = "mackie", .name = "Mackie Control (any compatible unit)", .sevenSegment = true},
    // The KeyLab in its Cubase DAW mode (checked live 2026-12-01): no motors, a touch note
    // (fader 1's) around every fader step, Save on F1, Punch In on F4 and Punch Out on Drop
    // (the recorder's punch), Metro (the click), Undo,
    // F2, F3, the jog wheel's push on Marker, and the < > below the display on Left/Right.
    SurfaceModel{.id = "keylab-mk2",
                 .name = "Arturia KeyLab mkII (DAW port)",
                 .display = false,
                 .arturiaLcd = true,
                 .motors = false,
                 .rings = false,
                 .touch = false,
                 .trackButtons = true,
                 .modeButtons = true,
                 .jogSounds = true,
                 .auxEncoder = true,
                 .meters = false,
                 .selectSlots = true,
                 .arturiaColors = true,
                 .defaultPort = "KeyLab mkII 88 DAW",
                 .remap = {{{54, 80}, {84, 83}, {55, mackie::note::Click}, {56, -1}, {57, mackie::note::PunchIn}, {87, mackie::note::PunchOut}}},
                 .labels = {{{54, "Save"}, {55, "Metro"}, {56, "Undo"}, {57, "Punch In"}, {87, "Punch Out"},
                             {84, "Jog wheel push"}, {98, "< (below the display)"}, {99, "> (below the display)"},
                             {48, "Prev"}, {49, "Next"}, {46, "Prev (Live lit)"}, {47, "Next (Live lit)"}}}},
};
// The model saved as `id`; nullptr for "" or unknown.
const SurfaceModel* surfaceModel(std::string_view id);

// What the X-Touch's built-in layout does with a button (its Mackie Control note); "" for
// buttons it leaves free. For warnings when a command is learned onto one.
std::string_view xtouchButtonUse(int note);

enum class SurfacePage : std::uint8_t { Inputs, MidiTracks };

// What the 8 encoders do (Encoder Assign buttons). Each page decides what a mode means
// (docs/CONTROLLERS.md, "Encoders"); a strip without that control shows "-" and an empty ring.
enum class EncoderMode : std::uint8_t { Pan, Track, Send, Inst, Plugin, Eq };

// One strip as the app shows it.
struct SurfaceStrip {
  std::string id;                  // the app's id: a channel number, a track id
  std::string name;                // top scribble line
  std::string value;               // bottom scribble line
  std::uint32_t color = 0xFFFFFF;  // 0xRRGGBB
  std::optional<float> fader;      // 0..1; nullopt = no fader (it parks at the bottom)
  bool mute = false, solo = false, selected = false;
  bool record = false;  // marked to record (the strip's REC button)
  bool audio = false;   // an audio track in the recorder: its fader is the playback volume, the encoder only pans
  // The encoder in the current mode: its ring (0..1; from the centre when centred) and the
  // text for the bottom line. nullopt = this strip has nothing in this mode.
  std::optional<float> knob;
  bool knobCentred = false;
  std::string knobText;
  std::string detail;  // bottom line in "names" mode (NAME/VALUE): a sound, an input's label
  float level = 0;     // its meter: linear peak 0..1 (1 = full scale)
  bool operator==(const SurfaceStrip&) const = default;
};

struct SurfaceSnapshot {
  SurfacePage page = SurfacePage::Inputs;
  // What the app shows: lights the view buttons (INPUTS, AUX, MIDI TRACKS, AUDIO TRACKS).
  enum class View : std::uint8_t { Mixer, Aux, Midi, Recorder } view = View::Mixer;
  // F1-F8, as the app says for its view: something there (a scene, a performance), and the
  // one in use (the current performance). Nothing in the recorder.
  std::array<bool, 8> fLit{}, fCurrent{};
  // The selected MIDI track's 8 sound slots (a KeyLab's select buttons in slot mode, in the
  // MIDI view and the recorder): holding a sound, and the one it plays now.
  std::array<bool, 8> slotLit{}, slotCurrent{};
  std::vector<SurfaceStrip> strips;  // all of them; the surface shows 8 from its bank
  std::optional<float> master;       // master fader 0..1
  // The setlist (MIDI performances): names in order, which one is loaded, unsaved changes.
  std::vector<std::string> performances;
  int currentPerformance = -1;
  bool performanceModified = false;
  // The view has changes Save would keep (lights WRITE): the scene in the mixer, the performance in MIDI.
  bool saveLit = false;
  // The selected MIDI track and its sound (">" first while browsing), for a unit whose jog
  // wheel browses sounds.
  std::string soundTrack, soundText;
  // The aux mix (the one Flip shows) and its level, for a unit with an aux encoder.
  std::string auxName, auxValue;
  // The recorder's transport: lights PLAY and REC (blinking while ARMED); `showTime` puts the
  // tape position on the time display instead of the performance.
  struct Transport {
    bool playing = false, recording = false, armed = false, showTime = false;
    double position = 0;  // seconds
    double preRoll = 0;   // seconds to the punch-in, in a pre-roll (shown instead of the position)
    bool loop = false;          // the recorder loops between its markers
    bool click = false;         // the click (metronome) is on
    bool bars = false;          // the reel works in bars: the counter shows bar.beat.16th.tick
    int bar = 1, beat = 1, sixteenth = 1, tick = 0;
    bool jogMovesTape = false;  // the recorder is shown: the jog wheel moves the playhead
    bool operator==(const Transport&) const = default;
  } transport;
};

// What the user did on the unit, for the app to carry out.
struct SurfaceAction {
  enum class Kind : std::uint8_t {
    Fader,        // strip's fader moved to value
    FaderTouch,   // strip's fader touched (begin an edit)
    FaderRelease, // ... released (end the edit)
    Mute, Solo, Select,  // strip's button pressed (toggle / select)
    Record,              // strip's REC button: mark it to record, or not
    Master, MasterTouch, MasterRelease,
    Encoder,      // strip's encoder turned by `delta` steps (+ = right) in `mode`
    EncoderPush,  // strip's encoder pushed, in `mode`
    Command,      // a surface::Command (Flip, Stop, Save ...)
    RecallPerformance,  // performance `delta` (0-based): F1-F8, << >>, jog + ENTER
    RecallScene,        // the mixer's scene `delta` (0-based): Shift + F1-F8
    SoundBrowse,        // the selected track's sound: `delta` steps on (loaded at SoundLoad; `value` 1: at once)
    Scrub,              // the recorder's playhead: `delta` jog clicks; `value` 1 = fine (Shift)
    Zoom,               // the recorder's zoom: `delta` jog clicks (+ = in); `value` 1 = fine (Shift)
    JogMode,            // the recorder's jog wheel switched: `value` 0 playhead, 1 zoom, 2 the selected track's sound
    SoundLoad,
    AuxLevel,           // the aux mix's level: `delta` steps (+ = up)
    RecallSlot,         // the selected track's sound slot `delta` (0-based): a KeyLab's select button in slot mode
    StoreSlot,          // store the selected track's sound in slot `delta` (Save, then the button); the same again clears it
    WindRelease,        // << or >> let go (they repeat while held)
  } kind;
  SurfacePage page = SurfacePage::Inputs;
  std::string strip;
  float value = 0.0f;
  Command command = Command::ToggleMainAux;
  int delta = 0;
  EncoderMode mode = EncoderMode::Pan;
  bool operator==(const SurfaceAction&) const = default;
};

class XTouch {
 public:
  // The unit it drives: what it shows (the X-Touch by default).
  void setModel(const SurfaceModel& m) {
    model_ = m;
    reset();
  }
  [[nodiscard]] const SurfaceModel& model() const { return model_; }
  // The page the app shows: the surface always shows the same one.
  void setAppPage(SurfacePage page) { appPage_ = page; }
  [[nodiscard]] SurfacePage page() const { return appPage_; }
  [[nodiscard]] EncoderMode encoderMode() const { return mode_; }
  [[nodiscard]] bool showsNames() const { return names_; }  // NAME/VALUE
  // The select buttons are the selected track's sound slots (a long press switches; in the
  // MIDI view and the recorder only, each remembering its own).
  [[nodiscard]] bool selectsAreSlots() const;
  [[nodiscard]] bool shiftHeld() const { return shift_; }
  [[nodiscard]] const SurfaceSnapshot& lastSnapshot() const { return last_; }  // as given to update()
  // For the help, on a copy: the app as if it showed view `v` (its F-keys, the jog wheel, and
  // with GLOBAL VIEW on, the faders' page).
  void viewAs(SurfaceSnapshot::View v) {
    using V = SurfaceSnapshot::View;
    last_.view = v;
    last_.transport.jogMovesTape = v == V::Recorder;
    appPage_ = v == V::Mixer || v == V::Aux ? SurfacePage::Inputs : SurfacePage::MidiTracks;
  }
  static std::string_view modeName(EncoderMode m);

  // A message from the unit: what the app should do. A strip is found by its position in
  // the last snapshot given to update(). Page and bank buttons are handled here.
  std::vector<SurfaceAction> handle(const midi::Message& m);

  // Messages that make the unit show `s`: everything after reset(), then only changes.
  std::vector<midi::Message> update(const SurfaceSnapshot& s);
  void reset();  // the unit was (re)connected: send everything again
  // Shown on the 7-segment display for a few seconds after each reset(), e.g. "TOR  0.2.1"
  // (assignment display blank, then the timecode display; see mackie::timecodeDisplay).
  void setGreeting(std::string text) { greeting_ = std::move(text); }
  static constexpr double kGreetingSeconds = 3.0;
  // Messages that leave the unit dark (names, colours, LEDs, rings), before letting go of
  // it; the faders stay where they are. Then reset().
  std::vector<midi::Message> blank();
  // The time now, in seconds (any clock). The unit's motor drives each fader to the last
  // position it was sent (on its own, when a touch ends). So: while a hand moves a fader the
  // app's value isn't sent; the hand's own position is sent back when the touch ends, or as
  // it moves when no touch is reported (a sensor that doesn't see the hand); the app's value
  // is sent again once the fader has been still for a moment.
  void setTime(double seconds) { now_ = seconds; }
  static constexpr double kHandHold = 0.5;     // seconds after the last move or touch
  static constexpr double kLcdInterval = 0.1;  // Arturia's display lags behind a flood: at most 10 a second
  // The KeyLab writes its display itself too (a pedal's value, "Sus Val:0"), unseen here: the
  // same lines again this often.
  static constexpr double kLcdRefresh = 1.5;

  // First strip shown on the current page, and how many (for the desktop's bracket).
  [[nodiscard]] int bankStart() const { return bank_[pageIndex()]; }
  // The first strip shown on each page (inputs, tracks): several controllers bank together.
  [[nodiscard]] const std::array<int, 2>& banks() const { return bank_; }
  void setBanks(const std::array<int, 2>& b) { bank_ = b; }
  [[nodiscard]] int shownCount() const;

 private:
  [[nodiscard]] std::size_t pageIndex() const { return page() == SurfacePage::Inputs ? 0 : 1; }
  void moveBank(int by);
  std::string selectedSeen_;  // the selected strip as of the last update: the bank follows a new one
  void fKey(int i, bool store, std::vector<SurfaceAction>& out) const;
  // handle() by kind; the bool ones say whether the button was theirs.
  [[nodiscard]] const SurfaceStrip* stripAt(int i) const;
  void handleFader(const mackie::Event& e, std::vector<SurfaceAction>& out);
  void handleTouch(const mackie::Event& e, std::vector<SurfaceAction>& out);
  void handleButton(const mackie::Event& e, std::vector<SurfaceAction>& out);
  bool handleSlotButton(const mackie::Event& e, std::vector<SurfaceAction>& out);
  bool handleModeButton(int n, std::vector<SurfaceAction>& out);
  void handleStripButton(int n, std::vector<SurfaceAction>& out) const;
  bool handleTransportButton(int n, std::vector<SurfaceAction>& out) const;
  void handleJog(int delta, std::vector<SurfaceAction>& out);
  // update() by part.
  void followSelection();
  void switchSlots();
  void sendLed(int note, bool on, std::vector<midi::Message>& out);
  void sendFader(int index, std::optional<float> v, std::vector<midi::Message>& out);
  void sendText(int strip, bool bottom, const std::string& t, std::vector<midi::Message>& out);
  void showStrip(int i, const SurfaceStrip* st, std::vector<midi::Message>& out);
  void showMeter(int i, const SurfaceStrip* st, std::vector<midi::Message>& out);
  void showSelectColors(std::vector<midi::Message>& out);
  [[nodiscard]] std::pair<std::string, std::string> lcdLines() const;
  void showLcd(std::vector<midi::Message>& out);
  void showSegments(std::vector<midi::Message>& out);

  SurfaceModel model_ = kSurfaceModels[0];
  SurfacePage appPage_ = SurfacePage::Inputs;
  EncoderMode mode_ = EncoderMode::Pan;
  bool shift_ = false;                // SHIFT held
  bool option_ = false;  // OPTION held: << >> go from marker to marker
  // Select buttons as sound slots (SurfaceModel::selectSlots): on or not in the MIDI view and
  // in the recorder, when each was pressed (a long press switches), whether that press
  // switched already, and Save waiting for a slot.
  std::array<bool, 2> slotMode_{};  // [0] MIDI, [1] recorder
  [[nodiscard]] bool* slotModeHere();  // nullptr in the mixer (no slots there)
  std::array<double, 8> selectDown_{-1, -1, -1, -1, -1, -1, -1, -1};
  std::array<bool, 8> selectSwitched_{};
  double storeUntil_ = 0;
  double slotsUntil_ = 0;  // the display says which they are until then
  double colorNextAt_ = 0;
  double colorRefreshAt_ = 0;  // all colours sent again then (after connecting, then every few seconds)
  static constexpr double kColorRefresh = 2.0;
  static constexpr double kLongPress = 1.0;

 public:
  // The KeyLab's select button colours (0xRRGGBB): tracks, the selected track, slots holding
  // sounds, empty slots. The unit shows few colours and hardly any brightness (checked
  // 2026-12-02): white and dim blue looked alike next to blue; orange shows yellow. So hues
  // tell them apart (the user's choice): tracks green, selected blue, armed to record red,
  // muted yellow; slots yellow, the one in use blue, empty off.
  static constexpr std::uint32_t kRecordColor = 0xFF0000, kMutedColor = 0xFF2000;
  static constexpr std::uint32_t kTrackColor = 0x00FF00, kSelectedColor = 0x0000FF, kSlotColor = 0xFF2000;

 private:
  bool names_ = false;                // NAME/VALUE: bottom line shows names
  // In the recorder, what the jog wheel does: ZOOM switches playhead/zoom; a keyboard's jog
  // push goes round all three (it has no other way to change a sound there).
  enum class Jog : std::uint8_t { Playhead, Zoom, Sound } jog_ = Jog::Playhead;
  std::optional<int> browse_;         // jog: the performance browsed to (ENTER recalls it)
  double browseUntil_ = 0;            // browsing ends by itself then
  std::array<double, mackie::kStrips> faderValueUntil_{};  // bottom line shows the fader value until then
  int focus_ = -1;              // the strip a hand last moved (fader or encoder), for a one-display unit
  bool focusFader_ = false;     // ... by its fader
  double focusUntil_ = 0;
  double lcdNextAt_ = 0;       // Arturia's display: not sooner than this
  double lcdSentAt_ = 0;       // ... when it was last written
  double modeUntil_ = 0;        // the display shows the encoder mode until then
  double jogUntil_ = 0;         // ... the recorder's jog wheel mode (just switched)
  double soundUntil_ = 0;       // ... the selected track's sound
  double auxUntil_ = 0;         // ... the aux mix's level
  std::array<int, 2> bank_{0, 0};
  SurfaceSnapshot last_;  // the last snapshot given to update()
  std::array<bool, mackie::kMaster + 1> touched_{};
  // The strip each hand took hold of: letting go is that strip's, also after the bank or the page changed.
  std::array<std::optional<std::pair<SurfacePage, std::string>>, mackie::kStrips> touchedStrip_{};
  std::array<double, mackie::kMaster + 1> handUntil_{};      // motor off until then
  std::array<std::optional<float>, mackie::kMaster + 1> handAt_{};  // where the hand is / left it
  std::vector<midi::Message> pending_;  // hand positions to send back, ahead of update()
  std::array<int, mackie::kStrips> meterSent_{};      // the last meter step sent to each strip
  std::array<double, mackie::kStrips> meterAgain_{};  // ... sent again by then (the unit lets it fall)
  static constexpr double kMeterRepeat = 0.15;
  std::array<bool, mackie::kMaster + 1> handLeft_{};  // the unit has the hand's position (not the app's)
  double now_ = 0.0;
  std::string greeting_;
  bool greet_ = false;         // greet at the next update(): set by reset()
  double greetUntil_ = -1.0;   // the greeting shows until then

  // What the unit shows now (to send only changes); empty after reset().
  struct Shown {
    std::array<std::optional<int>, mackie::kMaster + 1> fader;
    std::map<int, bool> leds;
    std::array<std::optional<std::string>, mackie::kStrips * 2> text;
    std::array<std::optional<int>, mackie::kStrips> ring;  // CC value sent
    std::array<std::optional<int>, 12> segments;           // 7-segment display: 2 assignment + 10 timecode
    std::optional<std::array<mackie::Color, mackie::kStrips>> colors;
    std::optional<std::pair<std::string, std::string>> lcd;
    std::array<std::optional<std::uint32_t>, 8> selectColor;  // Arturia: the colour sent
  } shown_;
};

}  // namespace tormix::surface
