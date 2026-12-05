# Controllers

How Tormix uses hardware controllers. There are two kinds:

- **Control surfaces** speak Mackie Control: the Behringer X-Touch, any Mackie Control unit, and
  the Arturia KeyLab mkII on its DAW port. Tormix drives them fully: faders, buttons, encoders,
  lights and displays.
- **Other MIDI controllers** (pads, pedals, free buttons) get a **profile** that names their
  controls. Commands can be learned onto any of their buttons. The Akai MPC Studio mk2 has a
  built-in profile with pad banks, lights and its screen.

DAWs print the labels on these units. Tormix has no timeline, so it keeps a label where its
meaning carries over and leaves the rest free. Nothing risky sits on a controller: no 48V.

## Setting up

Settings > Controller (the controller icon in the toolbar, green while a surface is connected):

- **Control surfaces:** add one per unit, with its model and MIDI port. Several work at once.
  The X-Touch must be in MC mode over USB (hold SELECT 1 while switching it on to choose). The
  KeyLab's DAW mode must be set to Cubase. Each entry has a "What its buttons do" list.
- **Encoders:** "Sound browsing: show the name, push to load". Off (the default): turning
  changes the sound at once. On: turning shows `>Name`, pushing loads it. This covers the
  X-Touch's INST encoder and the KeyLab's and MPC's jog wheels.
- **Other controllers:** the connected controllers with a profile, and "Use its suggested
  commands" where a profile has some.

The settings are saved in `layout.json` (`controller`).

## The faders follow the app

The surfaces always show what the window shows. The view buttons switch the window:

| Button | View | Faders 1-8 |
|---|---|---|
| INPUTS | Mixer, on Main L/R | the interface's inputs: their level in Main L/R |
| AUX | Mixer, on the last aux mix | the inputs' level in that aux mix |
| MIDI TRACKS | MIDI | the MIDI tracks' volume (CC 7) |
| AUDIO TRACKS | Recorder | the recorder's tracks (MIDI tracks as above, audio tracks their playback volume) |

GLOBAL VIEW stays lit and does nothing: the faders always follow the app. A strip without a
level (a track whose instrument has no MIDI volume) parks its fader at the bottom and shows
"no vol". The **master fader** sets the level of the mix the faders show; in the recorder it is
the recorder's master. **FLIP** switches the faders between Main L/R and the last aux mix.

The mixer and MIDI views mark the strips that are on the surfaces.

## Strips

| Control | Mixer | MIDI | Recorder |
|---|---|---|---|
| Fader | level in the mix shown | volume (CC 7) | audio: playback volume; MIDI: volume |
| MUTE / SOLO | mute / solo | mute / solo | mute; no solo |
| SELECT | selects the channel | selects the track | selects the track |
| REC | marks the channel to record | marks the track to record | marks the track to record |

Each scribble strip shows the name on top and, below, the encoder's value (or the level while
the fader moves). NAME/VALUE puts names on the bottom line instead: an input's hardware label, a
track's sound. The X-Touch colours each strip with the nearest of its 7 colours, and its meters
show the strip's level (-60 to 0 dB).

## Encoders

The Encoder Assign buttons choose what all 8 encoders do. The button lights; the bottom line
shows each value. An empty mode shows nothing and an empty ring.

| Button | Mixer | MIDI | Push |
|---|---|---|---|
| PAN/SURROUND | pan (width on a stereo pair) | pan (CC 10) | centre (full width) |
| TRACK | input gain, or trim on digital inputs | transpose | trim to 0 dB; transpose to 0 |
| SEND | send to the chosen aux mix | nothing | the next aux mix |
| INST | nothing | the track's sound | loads the sound shown |
| PLUG-IN | nothing | velocity response | linear |
| EQ | nothing | nothing | |

In the recorder, MIDI tracks work as in the MIDI view; audio tracks have pan only.

## Banking

- **FADER BANK < >** moves the faders by 8, **CHANNEL < >** by 1.
- Selecting a strip outside the 8 shown (in the app or with a button) moves the bank to it.
- **Controllers bank together:** the inputs and the tracks each keep one bank. When one surface
  moves its bank, all others follow, so every surface shows the same strips.

## Master section and transport

