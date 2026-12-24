#pragma once
// Finds the notes in a recording (docs/RECORDER.md, "Notes from audio"): what was played, as
// keys with a start, an end and a velocity. Two ways, for two kinds of recording:
// - One: one note at a time (voice, bass, a lead). The pitch is followed by its period (YIN)
//   and the likeliest run of notes through it is chosen, so vibrato and slides into a note
//   stay one note.
// - Many: chords (piano, guitar, keys). Each moment's spectrum is explained as a sum of notes,
//   each a row of partials whose strengths are learned from the recording itself.
// Pitches are relative to the recording's own tuning (an instrument 30 cents flat still gives
// the keys played). Drums and full mixes have no answer here. Any thread; takes seconds for
// minutes of sound. Tested.

#include <cstdint>
#include <stop_token>
#include <vector>

#include "tormix/audio/audio_tape.hpp"

namespace tormix::audio {

// How far a note's pitch is from its key at a time, in keys (0.5: 50 cents up), against the
// recording's tuning. It holds until the next one.
struct NoteBend {
  double time = 0;  // seconds, as the note's
  double keys = 0;
  bool operator==(const NoteBend&) const = default;
};

struct FoundNote {
  double start = 0, end = 0;    // seconds from the sound's first sample
  int key = 60, velocity = 100;  // velocity: from the note's level against the loudest ones
  std::vector<NoteBend> bend{};  // Voices::One: slides and vibrato, the first at `start`
  bool operator==(const FoundNote&) const = default;
};

enum class Voices : std::uint8_t { One, Many };

// The notes from `from` to `to` (seconds in the sound), by start, then key. Empty when there
// are none, or when `stop` is asked for.
[[nodiscard]] std::vector<FoundNote> findNotes(const Sound& sound, Voices voices, double from, double to,
                                               std::stop_token stop = {});

}  // namespace tormix::audio
