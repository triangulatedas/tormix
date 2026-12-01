# The recorder: plan (draft 2)

Status: **steps 1-2 done** (2026-12-01): the view as a prototype, liked by the user; the transport on the controllers (PLAY pauses when pressed again: the user's wish), and the Record mark on MIDI tracks, mixer channels (header menu, red fader-cap line) and the X-Touch's strip REC. Next: step 3.

## The wish (the user's, 2026-12-01)

Record MIDI and audio, not as a DAW with bars, a grid and quantising, but like an old
8-track tape machine. What you played is on the tape. MIDI first, audio soon after.

- **ARMED:** Tormix keeps the last 15 seconds (configurable) while ARMED. It is not always
  on: Shift+REC on a controller, or a keyboard shortcut, switches it on and off.
- MIDI tracks record **MIDI only**. Playback sends it to wherever the track points **now**,
  so a take can be played with another sound afterwards.
- **Audio tracks** are added on purpose: guitar, mic, bass, drums, any audio input.
- **The transport buttons become real transport** on every controller.
- **The recorder has its own view.** No faders. Tracks are stacked, with a zoomable
  waveform for audio and a Cubase-like note display for MIDI, and an editor below that
  shows the selected track's notes or waveform larger.

## Sorted: what goes on tape

**One mark, ● Record, on the things that are already there.** No second track list to
maintain:
- **MIDI tracks** (MIDI view): a ● button in the track header. On the X-Touch and other
  Mackie surfaces, the strip's REC button (MIDI TRACKS page).
- **Mixer channels** (mixer view, any device with inputs): a ● button on the strip. On the
  X-Touch, the strip's REC button (INPUTS page). A marked channel becomes an audio track.
- **In the recorder view**, the same ● is in each track's header.

The recorder view shows every track that is ● marked **or already has something
recorded**. Taking the ● off doesn't delete anything; the track simply stops recording.
Pressing REC records all ● tracks at once.

> Pushback: this replaces both "add/remove tracks in the recorder" and a separate
> "record-enable" per track. One flag is both "it is on the tape" and "it records now". To
> overdub a new part, take the ● off the tracks you want to keep. The MIDI view still
> decides which MIDI tracks exist; the recorder adds and removes none.

> Pushback, wording: Cubase calls a track's record button "arm". To keep ARMED meaning
> only "the last 15 seconds are kept", the track mark is called **Record** (●), never "arm".

**Not recorded on MIDI tracks:** program and bank changes (sound choice belongs to the
track and the performance, not the take). Notes, the sustain pedal, controllers, pitch
bend and aftertouch are recorded.

## The view

A third view next to Mixer and MIDI: **Recorder**, with its own toolbar button and
shortcut. Layout as in Cubase's project window: tracks as swim lanes, time running right (decided):

```
┌ Recorder ─ [◀◀][▶▶][■][▶][●]  ARMED 15 s   00:42.3 ─────────────────────────────┐
│ ● Piano       MIDI │ ▂ ▃▅▂  ▃▅▇▅▂    ▂▃▂                                      │
│   Strings     MIDI │      ▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬                                     │
│ ● Guitar      In 3 │ ∿∿∿∿≈≈≈∿∿∿∿≈≈∿∿                                          │
│   Vocal       In 1 │            ∿≈∿∿≈≈∿                                       │
│                    ▲ playhead                                                  │
├────────────────────┴───────────────────────────────────────────────────────────┤
│ Piano (selected)   C5 │   ▬▬     ▬▬▬                                           │
│                    C4 │ ▬▬   ▬▬▬    ▬▬  ▬▬▬                                    │
│                    C3 │▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬                                  │
│          velocity     │ ▌▌ ▌ ▌▌▌ ▌ ▌▌                                          │
└───────────────────────┴────────────────────────────────────────────────────────┘
```

- **Top:** one row per track; the header with name, ●, source (MIDI track or input), mute
  for playback. The lane shows notes (MIDI) or the waveform (audio), on a time ruler in
  minutes and seconds.
- **Below:** the selected track, larger: a piano roll with velocities (MIDI), or the
  waveform (audio). Zoom with the mouse wheel and pinch, as in Cubase.
- Click in the ruler to move the playhead. The lane of an ARMED buffer shows the last 15
  seconds greyed before the playhead.

> Pushback: **display only, no editing of notes or audio** in the first versions. Moving
> notes, quantising and cutting audio is DAW work, and Cubase does it already: a take
> exports to it. What we do edit: delete a take, undo the last recording, and mute a
> track on playback.

## Transport

| Command | X-Touch / Mackie | MPC | Keyboard |
|---|---|---|---|
| Play / stop | PLAY, STOP | Play, Stop | Space |
| Record | REC | Rec | R |
| ARMED on/off | Shift+REC | Shift+Rec | Shift+R |
| Back to the start | STOP when stopped | Stop when stopped | Home |
| Wind | ◀◀ / ▶▶ (hold: faster) | ◀◀ / ▶▶ | , and . (as Cubase's numpad - and +) |
| Track records (●) | strip REC | — | Shift+● button |

What these buttons do today has to move:
- **Previous/next performance** (◀◀ ▶▶ now) → **Shift+◀◀ / Shift+▶▶**. The X-Touch keeps
  F1–F8 and the jog wheel for them as well.
- **Panic** (STOP now) → **Shift+STOP**. Cmd+. stays.
- The MPC's suggested commands change the same way. Commands you learned yourself stay.

The counter (mm:ss.t) shows on the X-Touch's time display and on the MPC's screen, while
the recorder view is shown or while recording.

## ARMED

- Shift+REC toggles it. REC's light blinks while ARMED.
- While ARMED, **every MIDI track** and every ● audio track feeds a ring buffer of the last
  15 seconds (Settings > Recorder), so a part on a track without the ● is caught too
  (decided). A REC while ARMED records the ● tracks, plus every MIDI track that played
  something in those 15 seconds.
  For MIDI that's tiny. For audio it's about 180 KB a second per mono track, so 15 seconds
  of 8 tracks is about 23 MB.
- **REC while ARMED:** the take starts 15 seconds before the press.
- **"I just played something magical":** press REC and then STOP. The take is the last 15
  seconds plus the moment between.

> Pushback: no separate Keep button. REC then STOP does the same, and it is one thing
> less to learn and map.

- An ARMED take starts at the first note after a silence: no silence is recorded (decided).
  For audio, at the first moment above a threshold.

## Recording over something

- REC replaces from where the playhead is, on the ● tracks only, as on tape. The previous
  take stays as **one step of undo** (Cmd+Z in the recorder view).
- No layered overdub, no punch points, no tempo or click in the first versions.

## Saving

- A **reel** is one recording: `Reels/<name>/reel.json` (tracks, takes, playhead), one
  `.mid` per MIDI track and one `.wav` per audio track. A MIDI file uses 120 BPM and 500
  ticks per beat, so one tick is one millisecond. It opens in Cubase as it was played.
- The recorder view has a reel menu: New, Open, Rename, and "Show in Finder" for taking
  files to Cubase.

## Audio

- An audio track records one input (or a pair) of the **audio interface Tormix plays
  into** (Settings > Audio). On the Quantum a mixer channel arrives at the Mac as a USB
  input. Which mixer channel is which USB input has to be checked live, read-only **(?)**.
- Audio playback goes into the same output pair as the instruments (USB 3/4 on the
  Quantum), mixed with them by Tormix.
- A disk-writer thread; the audio thread only fills buffers.

## Steps

1. **The view as a prototype**, with a made-up reel (MIDI and audio, from a test file):
   tracks, lanes, the editor below, zoom, the playhead. Checked with screenshots and by
   you. No recording yet.
2. **Transport commands** and the remapping above, on all controllers and keys. The
   counter on the X-Touch and the MPC.
3. **MIDI recording:** ● on MIDI tracks, REC, playback to the tracks' outputs, undo,
   reels saved as `.mid`.
4. **ARMED** for MIDI.
5. **Audio input** (the interface's inputs, after the live check) and ● on mixer channels.
6. **Audio recording and playback**, the waveform, ARMED for audio.

## Decided in round two (2026-12-01)

Swim lanes with time running right; R records and Space plays/stops; ARMED covers all
MIDI tracks; ARMED takes skip the silence before the first note.

Order (proposal): steps 1-4 (MIDI) first; then `docs/AUDIO_DEVICES_PLAN.md` step 1, whose
input stream audio recording builds on; then steps 5-6.
