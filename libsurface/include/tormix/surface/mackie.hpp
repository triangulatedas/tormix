#pragma once
// Mackie Control (MCU) protocol as the Behringer X-Touch speaks it in "MC" mode. Numbers
// confirmed on the user's unit (docs/XTOUCH_PLAN.md). Pure: messages in, events out, and
// the messages that make the unit show something.

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "tormix/midi/message.hpp"

namespace tormix::surface::mackie {

// Button notes (channel 1). Per-strip buttons: base + strip (0..7).
namespace note {
inline constexpr int Rec = 0, Solo = 8, Mute = 16, Select = 24, EncoderPush = 32;
inline constexpr int AssignTrack = 40, AssignSend = 41, AssignPan = 42, AssignPlugin = 43, AssignEq = 44, AssignInst = 45;
inline constexpr int BankLeft = 46, BankRight = 47, ChannelLeft = 48, ChannelRight = 49, Flip = 50;
inline constexpr int GlobalView = 51, NameValue = 52, SmpteBeats = 53, F1 = 54;  // F1..F8 = 54..61
inline constexpr int MidiTracks = 62, Inputs = 63, AudioTracks = 64, AudioInst = 65, Aux = 66, Buses = 67, Outputs = 68,
                     User = 69;
inline constexpr int Shift = 70, Option = 71, Control = 72, Alt = 73;
inline constexpr int Read = 74, Write = 75, Trim = 76, Touch = 77, Latch = 78, Group = 79;
inline constexpr int Save = 80, Undo = 81, Cancel = 82, Enter = 83;
inline constexpr int Marker = 84, Nudge = 85, Cycle = 86, Drop = 87, Replace = 88, Click = 89, TransportSolo = 90;
inline constexpr int Rewind = 91, Forward = 92, Stop = 93, Play = 94, Record = 95;
inline constexpr int Up = 96, Down = 97, Left = 98, Right = 99, Zoom = 100, Scrub = 101;
inline constexpr int FaderTouch = 104, MasterTouch = 112;  // touch n = 104 + n; master = 112
// Meanings of buttons that have no Mackie note of their own (a model's remap gives them one).
inline constexpr int PunchIn = 200, PunchOut = 201;
// Lights with no button: the SMPTE and BEATS lights by the time display.
inline constexpr int LedSmpte = 113, LedBeats = 114;
}  // namespace note

inline constexpr int kStrips = 8;
inline constexpr int kMaster = 8;  // fader index of the master fader

struct Event {
  enum class Kind : std::uint8_t {
    Button,   // index = note; down = pressed
    Touch,    // index = fader 0..7, or kMaster; down = touched
    Fader,    // index = fader 0..7, or kMaster; value 0..1
    Encoder,  // index = strip 0..7; delta = steps, + = right
    Jog,      // delta = steps, + = right
  } kind;
  int index = 0;
  bool down = false;
  float value = 0.0f;
  int delta = 0;
  bool operator==(const Event&) const = default;
};

// What a message from the unit means; nullopt for anything else.
std::optional<Event> decode(const midi::Message& m);

// Feedback to the unit.
midi::Message fader(int index, float value);    // motor fader to 0..1 (index 0..7, kMaster)
midi::Message led(int note, bool on);           // a button's LED
midi::Message meter(int strip, float level);    // 0..1 (the unit decays it by itself)
// The encoder's LED ring: `value` 0..1 shown as a dot, or from the centre when `centred`.
midi::Message ring(int strip, float value, bool centred);
midi::Message ringOff(int strip);

// The 7-segment display: the 2-character "assignment" display and the 10-character
// timecode display (a '.' in its text lights the dot of the character before it, as on a
// clock: "0.2.1" takes three digits). Letters show as well as 7 segments allow; `dots` marks characters with
// a dot after them. Index 0 is the leftmost character.
std::vector<midi::Message> assignmentDisplay(std::string_view text, bool dot = false);
std::vector<midi::Message> timecodeDisplay(std::string_view text);
int segmentChar(char c, bool dot = false);  // the value the unit shows `c` for

// Scribble strips: 7 characters per line, two lines per strip.
midi::Message scribble(int strip, bool bottomLine, std::string_view text);
// X-Touch scribble-strip colours (its extension of MC mode), one per strip.
enum class Color : std::uint8_t { Off = 0, Red, Green, Yellow, Blue, Magenta, Cyan, White };
midi::Message scribbleColors(const std::array<Color, kStrips>& colors);
// The nearest scribble colour to an 0xRRGGBB colour.
Color nearestColor(std::uint32_t rgb);

}  // namespace tormix::surface::mackie
