#pragma once
// The X-Touch as a control surface for the app (docs/XTOUCH_PLAN.md). Pure logic: the app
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
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/surface/commands.hpp"
#include "tormix/surface/mackie.hpp"

namespace tormix::surface {

// What the X-Touch's built-in layout does with a button (its Mackie Control note); "" for
// buttons it leaves free. For warnings when a command is learned onto one.
std::string_view xtouchButtonUse(int note);

enum class SurfacePage : std::uint8_t { Inputs, MidiTracks };

// What the 8 encoders do (Encoder Assign buttons). Each page decides what a mode means
// (docs/XTOUCH_PLAN.md); a strip without that control shows "-" and an empty ring.
enum class EncoderMode : std::uint8_t { Pan, Track, Send, Inst, Plugin, Eq };

// One strip as the app shows it.
struct SurfaceStrip {
  std::string id;                  // the app's id: a channel number, a track id
  std::string name;                // top scribble line
  std::string value;               // bottom scribble line
  std::uint32_t color = 0xFFFFFF;  // 0xRRGGBB
  std::optional<float> fader;      // 0..1; nullopt = no fader (it parks at the bottom)
  bool mute = false, solo = false, selected = false;
  // The encoder in the current mode: its ring (0..1; from the centre when centred) and the
  // text for the bottom line. nullopt = this strip has nothing in this mode.
  std::optional<float> knob;
  bool knobCentred = false;
  std::string knobText;
  std::string detail;  // bottom line in "names" mode (NAME/VALUE): a sound, an input's label
  bool operator==(const SurfaceStrip&) const = default;
};

struct SurfaceSnapshot {
  SurfacePage page = SurfacePage::Inputs;
  std::vector<SurfaceStrip> strips;  // all of them; the surface shows 8 from its bank
  std::optional<float> master;       // master fader 0..1
  // The setlist (MIDI performances): names in order, which one is loaded, unsaved changes.
  std::vector<std::string> performances;
  int currentPerformance = -1;
  bool performanceModified = false;
};

// What the user did on the unit, for the app to carry out.
struct SurfaceAction {
  enum class Kind : std::uint8_t {
    Fader,        // strip's fader moved to value
    FaderTouch,   // strip's fader touched (begin an edit)
    FaderRelease, // ... released (end the edit)
    Mute, Solo, Select,  // strip's button pressed (toggle / select)
    Master, MasterTouch, MasterRelease,
    Encoder,      // strip's encoder turned by `delta` steps (+ = right) in `mode`
    EncoderPush,  // strip's encoder pushed, in `mode`
    Command,      // a surface::Command (Flip, Stop, Save ...)
    RecallPerformance,  // performance `delta` (0-based): F1-F8, << >>, jog + ENTER
    RecallScene,        // the mixer's scene `delta` (0-based): Shift + F1-F8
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
  // The page the app shows; with "follow" on (GLOBAL VIEW) the surface shows it too.
  void setAppPage(SurfacePage page) { appPage_ = page; }
  [[nodiscard]] SurfacePage page() const { return follow_ ? appPage_ : page_; }
  [[nodiscard]] bool followsApp() const { return follow_; }
  [[nodiscard]] EncoderMode encoderMode() const { return mode_; }
  [[nodiscard]] bool showsNames() const { return names_; }  // NAME/VALUE

  // A message from the unit. `current` is what the app shows now (the last snapshot is
  // used to find a strip by its position). Page and bank buttons are handled here.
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
  static constexpr double kHandHold = 0.5;  // seconds after the last move or touch

  // First strip shown on the current page, and how many (for the desktop's bracket).
  [[nodiscard]] int bankStart() const { return bank_[pageIndex()]; }
  [[nodiscard]] int shownCount() const;

 private:
  [[nodiscard]] std::size_t pageIndex() const { return page() == SurfacePage::Inputs ? 0 : 1; }
  void moveBank(int by);

  SurfacePage page_ = SurfacePage::Inputs;
  SurfacePage appPage_ = SurfacePage::Inputs;
  bool follow_ = true;
  EncoderMode mode_ = EncoderMode::Pan;
  bool shift_ = false;                // SHIFT held
  bool names_ = false;                // NAME/VALUE: bottom line shows names
  std::optional<int> browse_;         // jog: the performance browsed to (ENTER recalls it)
  double browseUntil_ = 0;            // browsing ends by itself then
  std::array<double, mackie::kStrips> faderValueUntil_{};  // bottom line shows the fader value until then
  std::array<int, 2> bank_{0, 0};
  SurfaceSnapshot last_;  // the last snapshot given to update()
  std::array<bool, mackie::kMaster + 1> touched_{};
  std::array<double, mackie::kMaster + 1> handUntil_{};      // motor off until then
  std::array<std::optional<float>, mackie::kMaster + 1> handAt_{};  // where the hand is / left it
  std::vector<midi::Message> pending_;  // hand positions to send back, ahead of update()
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
  } shown_;
};

}  // namespace tormix::surface
