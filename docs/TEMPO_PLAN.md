# Tempo, metronome and MIDI clock (agreed 2026-12-02)

> Superseded in part by docs/PROJECT_PLAN.md: no bar offset (bar 1 is at 0:00), tempo
> markers, and tempo, time signature and click set in the project settings window.

The user's words: a "suggestive" tempo and time signature, as on a tape recorder with a click:
"the tempo and metronome does not change anything in the track, it is just an audible /
visual indication to the user, but still it should send MIDI clock out so external equipment
can follow."

## The model

- Every reel has a **tempo** (BPM, 20-300, one decimal) and a **time signature** (2/4 .. 12/8),
  default 120 BPM 4/4, and a **bar offset**: the tape time of bar 1 (default 0:00). Saved in
  reel.json. One tempo for the whole reel (no tempo changes).
- ~~Recordings stay in seconds~~: since 2026-12-04 MIDI takes follow a tempo change (see
  PROJECT_PLAN.md); audio stays in seconds.
- Nothing is quantized.

## What uses it

1. **Exports:** the MIDI file (tempo and time-signature meta events; ticks from the tempo) and
   DAWproject (Tempo, TimeSignature; beats from the tempo). In Cubase bar 5 is bar 5.
   The reel's own .mid files stay at 120 BPM / 1 ms ticks (their format).
2. **The ruler:** bars and beats (bar numbers; beat ticks when zoomed in), drawn with the
   time. **Snap** gets "Beat" and "Bar" besides its current choices.
3. **Metronome** (toolbar: a metronome icon, on/off; Shift+click or the value opens tempo, time
   signature and tap tempo):
   - **Audible:** a built-in click (an accented first beat) mixed into Tormix's output pair,
     after recording, so it is never recorded. Its own level.
   - **Visual:** a beat light in the toolbar, the first beat in the accent colour; the counter
     can show bar.beat.
   - Plays while the tape plays or records (and in the pre-roll); silent when stopped.
   - **Count-in:** the pre-roll menu gets "1 bar" and "2 bars" (in time with the click).
4. **MIDI clock out:** 24 per beat to the outputs chosen in Settings (e.g. the MPC), with
   Start at 0:00 / Continue elsewhere, Stop, and Song Position Pointer on every locate, so a
   drum machine or sequencer follows the tape. Sent whenever the tape runs, metronome on or off.

## Steps

1. The model in the reel; tempo/time signature in the toolbar; exports use them.
2. Bars and beats on the ruler; snap to beat/bar.
3. The click and the beat light; count-in.
4. MIDI clock out (Settings > MIDI > MIDI CLOCK OUT: which outputs).

All four steps done (2026-12-02).

Later (not now): a click as a MIDI note on a chosen track (drum module), tempo detection from
a take, the X-Touch showing bar.beat.
