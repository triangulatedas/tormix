#pragma once
// MIDI clock out (docs/RECORDER.md, "Tempo and the click"): the tape's tempo as MIDI clock, so a drum
// machine or sequencer follows the tape. Pure logic: the caller passes the tape's state every
// millisecond or so and sends what comes out. Tested.
//
// - 24 clocks (F8) a quarter note on the reel's tempo map, whenever the tape runs (also in a
//   pre-roll before 0:00), so devices lock to the tempo.
// - Bar 1 (0:00) is the song's start: reaching it sends Start (FA) just before its clock.
// - Started after bar 1: Song Position (F2, in 16ths) at once, then Continue (FB) on the next
//   16th, just before its clock.
// - The tape stopping: Stop (FC). A jump (locate, a loop going round) while running: Stop,
//   the new position, and Continue on its next 16th. The same when a tempo change puts the tape
//   at another place in the bars.

#include <string>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/midi/tape.hpp"

namespace tormix::midi {

class MidiClock {
 public:
  void update(bool playing, double position, const TapeTempo& tempo, std::vector<Message>& out);

 private:
  enum class State { Stopped, Waiting, Running } state_ = State::Stopped;
  long nextPulse_ = 0;   // the next clock to send (counted from bar 1)
  long startPulse_ = 0;  // Waiting: where Start/Continue goes
  bool fromTop_ = false;  // Waiting: Start (bar 1) rather than Continue
  double last_ = 0;
  TapeTempo grid_;  // the tempo map the clocks were counted on
  void begin(double at, std::vector<Message>& out);
};

// The click as MIDI notes (TapeTempo::clickTrack): a note on every beat (beat 1 its own note,
// the others a quarter softer), 50 ms long, on channel 10 (the track's own output channel
// when it has one), to the track's module. Pure logic, like MidiClock.
class MidiClick {
 public:
  // `running`: the click sounds now; `position`: the time on the tape's grid; `now`: the
  // wall clock (for the notes' ends); `started`: where the tape started moving (a beat there
  // still clicks when the first update comes a little later).
  void update(bool running, double position, double now, const TapeTempo& tempo, std::vector<TapeOut>& out,
              double started = -1);

 private:
  bool running_ = false;
  long lastBeat_ = 0;
  double last_ = 0;
  std::string track_;  // where the sounding note went
  int held_ = -1;      // the sounding note
  double offAt_ = 0;
  void release(std::vector<TapeOut>& out);
};

// The General MIDI drum sound on `note` ("Hi Wood Block"); empty outside 35..81.
const char* gmDrumName(int note);

}  // namespace tormix::midi
