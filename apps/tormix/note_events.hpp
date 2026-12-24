#pragma once
// Notes found in a recording (libaudio's find_notes.hpp) as what a MIDI track plays. Pure, tested.

#include <vector>

#include "tormix/audio/find_notes.hpp"
#include "tormix/midi/tape.hpp"

namespace tormix::desktop {

// The keys an instrument bends each way with the wheel all the way: what MIDI instruments do
// unless they are set otherwise.
inline constexpr double kBendKeys = 2.0;

// The notes (times from the take's start) on a MIDI channel; with `bend`, their pitch as pitch
// bend too, for an instrument that bends kBendKeys. A note's bend is in place before it starts
// and stays while it rings out; the wheel is back at rest before the take ends, at `length`.
std::vector<midi::TapeEvent> noteEvents(const std::vector<audio::FoundNote>& notes, int channel, bool bend, double length);

}  // namespace tormix::desktop
