# The recorder

Tormix records MIDI and audio like a multitrack tape machine, not like a DAW. What you
played is on the tape, in seconds, with no quantising. A tempo and a click are there as a
guide. Export is described in [EXPORT.md](EXPORT.md).

## Words

| Word | Meaning |
|---|---|
| **Reel** | One recording: all its tracks and data. A folder on disk. |
| **Track** | A MIDI track of the rig, or an audio track (a mixer channel). |
| **Clip** | One recorded region on a track, from Record to Stop, with all its takes. |
| **Take** | One pass in a clip. Loop recording adds a take each time round. |
| **Comp** | What a clip plays: the top lane. |
| **Segment** | A range chosen in a take lane (MIDI), to copy, delete or combine. |
| **Record** (red dot) | The track records when you press Record. |
| **ARMED** | The recorder keeps the last seconds of what you play. |

## Tracks

Each track has two separate states:

- **On the tape:** it is a track in the recorder and its recordings live there. Every MIDI
  track of the rig is on the tape. Audio tracks are added on purpose.
- **Record:** it records when you press Record. Taking the mark off removes nothing.

Where to set them:

| | MIDI track | Audio track |
|---|---|---|
| Put on the tape | always | "+ Audio track" in the recorder; "In the recorder" in a mixer channel's header menu |
| Record mark | ● in the track's row (MIDI view), ● in the recorder's track header, X-Touch strip REC | ● on the mixer strip (a red line on its fader cap), ● in the recorder's track header, X-Touch strip REC |
| Remove | — (hide instead) | right-click its header > "Remove from the recorder" |

- ● on a mixer channel that is not on the tape yet puts it there and marks it in one click.
- Removing an audio track that holds a recording asks first. Undo brings it back; its WAV
  files stay in the reel's folder.
- MIDI tracks can be **hidden** (right-click the header). A hidden track still records and
  ARMED still listens to it. It shows again when it gets a recording, or with "N hidden" at
  the top of the track list.
- Marking or unmarking a MIDI track while recording makes it join or leave the take from
  there. An audio track's mark counts from the next take.

**What a MIDI track records:** what the rig track sent (after splits, transpose and velocity):
notes, controllers, pitch bend, aftertouch, program changes and bank select. A sound chosen in
Tormix while recording is recorded too. SysEx and clock are not. Playback goes to wherever the
track points **now**, so a take can be played with another sound later.

## The view

The recorder is the third view, next to Mixer and MIDI (toolbar tape icon; the X-Touch's
AUDIO TRACKS button).

- **Toolbar:** the reel menu and export; transport (wind back, wind forward, stop, play,
  record, loop); the click, the tempo at the playhead, pre-roll, ARMED and replace/overdub;
  the counter and zoom; the edit tools.
- **Lanes:** one per track, time running right, on a ruler in minutes and seconds (plus a bar
  row in bars mode). Notes for MIDI, the waveform for audio. ARMED's caught part of a take is
  drawn hatched.
