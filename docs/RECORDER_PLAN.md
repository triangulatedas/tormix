# The recorder: plan (draft 2)

Status: **steps 1-3 done, 3b next** (takes and editing). Earlier: **steps 1-2 done** (2026-12-01): the view as a prototype, liked by the user; the transport on the controllers (PLAY pauses when pressed again: the user's wish), and the Record mark on MIDI tracks, mixer channels (header menu, red fader-cap line) and the X-Touch's strip REC. Next: step 3.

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

Two things per track (changed 2026-12-01 at the user's request; one merged flag lost the
difference between "on the tape" and "records now"):

| | What it means | Where |
|---|---|---|
| **On tape** | a track in the recorder; its recordings live there | MIDI tracks: always (the MIDI view decides which exist). Audio: "+ Audio track" in the recorder, or "In the recorder" in a mixer channel's header menu |
| **● Record** | records when you press REC | the ● on a mixer strip (next to Mute and Solo; a red line on its fader cap), in a MIDI track's row, in the recorder's track header, the X-Touch's strip REC |

- Taking the ● off never removes anything: the track stays on the tape with its recordings.
- ● on a channel not on the tape yet puts it there and marks it, in one click.
- Removing an audio track is explicit (right-click its header in the recorder); when it
  holds a recording, Tormix asks first ("Remove Guitar and delete its recording (2:31)?").
- Words: **ARMED** is only the 15-second buffer; the track mark is **Record**, never "arm".
- MIDI tracks can be **hidden** in the recorder (decided 2026-12-01, step 3): a view choice,
  not removal. A hidden track still exists and ARMED still listens to it; it comes back by
  itself when it gets a recording; "N hidden" at the top of the list shows them again.
  Saved in the reel.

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

## Audio (decided 2026-12-02)

Audio tracks are only the recorder's audio tracks: a mic, a guitar amp, a hardware synth on
an input, and the USB channels (other apps, Tormix's own instruments).

**Where it comes from.** Tormix's audio stream to the interface also takes its inputs. The
Quantum HD 8 gives macOS 30 inputs (checked read-only, 2026-12-02):

| Core Audio input | Quantum mixer channel |
|---|---|
| 1-8 "Instrument / Mic / Line 1" ... "Mic / Line 8" | In 1-8 |
| 9-10, 11-12 "Loopback 1 Left/Right", "Loopback 2 ..." | aux mixes 13 and 14 (Loopback 1, 2) |
| 13-14 "SPDIF In Left/Right" | S/PDIF L/R |
| 15-30 "ADAT In 1-16" | ADAT 1-16 (ADAT 1-8: the Scarlett's inputs) |

A mixer channel is matched to its input by name ("In 3" to "... Line 3", "ADAT 5" to
"ADAT In 5"), so other interfaces work the same way when their inputs are named.

- **Tormix's own instruments** are recorded straight from Tormix: a clean digital copy of
  what they play, no mixer change (decided).
- **USB channels from other apps** (Spotify on USB 1/2) are playback, not inputs. Tormix
  connects them itself: it sends that USB strip to a free loopback (Loopback 1 or 2, at
  0 dB, other sends there off) and records the loopback. The user only picks "USB 1/2" as the
  source (decided: simple for users). Done 2026-12-02: a loopback only that track sends to is
  reused, else one nothing sends to is taken (its level set to 0 dB, unmuted); the sends go
  off again when the track is deleted or its source changes. Works with Spotify on USB 1/2.
- You hear live inputs through the interface's mixer, as now (no latency); Tormix plays back
  only what's on tape.
- **Playback** goes into the same pair as the instruments (USB 3/4 on the Quantum), its
  strip named **"Tormix Audio"** by default (decided).
- Recordings are moved earlier by the stream's latency, so overdubs line up with what you
  heard.
- One 32-bit float WAV per take, at the interface's rate; audio takes work like MIDI takes
  (newest on top, move, trim, cut, delete, undo, loop passes). A disk-writer thread; the
  audio thread only fills ring buffers.

## Takes and editing (step 3b, decided 2026-12-01)

Recording no longer overwrites: **every recording is a take**, a box on its track's lane.
- The newest take is on top: where takes overlap, the top one plays. Older takes stay
  underneath, never deleted by recording; a "takes" button in the track header shows each
  take on a row of its own. What plays is worked out from the takes (a track's events are
  derived, for playback and for Cubase).
- **ARMED puts the caught seconds back in time**, before the playhead, where they were
  played. If that reaches before 0:00, the whole reel moves later to make room, so
  everything keeps its time. The caught part is the start of the take, drawn hatched, and
  can be deleted on its own ("Delete the pre-recording").
- **Editing takes, with the mouse or keys:** an edit toolbar in the recorder with Select
  (pointer), Cut (razor: click a take to cut it there), Delete, Undo, Redo.
  - Select: click a take to select it (the newest is lit after recording); drag it to move it
    in time; drag an edge to trim it (nothing is lost: trimming only hides).
  - **C** cuts the selected take at the playhead (all takes under the playhead when none is
    selected); notes held across the cut become two notes.
  - Backspace/Delete deletes the selected take; what's underneath plays and shows again.
  - **Undo/redo with many levels** (Cmd+Z, Cmd+Shift+Z): every take and every edit, while the
    reel is open.
- No separate "versions": takes and undo are the versions (pushback, agreed).
- Not now: editing notes inside a take, quantising, comping. (Moving takes between tracks: see
  "Clips, take lanes, copy/paste and combine", 2026-12-05.)
- On disk: a MIDI file per take, plus one per track with what plays (for Cubase).

## Clips, take lanes, copy/paste and combine (planned 2026-12-05)

Replaces "a take is a box on the lane, newest on top" from step 3b, and takes back "not now:
moving takes between tracks". The user's design, agreed 2026-12-05. Built on branch recorder-clips: step 1 (clips, take
lanes, moves, the overdub toggle) and step 2 (segments, copy/cut/paste, Combine, Set as comp).

**Words** (the user's, 2026-12-05; used in all menus and tooltips)
- **Reel:** the whole recorder view with all its data (the app keeps this word).
- **Track:** one track with all its data.
- **Clip:** one recorded region on a track, with all its takes.
- **Take:** one pass in a clip, with all the notes recorded in it.
- **Comp:** the clip's top lane: what actually plays.
- **Segment:** a white box in a take: the notes chosen in it.

**Clips and takes**
- A **clip** is one recorded region on a track: Record to Stop. A **take** is one pass in it.
  Loop recording makes one clip over the loop range, with a new take each time it goes round
  (12 passes: a clip with 12 takes).
- Recording over a clip (assumed, to confirm): the new pass is another take of that clip; a
  pass that reaches past the clip makes the clip grow to cover both. Not touching any clip: a
  new clip.
- **Take lanes are numbered by take:** lane 1 is take 1 in every clip, lane N take N. A track
  shows as many lanes as its clip with the most takes; a clip with fewer takes leaves its
  other lanes empty. Moving or pasting never renumbers other clips' takes.
- The track's **top lane is the comp**: what plays. Until you choose, the newest take plays
  (assumed, as now).

**Replace or overdub** (when recording over a clip)
- An icon toggle on the recorder's toolbar, next to the record controls, with a tooltip. Not
  in the Settings dialog.
- Replace: the new pass silences what was under it, Record to Stop (as now). Overdub: old
  material only goes quiet where you played.

**Selecting segments** (agreed and built 2026-12-05; Cmd on macOS = Ctrl on Windows/Linux)
- Drag in a take lane: a new segment; the others are cleared.
- Cmd+drag: one more segment, in any take, clip or track.
- Drag down across several take lanes: one segment per lane over the same time.
- Click a segment: only it is selected. Cmd+click: add it or take it out.
- Shift+click a segment: a range, from the last one clicked to this one: every segment in
  between, in time and in the lanes between them.
- Drag a segment's left or right edge: change its range.
- Click empty space, or Esc: no segments.
- Segments overlapping in the same take join into one.
- Click a clip on the comp lane: the clip is selected (all its takes); segments are cleared.

**What can be done with a selection**
- **Move**
  - A clip dragged on the top lane: the whole clip (all its takes, control data with them),
    in time and onto another track of the same kind.
  - A take dragged by its tag (the left end of its lane): only that take, in time, onto
    another take lane of the same clip, or onto another track.
- **Cmd+C / Cmd+X, Cmd+V:** copy or cut the segments (or the selected clip). Cmd+V
  pastes at the playhead on the selected MIDI track, any track (segments from several tracks:
  as many tracks, from the selected one down); the segments keep their lanes and
  their places relative to each other, nothing is merged. Cut leaves the segments' ranges empty.
- **Combine** (right-click, or a key; segments in one clip): the segments becomes the clip's one take, the
  master on the top lane; all its takes are deleted. Data outside the segments is lost. Segments overlapping in time in different lanes: both kept, layered (assumed).
- **Set as comp** (right-click a take): that take becomes the comp; all the others are
  deleted.
- Backspace: deletes the notes in the segments.
- Every one is an edit: one step of undo.

**Storage:** the reel gets clips (each with its takes) instead of a flat take list per track.
Old reels open as before: each track's overlapping takes become one clip, the others a clip
each.

**Open, to confirm while building:** recording over part of a clip (above); which take plays
before a choice (the newest, above); layered segments (above); the segment selection rules (above).

## Pre-roll and punch (decided 2026-12-01)

A count-in in whole seconds was tried and dropped: it is a beat of its own (60 BPM) and
fights the music's. Instead:
- **Pre-roll** (toolbar: off, 1-8 s; saved in Reels/recorder.json): Record with the tape
  stopped starts the tape that long before the playhead and punches in at the playhead.
  No 3-2-1: a red "punch in" mark on the ruler, and the counter (also the X-Touch's display
  and the MPC's screen) shows the time to it, running smoothly (-2.4). Notes played before
  it are the take's hatched start; before 0:00 the reel moves only when a note lands there.
  No pre-roll when punching in while the tape plays, or when ARMED caught something.
- **Punch in / out**: commands "punch in / out" (one footswitch), "punch in", "punch out",
  learnable on any controller. MIDI has no standard punch controller; defaults are the
  units' own buttons: the X-Touch's DROP (toggle), the KeyLab's Punch In and Punch Out (in
  its Cubase mode: notes 57 and 87). Learning the sustain pedal (CC 64) warns.
- Later, optional: a real count-in with tempo and a click (a note on a chosen MIDI track).

## Comping: choosing what plays from each take (dropped 2026-12-02)

> Dropped by the user (2026-12-02): dragging a take's ends already chooses what of it plays,
> and the take underneath plays where it doesn't. Cut stays a separate option. Kept below
> for the record only.

The wish: takes stacked on one lane today; a button to open them into sub-lanes (one per take,
per track), collapsible back to the stack, and choosing **which take plays where**, so the
final product is a mix of parts from different takes.

What exists: the "+N" button in a track's header already opens a row per take, read-only.
What's new is choosing, so the rule "the newest on top plays" becomes a choice you can change.

**The model: a comp per track.** A list of parts `[from, to) → take`. What plays at a time is
the part's take there. Where no part says, or the chosen take has nothing there (trimmed or
moved away), the newest take that covers it plays, as today.
- Recording a take adds a part over its span: **a new take plays where it was recorded**,
  so nothing changes until you choose otherwise.
- Old reels have no comp; they play as before (newest on top).
- Notes held over a part's border become two notes, as with a cut (flatten does this already).
- Deleting a take drops its parts; what's underneath plays again.
- Every choice is an edit: undo/redo.
- Non-destructive: takes are never changed by comping. The track's `.mid` (for Cubase) is
  what plays, the comp.

**The view**
- The header button becomes **Stack / Lanes** (an icon, both states labelled in the tooltip),
  and a toolbar button opens or closes all tracks at once.
- **Lanes:** the track's top row shows what plays (the comp); under it a row per take. The parts
  of each take that play are lit, the rest dimmed.
  - **Drag across a take row: that part of this take plays** (swipe, as in Logic and Cubase).
  - Click a take row: select it. Double-click: the whole take plays.
  - Moving and trimming stay on the top row, so a drag on a take row always means "choose".
- **Stack:** as today, plus thin borders where the comp switches take, with the take's number.

**Not now:** crossfades (they matter for audio: a short fade at each border, maybe 10 ms,
comes with audio); "keep only what plays" (deleting unused takes); a separate list of comps.

**Open questions**
1. Swipe on take rows to choose (proposed), or click a take piece cut with the razor?
2. Should a new recording play where it was recorded (proposed), or keep the chosen comp?
3. A Stack/Lanes button per track plus one for all (proposed), or only one for all?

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
   ARMED for audio done 2026-12-03: while ARMED, every ● audio track keeps its input on the
   audio thread (the ARMED seconds plus a 2 s look-back for a silence). REC starts the take
   at the first sound after a silence, over -50 dBFS (or the first note, whichever came
   first, with MIDI tracks): the file begins with the caught seconds, placed back in time,
   hatched as the take's pre-recording ("Delete the pre-recording" works as for MIDI).
   Memory: about 50 MB per stereo track at 48 kHz with 120 s.
   Tried live 2026-12-04: an ARMED audio take starts at the first note.

## Decided in round two (2026-12-01)

Swim lanes with time running right; R records and Space plays/stops; ARMED covers all
MIDI tracks; ARMED takes skip the silence before the first note.

Order (proposal): steps 1-4 (MIDI) first; then `docs/AUDIO_DEVICES_PLAN.md` step 1, whose
input stream audio recording builds on; then steps 5-6.
