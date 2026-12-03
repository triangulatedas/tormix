# Project settings, tempo markers and control lanes (agreed 2026-12-02)

The user's words: "the 'Bar 1' stuff can go. The track itself will have settings, 'project
settings' with basic information and basic time sig, tempo etc. Then we can have a tempo / time
sig change happening throughout the song with its own 'tempo markers'. Gather all 'project
settings' in a 'project settings' view; the tempo / time sig in the top menu is the active
tempo and time sig where the playhead is. Also record CC and PC on each track (mod wheel,
program change): a special 'control' lane, hidden by default, for each MIDI track."

Replaces the "Bar 1" part of TEMPO_PLAN.md. Bar 1 is always at 0:00.

## 1. Project settings (one per reel, saved in reel.json)

A window opened from a settings icon next to the reel's name. Its sections, in a sidebar like
the app's Settings window, all icons and dropdowns, no text buttons:

- **Reel:** name, length, created/changed, notes (free text).
- **Tempo:** the starting tempo and time signature (two dropdowns), and the list of tempo
  markers (see 2).
- **Click:** on/off, listen, what plays it (Tormix's built-in sounds, or a track's module as
  MIDI notes), the sound for beat 1 and for the other beats, the level (dB, or velocity).
  Built already, now in the tempo window; it moves here.
- **Recording:** pre-roll (seconds, or 1-2 bars as a count-in), ARMED seconds.
- **Export:** the defaults the export window remembers (format, folder).

Stays in the app's Settings (it belongs to the rig, not the song): MIDI clock outputs.

## 2. Tempo markers

- The start tempo/time signature is the first marker. Others are added on the ruler's bar row
  (double-click on a bar, or a "+" icon at the playhead), dragged along it, removed with
  Delete or by dragging them off. Each shows "96 3/4" as a chip on the bar row.
- A marker changes the tempo, the time signature, or both, from that point on. No gradual
  changes (ramps) for now.
- **The toolbar shows the tempo and time signature at the playhead.** Clicking it opens
  project settings at Tempo. Scrolling over it changes the tempo of the marker in force there.
- **MIDI recordings follow the tempo** (changed 2026-12-04, the user: MIDI recorded at 80
  BPM drifted off the grid when the tempo went to 110). A tempo or time-signature change keeps
  every MIDI take at its place in quarter notes, as in a DAW; the markers move with it, and undo
  and redo too. **Audio stays in seconds** (no time stretching). A loaded reel moves nothing.
- Follows the markers: the ruler's bars, snap, the click, the count-in, MIDI clock out, and
  exports. In the MIDI file these are tempo and time signature events. In DAWproject they are
  tempo and time signature automation, so Cubase gets the same tempo map.

## 3. Control lanes

Today the tape records and plays back controllers (mod wheel, pedal, expression...), pitch
bend and aftertouch, but doesn't show them. It leaves out program change and bank select on
purpose, because the rig chooses the sounds.

- Every MIDI track gets a **control lane** under its notes, hidden by default. An icon on the
  track header shows or hides it, with a badge when the track holds controller data.
- The lane shows one thing at a time, chosen from a dropdown that lists what the track holds:
  - Mod wheel, Expression and other controllers as a line;
  - the sustain pedal as on/off blocks;
  - pitch bend as a line around the centre;
  - program changes as flags with the sound's name (from the instrument profile).
- Editing, first version: select a range and delete it. Drawing comes later.
- **Program change and bank select get recorded** (bank MSB/LSB + PC as one event). On
  playback they are sent at their time.
- **Chasing:** starting playback mid-song sends each track's last program, controllers and
  pedal state before the playhead. A sound change or a held pedal before the playhead is
  then in place.

## The user's answers (2026-12-02)

1. A tempo marker stays at its **bar** (as in Cubase): changing an earlier tempo moves it in
   time. Markers sit at the start of a bar.
2. Recorded program changes **do** switch the module's sound on playback ("it is part of the
   performance").
3. Project settings is a **window** (like Export).

## Free or bars (added 2026-12-02)

The user asked how to switch between free recording and tempo/time signature ("the jog wheel
now follows seconds"). Each reel is **Free** (seconds) or **Bars** (saved in reel.json):

- Switched by clicking the counter, the X-Touch's SMPTE/BEATS button, the command
  "transport.timebase" (any learned button), or Project settings > Tempo > Time.
- Free: the counter in minutes:seconds; jog ½ s a click (Shift 0.05 s); << >> 5 s; no bar row.
- Bars: the counter in bar.beat.16th (the X-Touch: bars.beats.16ths.ticks, BEATS lit); jog a
  beat a click (Shift a 16th), grid point to grid point; << >> a bar; the bar row, tempo
  markers, bar lines and snapping to beats.
- The click and MIDI clock follow the tempo in both.

## Steps

Steps 1, 2 and 3 done (2026-12-02). Control lanes as built: a lane icon in each MIDI
track's header (a dot when the track holds control data), the lane under the notes and
takes with a dropdown of what the track holds; controllers as a stepped line, pedals
(CC 64-69) as blocks, bend around the middle, programs as flags with the sound's name.
Drag on the lane to select, Delete (or right-click) removes that kind there; undoable.
Programs and bank select are recorded, also a sound chosen in Tormix while recording.
Chasing: starting or locating sends each track's program (not again when a loop goes
round), controllers, pedals, bend and pressure as they stand; the mod wheel, pedals and
bend go back to rest when nothing was played yet. Open: a program played back doesn't
change the sound the MIDI view shows for the track. Recording settings (pre-roll, ARMED) stay in the toolbar:
they belong to the app, not the reel. Project settings opens by clicking the toolbar's tempo
or from the reel menu.

1. The project settings window. The click moves there, bar 1 goes, the tempo window goes.
2. Tempo markers: the model, the bar row, the toolbar at the playhead, and click, MIDI clock and
   exports following them.
3. Control lanes: show, then record PC and bank select, then chasing, then range delete.