- **Track header:** three rows. The name, with the buttons at its right: for MIDI the control
  lane button (a dot when the track holds control data), the take lanes button (with the
  number of lanes), Record and Mute (on playback). Under it one icon and where the track plays
  (MIDI) or records from (audio); then (MIDI) the sound it plays, as the MIDI view's Sound
  card names it (a patch, a module scene, a plug-in's sound or preset). A software
  instrument's sound is a button: it opens the instrument's sound browser (its `.vstpreset`
  files: search, filter columns from their MediaBay tags, arrow keys load each one as you play,
  Return or a double-click closes), or, for plug-ins without preset files, its own window
  (HALion Sonic's has its own browser). The name then follows by itself: the plug-in's own
  sound list, else the name its saved state holds (D16 Group's plug-ins, "*" when edited;
  HALion Sonic: the program in the slot of the track's channel, read when its window closes),
  else the preset file loaded, else "Saved sound". HALion's factory library can't be listed
  in Tormix's browser: its sounds are encrypted inside Steinberg's `.vstsound` files.
  The icon is the track's symbol when one is chosen
  (keys, grand piano, organ, synth, synth module (19" rack), guitar, bass, drums, voice/mic, strings, brass/wind,
  effects/other), else a 5-pin DIN socket (a MIDI port) or a rack (a software instrument).
  Click the icon (here, or before the track's name in the MIDI view, where it shows dimmed
  until a symbol is chosen) to choose the symbol; audio tracks show the interface. A track
  with no output says so in the warning colour. Audio tracks show an input meter along the
  foot.
- **Lower dock:** *Sound* shows the selected track larger (a piano roll with velocities, or
  the waveform). Under the notes a strip: velocities (a bar per note on a 1-127 scale; hover
  one to see its value, note and place, drag it up or down to change it), or, chosen in its
  dropdown, any control the track holds (controllers, pedals, bend, pressure, program changes),
  as the control lane shows them. Its arrow folds it to give the notes the room. Changes are
  written when you let go (Cmd+Z undoes them).
- **Control lanes** (and the strip): drag a controller's, bend's or pressure's point up or
  down to change its value; elsewhere, drag to select a range (Delete removes it). *Mixer* shows a strip per track (MIDI: the MIDI view's volume and pan; audio:
  playback volume and pan) and the tape's master.
- Click or drag in the ruler to move the playhead. The mouse wheel zooms around the mouse;
  Shift + wheel or a sideways scroll moves along the tape. Double-click the scrollbar to see the
  whole reel. The selected MIDI track is the same in the MIDI view and the recorder.

## Transport

Keys are defaults; every command can be re-bound or learned on a controller in
Settings > Commands.

| Command | Key | X-Touch / Mackie | MPC Studio |
|---|---|---|---|
| Play; again: pause | Space | PLAY | Play |
| Stop; stopped: back to 0:00 | — | STOP | Stop |
| Back to the start | Home | — | Play Start |
| Record; recording: punch out | R | REC | Record |
| ARMED on/off | Shift+R | Shift+REC | Overdub |
| Wind back / forward (hold: repeats) | , and . | ◀◀ / ▶▶ | << / >> |
| To the song's start / end | Shift+, / Shift+. | — | — |
| To the marker before / the next | Opt+, / Opt+. | OPTION+◀◀ / ▶▶ | — |
| Left / right marker here | I / O | MARKER / Shift+MARKER | — |
| To the left / right marker | Shift+I / Shift+O | — | Locate (left) |
| Loop between the markers | L | CYCLE | — |
| Punch in / out (one switch) | — | DROP | — |
| Punch in, punch out | — | KeyLab: Punch In, Punch Out | — |
| Click on/off | K | CLICK | — |
| Tap tempo | T | — | Tap Tempo |
| Free or bars | click the counter | SMPTE/BEATS | — |
| Undo the last take or edit | Cmd+Z | UNDO | Undo |
| Save the reel | Cmd+S | SAVE (KeyLab: Save) | — |

- Winding moves 5 s, or a bar in bars mode. Held (the toolbar's buttons, the keys, the
  X-Touch) it repeats like a held key: 2 a second, faster up to 10 a second.
- With Shift the toolbar's ◀◀ ▶▶ go to the song's start and end (where its last note ends,
  or an audio take's); with Option to the marker before or the next: the left and right
  markers and tempo changes. Going back, the start counts as one; going on, it stops at the last.
- On the X-Touch, Shift+◀◀/▶▶ step through performances and Shift+STOP is MIDI panic.
- With the recorder shown, the X-Touch's jog wheel moves the playhead: half a second a click
  (Shift: 0.05 s), or a beat (Shift: a 16th) in bars mode. ZOOM switches it to zoom.
- The counter shows on the X-Touch's time display while the recorder is shown or the tape
  plays (minutes.seconds.tenths, or bars.beats.16ths.ticks with BEATS lit), and on the MPC's
  screen in the recorder view. REC blinks while ARMED.

## Recording

- **Record** records the marked tracks from the playhead. Pressing it again while recording
  punches out and the tape plays on.
- **Replace or overdub** (toolbar toggle): a replace take silences what is under it from
  Record to Stop, as tape. An overdub take only silences older takes where it has notes. Audio
  takes always replace.
- **What a MIDI take replaces:** the notes and the pedals under it (sustain, sostenuto, soft:
  they belong to the playing), and only the controls it plays itself. Program changes (with
  bank select), a mod wheel or expression ride, bend or pressure from an older take keep
  playing under a new take that doesn't send that kind; one that does replaces it there.
- **Loop:** with loop on, the tape jumps from the right marker back to the left one. Recording
  goes on and each pass becomes a new take of the same clip.
- **Pre-roll** (toolbar: off, 1-8 s, or a count-in of 1 or 2 bars): Record with the tape
  stopped starts the tape that long before the playhead and punches in at the playhead. A red
  "punch in" mark shows on the ruler and the counter counts down to it. Notes played during
  the pre-roll are kept as the take's hatched start. No pre-roll when the tape is already
  playing or when ARMED caught something.

### ARMED

- While ARMED, every MIDI track and every marked audio track is kept for the last 15 seconds
  (right-click the ARMED icon: 10, 15, 30, 60 or 120 s).
- **Record while ARMED** starts the take at the first sound after the last silence (2 s with
  nothing sounding) in those seconds, placed back in time before the playhead where it was
  played. Every MIDI track that played a note in that span records too, marked or not. For
  audio, "sound" is a level over -50 dBFS.
- **Record then Stop** keeps what you just played.
- If the caught part reaches before 0:00, the whole reel moves later by whole bars of the
  first tempo, so everything stays on the grid.
- The caught part is the take's hatched pre-recording; right-click > "Delete the
  pre-recording" removes it.

## Takes and editing

- A track shows as many take lanes as its clip with the most takes. Lane N is take N in every
  clip. The take lanes button in the header opens and closes them.
- Until you choose, the newest take plays where takes overlap. Older takes stay underneath.

**Edit tools** (toolbar): Select, Cut (razor), Combine, Delete, Undo, Redo.

| Action | How |
|---|---|
| Select a clip | click it on the top lane |
| Move a clip (all takes, control data too) | drag it on the top lane, in time or to another track of the same kind |
| Move one take | drag its tag (left end of its lane): in time, to another lane, or another track |
| Trim a take | drag its edge (trimming only hides) |
| Cut | razor click on a take, or C at the playhead (the selected take, else every take there) |
| Delete | Backspace or Delete: the selected clip or take, or the notes in the selected segments |
| Set as comp | right-click a take: it becomes the clip, its other takes are deleted |
| Undo / redo | Cmd+Z / Cmd+Shift+Z: every take and edit, while the reel is open. The mix, mutes and tracks added since stay |

Dragged edges snap to other takes, the markers, the playhead and 0:00 (and to beats or bars in
bars mode). Hold Cmd for no snapping.

**Segments** (MIDI take lanes):

- Drag in a take lane: a new segment. Cmd+drag: one more, in any take or track. Dragging down
  across lanes makes one segment per lane.
- Click a segment: only it. Cmd+click: in or out. Shift+click: the range from the last one
  clicked. Drag its edge to change its range. Esc clears them.
- Cmd+C / Cmd+X copy or cut the segments (or the selected clip). Cmd+V pastes at the playhead
  on the selected MIDI track; segments from several tracks go onto as many tracks, going down.
  Right-click > "Paste here" pastes where you clicked.
- **Combine** (toolbar or right-click; segments in one clip): the segments become the clip's
  only take, on lane 1. Its other takes go, and what was outside the segments with them.

### Notes from audio

Right-click an audio clip or take > *Find its notes*: Tormix works out what was played and puts it on the
MIDI track you choose, as a new take where the audio is. The audio is not touched; Cmd+Z takes the
notes away again. It runs in the background (a second or two for minutes of audio).

| Choose | For |
|---|---|
| *One at a time* | voice, bass, a lead: never two notes at once. Vibrato stays one note |
| *One at a time, with pitch bend* | the same, and slides and vibrato come along as pitch bend |
| *Chords* | piano, electric piano, guitar |

- Starts and lengths are as played, nothing is quantised. Velocities follow the notes' levels
  against the loudest in the take. The sustain pedal is not written: a note held by the pedal is
  as long as it sounds.
- The pitch bend is for an instrument that bends 2 semitones each way, as most do unless set
  otherwise; with another range it plays out of tune. A slide of more than 2 semitones within one
  note stops there. A take can be edited as any other: the bend shows in the control lane.
- An instrument tuned a little off (30 cents, say) still gives the keys played.
- It is a good first draft, not a perfect one: expect a stray or missing note here and there.
  Clean recordings of one instrument work best. Piano, electric piano, nylon guitar and bass come
  out nearly right; steel and electric guitar chords get some extra octaves. Bowed and slow sounds
  start less exactly, and string sections and drawbar organs (their drawbars sound other pitches)
  come out poorly as chords. Drums and full mixes don't work.

### Control lanes

Each MIDI track has a control lane under its notes, hidden until opened from the header. A
dropdown chooses what it shows from what the track holds: controllers as a stepped line,
pedals (CC 64-69) as on/off blocks, pitch bend around the centre, program changes as flags
with the sound's name. Drag on the lane to select a range; Delete (or right-click) removes that
kind of data there.

**Chasing:** starting or moving the playhead sends each track's program, controllers, pedals,
bend and pressure as they stand there. Controls the track uses later but not yet go back to
rest (wheels and pedals 0, expression 127). A loop going round does not resend the program.

## Tempo and the click

The tempo is a guide. It never changes what you recorded in seconds, but MIDI follows it.

- Each reel has a starting tempo (20-300 BPM) and time signature, default 120 BPM 4/4. Bar 1
  is always at 0:00.
- **Tempo markers** change the tempo, the time signature or both from the start of a bar.
  Add one by double-clicking the bar row on the ruler, or with + in project settings. Drag a
  chip along the bar row to move it; click it to change it. Remove one by right-clicking it,
  with Backspace while the mouse is over it or its popup is open, or with the bin in its popup
  or in project settings. A marker stays at its bar when an earlier tempo changes.
- The toolbar shows the tempo at the playhead; its frame flashes on each beat (beat 1 in the
  accent colour). Click it for project settings; scroll over it to change that tempo (Shift:
  by 0.1).
- **A tempo change moves MIDI takes** so they keep their place in quarter notes, as in a DAW.
  Audio takes stay in seconds, and so does a take while it is recorded: it stays where it was
  played. Opening a reel moves nothing.
- **Free or bars:** a reel works in seconds, or in bars and beats (counter, jog wheel,
  winding, the bar row and snapping follow the grid). The click and MIDI clock run either way.
- **The click** plays while the tape runs and in the pre-roll. It is either Tormix's own
  sounds, mixed into Tormix's output after recording (never on a take), or MIDI notes to a
  track's module. Beat 1 has its own sound.
- **MIDI clock out** (Settings > MIDI > MIDI CLOCK OUT): 24 clocks a quarter note while the
  tape runs, Start at bar 1, Song Position and Continue elsewhere, Stop when it stops.

**Project settings** (reel menu or the tempo value) has three pages: *Reel* (name, length,
bars, tracks, folder), *Tempo* (start tempo, time signature, tap tempo, markers, free or bars)
and *Click* (on/off, listen, what plays it, the sounds, level or velocity). Pre-roll and ARMED
seconds belong to the app, not the reel, and stay in the toolbar.

## Audio

- An audio track records one or two of the interface's inputs. A mixer channel is matched to
  its Core Audio input by name ("In 3" to "Mic / Line 3", "ADAT 5" to "ADAT In 5"), so any
  interface with named inputs works.
- **Tormix's own instruments** (the USB pair they play on) are recorded straight from Tormix,
  a clean copy with no mixer change.
- **USB channels of other apps** are playback, not inputs. Tormix sends that USB strip to a
  free loopback of the interface (pre-fader, 0 dB) and records the loopback. It reuses a
  loopback only that track sends to, else takes one nothing sends to. The sends it turned on go
  off again when no track needs them; one the user turned on keeps its level and stays on.
- The track header says why a track cannot record (no stream, no microphone permission, no
  matching input).
- Live inputs are heard through the interface's mixer. The tape's audio plays back into the
  instruments' output pair, with each track's volume and pan and the tape's master.
- Recordings are shifted by the stream's input latency so overdubs line up with what you
  heard. Each piece fades in and out over 5 ms so take borders don't click.
- A take is one 32-bit float WAV at the interface's rate. If the disk is too slow or
  the audio stream is interrupted, silence fills the gap, so what follows stays in time, and the
  status line says so. A take keeps its rate when the interface's changes while recording.

## Reels on disk

Reels are kept in the projects folder (Settings > General > PROJECTS; default `~/Music/Tormix`).
Moving the folder there moves every reel.

```
<projects folder>/
  recorder.json            pre-roll, ARMED seconds, replace/overdub, lower dock and its strip, open take lanes, export choices
  <reel name>/
    reel.json              tracks, takes and clips, markers, master, tempo map and click
    <track>.mid            what a MIDI track plays (for a DAW)
    <track> take <n>.mid   each MIDI take on its own
    <audio track>-<n>.wav  each audio take
    recorded.json          what the reel was recorded with (see below)
    Sounds/                the software instruments' sounds (.vstpreset)
```

- The reel's MIDI files are format 0 at 120 BPM and 500 ticks a beat, so a tick is a
  millisecond and nothing implies bars. They open in Cubase as played.
- The reel saves itself about a second after a change (at most 10 s later). A new reel with
  nothing recorded writes no folder. Cmd+S saves it by hand, with the rig as it is now.
- The reel menu: New reel, Undo the last take, Show in Finder, Export, Project settings, Move
  to Trash, and the reels to open (newest first). The last reel opens at start. A new reel is
  "Reel N" and keeps the tracks and their Record marks, without recordings. Rename it in
  project settings (its folder is renamed too).
- **Deleting a reel** moves its folder to the Trash (Windows: the Recycle Bin), so Finder's
  Put Back brings it back. *Move to Trash* takes the open reel: it is saved first, then the
  newest other reel opens (a new one when none is left); not while recording or exporting.
  Another reel: rest the mouse on its row in the open list and click the trash can at its end;
  the menu stays open for the next one.
- **What it was recorded with:** `recorded.json` keeps the performance, the mixer scene and mix,
  the rig's tracks and the instruments' sounds. It is written when recording starts and when
  the reel is saved. Opening a reel loads its performance; if anything differs, Tormix lists it
  and asks: *As saved* or *As now*.

## For developers

| Part | Where |
|---|---|
| The tape: tracks, takes, clips, transport, ARMED, editing, tempo map (pure logic, tested) | `libmidi/include/tormix/midi/tape.hpp`, `libmidi/src/tape.cpp` |
| The tape on its own 1 ms thread, fed by the engine's track tap; MIDI clock out | `libmidi/.../deck.hpp`, `midi_clock.hpp` |
| Reel files: `reel.json`, SMF read and write | `libmidi/.../reel.hpp`, `libmidi/src/reel.cpp` |
| Audio recording and playback in the stream; WAV files; the click | `libaudio/.../audio_tape.hpp`, `libaudio/src/audio_tape.cpp` |
| Finding a recording's notes | `libaudio/.../find_notes.hpp`, `libaudio/src/find_notes.cpp`; scored with `tools/make_note_recordings.py`, `tools/make_sung_recordings.py` and `tools/score_notes.py` |
| Audio tracks in the app: input matching, file loading, waveforms | `apps/tormix/recorder_audio.*` |
| USB loopback sends | `apps/tormix/loopback_sends.*` |
| The view | `apps/tormix/recorder_view.*`, `recorder_lanes.cpp`, `recorder_toolbar.cpp`, `recorder_mixer.cpp` |
| Mixer channels' Record marks, the projects folder, the MPC screen | `apps/tormix/app_recorder.cpp` |
| `recorded.json` and "As saved / As now" | `apps/tormix/reel_links.*`, `libmidi/.../rig_file.hpp` |

- The view draws a copy of the tape and sends every change through `Deck::edit` (the tape
  locked; what comes out is played after). What a track plays is derived from its takes
  (`flatten`, `audioPieces`).
- `AudioTape`'s audio thread never locks, allocates or touches files: it fills ring buffers
  that a writer thread empties, and reads snapshots the main thread publishes.