| Control | Does | With SHIFT |
|---|---|---|
| F1-F8 | mixer: recall scene 1-8; MIDI: load performance 1-8; recorder: nothing | MIDI: nothing |
| SAVE | update the current performance; lit with unsaved changes | |
| WRITE | save what the view shows: the scene, the performance, the reel; lit with unsaved changes (mixer, MIDI) | |
| PLAY | play; again: pause | |
| STOP | stop; stopped: back to the start | MIDI panic |
| RECORD | record on the marked tracks | ARMED on/off |
| << / >> | wind back / forward | previous / next performance |
| MARKER | left marker at the playhead | right marker |
| CYCLE | loop between the markers | |
| DROP | punch in / out | |
| CLICK | click on/off | |
| UNDO | undo the last take or edit | |
| SMPTE/BEATS | the recorder counts in seconds or in bars | |
| Jog wheel | browse the setlist; ENTER loads, CANCEL (or 8 s) goes back | |
| Jog wheel in the recorder | move the playhead; ZOOM switches it to zooming | finer steps |

F1-F8 light where there is a scene or performance; in MIDI the current performance lights. PLAY
lights while playing, RECORD while recording and blinks while ARMED. CYCLE and CLICK light when on.

The 7-segment display shows the performance number and name (`*` with unsaved changes, a dot
while browsing). In the recorder, or while the tape plays, it shows the tape counter
(minutes.seconds.tenths, or bar.beat.16th.tick), and a countdown during a pre-roll. For 3 seconds
after connecting it shows the version (`TOR  <version>`).

The rest (the automation row except WRITE, OPTION, CONTROL, ALT, the cursor keys, NUDGE,
REPLACE, SCRUB, the transport SOLO, BUSES, OUTPUTS, USER, AUDIO INST) is free: commands can be learned
onto it in Settings > Commands.

## Motor faders

The X-Touch's motor drives a fader to the last position it was sent. So Tormix sends nothing to
a fader while a hand is on it. When the touch ends, it sends back where the hand left it; for a
fader that reports no touch, once it has been still for half a second. Then app changes are sent
again.

## Arturia KeyLab mkII

Used on its DAW port (`KeyLab mkII 88 DAW`) with its DAW mode set to Cubase, so it works in
Cubase and Tormix without switching. It has no motors, rings, meters or fader touch. Its
buttons send other Mackie notes than their labels say; Tormix maps them back:

| Control | Does |
|---|---|
| Faders 1-8, Solo, Mute | the strips, as above |
| Fader 9 | the master fader |
| Encoders 1-8 | the strips, in the encoder mode |
| Encoder 9 | the level of the aux mix FLIP would show |
| < > below the display | the previous / next encoder mode (no Sound mode outside the recorder: the jog wheel does it) |
| Prev / Next | select the previous / next track |
| Prev / Next (Live lit) | move the faders by 8 |
| Jog wheel | the selected track's sounds; push loads one |
| Jog wheel in the recorder | the playhead; push goes zoom, sound, playhead |
| Save | update the performance; in slot mode: store a sound |
| Metro | click on/off |
| Punch In / Punch Out | punch in / punch out |
| Loop, Stop, Play, Record, Rewind, Forward | as on the X-Touch |
| Undo | free |

**Sound slots.** Each MIDI track has 8 sound slots, kept with the performance. Hold a select
button for a second (in the MIDI view or the recorder) and the select buttons become the
selected track's slots; hold again to switch back. A press loads that slot's sound. Save, then
a slot, stores the track's sound there; the same sound again empties it. A software
instrument's slot holds a snapshot of its whole sound.

The select buttons' colours say what they are: tracks green, the selected one blue, armed to
record red, muted yellow; slots yellow, the one playing blue, empty off.

**Display.** Tormix writes the 2 x 16 display with Arturia's own SysEx (the message Arturia's
DAW scripts send), at most 10 times a second, and again every 1.5 s because the KeyLab writes
over it. It shows what a hand just moved, the encoder mode, the sound browsed to, or the
performance and the selected track.

## Akai MPC Studio mk2

A built-in profile (`libmidi/controllers/akai-mpc-studio-mk2.json`, port `MPC Studio MPC Public`):

- **Pad banks:** Pad Bank A-D choose what notes the pads play; with Shift, E-H. The chosen
  bank's button lights. A pad held while the bank changes still ends the note it started.
- **Jog wheel:** browses the selected track's sounds; its push loads one.
- **Lights:** a pad or button with a learned command glows dim blue, orange while its command
  is on.
- **Screen** (160 x 80, at most every 100 ms): in MIDI the performance, the selected track and
  its sound (orange while browsing); in the mixer the mix, the selected channel and its level;
  in the recorder its state, the counter and ARMED.
- **Suggested commands:** < > previous / next performance, << >> wind, Stop, Play, Play Start
  (to the start), Record, Overdub (ARMED), Locate (to the left marker), Tap Tempo, Undo, Pad Mute
  (mute the track), Track Select (next track), Main (mixer or MIDI view), Shift+Stop (panic).

## Learned commands

Any command (Settings > Commands > MIDI) can be learned onto a button, pad or pedal on any MIDI
input, optionally held with another button ("Shift"). The same list of commands serves the
computer keys, so a learned button and a key do the same thing. The settings warn when a
command is learned onto an X-Touch button that already has a use.

## "What does a button do?"

A help window that explains a control when you press it. It opens from Help > "What does a
button do?", Cmd+Shift+/, or the ? beside Connected Controllers in Settings > Controller. No
surface button opens it.

While it is open, **nothing acts**: buttons, pads, faders, encoders and keys only explain, and
notes don't sound. Shift and other held buttons still count. A motor fader returns to its place
when let go. Esc or the close button ends it.

Each card shows:

- the controller and the control, as printed on it ("RECORD", "Fader 3", "Pad 3"), or what it
  sends when it has no name ("CC 64 · ch 1");
- what it does now, in a line and a sentence, for the page and bank in use;
- its Shift meaning; holding Shift shows that first, with "Without Shift" below;
- where it differs by view (F1-F8, the jog wheel, the faders): each view, the open one first;
- the computer key for the same command;
- where the meaning comes from: built-in, learned, plays, free, the controller's, performance
  switch, key.

A key or pad says which tracks its note reaches now (splits, layers, transpose). A free control
says it is free and points to Settings > Commands. The computer keys work too: a key shows its
command and is not run. The last presses stay as chips; clicking one shows it again.

## When a DAW runs

Every 2 seconds Tormix looks for a running DAW: Cubase, Nuendo, Logic Pro, Live, Bitwig Studio,
Studio One, Reaper, Pro Tools, FL Studio, Reason, Digital Performer. While one runs, by default:

- it blanks the control surfaces and lets go of them;
- it pauses MIDI routing and the software instruments, and stops drawing on the MPC's screen.
  On resume every track's sound is sent again.

Both are options under Settings > When a DAW runs. The toolbar shows "Paused for <DAW>" with
**Take over**, which keeps Tormix in charge until that DAW quits.

## For developers

| Where | What |
|---|---|
| `libsurface/.../mackie.hpp`, `src/mackie.cpp` | the Mackie Control protocol: notes, decode, feedback messages |
| `libsurface/.../xtouch.hpp`, `src/xtouch.cpp` | `XTouch`: one surface. Pure: a `SurfaceSnapshot` in, MIDI out; MIDI in, `SurfaceAction`s out. `SurfaceModel` and `kSurfaceModels` describe each unit |
| `libsurface/.../commands.hpp` | `Command` and `kCommands`: ids, labels, default keys, help texts |
| `libsurface/.../help.hpp`, `src/help.cpp` | `explainSurface`: runs a press on a copy of the surface and describes the actions |
| `libmidi/.../controllers.hpp`, `src/controllers.cpp`, `controllers/*.json` | controller profiles, pad banks, lights |
| `libmidi/.../input_help.hpp` | `explainInput`: the help for MIDI inputs |
| `apps/tormix/surface_bridge.*`, `xtouch_link.*` | the surfaces' ports, connecting, banking together |
| `apps/tormix/app_surface.cpp` | what the strips show (`surfaceSnapshot`) and what actions do (`applySurface`) |
| `apps/tormix/controller_feedback.*`, `controller_screen.*` | profile lights and the MPC screen |
| `apps/tormix/controller_help.*` | the help window |
| `apps/tormix/daw_watch.*` | finding a running DAW |

`TORMIX_XTOUCH_LOG=file` logs every message to and from the surfaces. Tests: `tests/test_xtouch.cpp`.

**Adding a Mackie Control unit:** add a `SurfaceModel` to `kSurfaceModels` with what it has
(display, motors, rings, meters, touch), its default port, and `remap` and `labels` for buttons
that send another note than their label. Add its rows and tooltips in Settings
(`app_settings.cpp`) and tests that press its buttons.

**Adding another MIDI controller:** write a profile JSON in `libmidi/controllers/` (built in at
build time): its ports, named controls, lights, and optionally pad banks, a sound knob, a screen
and suggested commands. Users make their own with the naming assistant; those are kept in the
settings folder's `Controllers/` and win over the built-in ones.
