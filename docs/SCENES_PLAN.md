# Setup, scenes, performances: one model (plan, 2026-12-03)

Status: **agreed in principle** with the user (2026-12-03). Not built. One question open (below).

## Why

Tormix has grown several ways of storing a state: Quantum scenes, views, performances, sound
slots, reels, and the setup ("IO"). They overlap, F1-F8 means a different one in each view,
and views and scenes are easy to mix up: a view looks like a mix but changes nothing you
hear, a scene changes what you hear but not what you see.

## The model: three layers, plus the recording

| Layer | What it holds | Where | Recalled by |
|---|---|---|---|
| **Setup** | cabling, port names, device returns, the Scarlett's routing, the calibration (gains, 0 dB) | Tormix (+ the Scarlett) | never: there is one |
| **Scene** | the mix (faders, pan, mute, aux mixes, monitors) **and the channels shown** | the mix on the Quantum; the channels shown in Tormix, under the scene's name | F1-F8 in the Mixer |
| **Performance** | a song on the instruments: MIDI routing, splits, transpose, sounds, MIDI volumes, **each track's 8 sound slots**; optionally a scene to recall | Tormix (rig.json) | F1-F8 in the MIDI view |
| **Reel** (the recording) | takes, tempo, the recorder's mix and settings | only the reel's own file | opening the reel |

Links, one way only:
- A performance **can name a scene**: loading it recalls that mix too. Without one the mixer
  stays as it is.
- A reel **points to the performance** it was recorded with (and through it, its scene), and
  **keeps a copy** of what was used: every track's sound and the mix's levels, read from the
  Quantum when recording starts. Opening the reel loads the performance; when it or the scene
  has changed since, Tormix says so and offers "as recorded" or "as now". (Decided
  2026-12-03. The recording's own settings never go on F-buttons.)
- **Built 2026-12-04.** A performance's menu has "Mixer scene: ..." (rig.json `scene`); loading
  the performance (toolbar, controllers, pedal) recalls it. When recording starts, the reel
  gets `recorded.json`: the performance's name, the mixer scene shown, a copy of the rig's
  tracks, the mixer's `mix.*` values, and each played software instrument's sound in
  `Sounds/`. Opening a reel from the reel menu loads its performance (with its scene); about
  1.5 s later Tormix compares (track sounds, volume, pan, transpose, output, key range; added
  or missing tracks; the scene; mixer values) and, if anything differs, asks "As recorded"
  (the copied tracks, the sounds, the mixer values; the performance shows *) or "As now".
  Software instruments' sounds can't be compared, only restored. The reel opened at start-up
  loads nothing.
- Why both: unlike a Cubase project (everything copied in, one world per song), Tormix's
  performances and scenes are a live rig that many songs share, so a reel points to them;
  the copy gives it what a .cpr has, a record of how it sounded.

## Scenes take over views (decided; built 2026-12-03)

Built: the mixer toolbar's scene dropdown (the device's scenes, F1-F8 marked, each with the
channels it shows; Store, Store as a new scene, Delete, Choose channels), the eye beside it
for "All channels", and Opt+[ / Opt+] for the previous / next scene. The Scenes window and its
toolbar button are gone. Stored in layout.json as `sceneChannels` per device. A scene made on
the device (no channels stored yet) shows every channel. A device without scenes (the
Scarlett) keeps only the channel choice. The user's old views were dropped (decided
2026-12-03); the channels shown at the time stay shown.

- A scene is the mix **and** the visible channels. Recalling it shows its channels;
  storing it keeps the channels shown now.
- Hiding or showing a channel changes the current scene (unsaved, like a fader move).
- **"All channels"** stays as a quick toggle: shows everything for a moment, recalls
  nothing, to find a hidden channel.
- The word "view" goes from the mixer.

## Sound slots per track (decided; built 2026-12-03, controls changed 2026-12-04)

- **8 sound slots per track**, saved with the track (rig.json `slots`), so a performance keeps
  them. A hardware sound is program, bank and scene; a **software instrument's is a snapshot
  of its whole sound** (a .vstpreset in `Plugins/Slots/`, a new file on every store; files
  no track or performance uses are deleted when the rig is saved).
- **The KeyLab plays them** (decided 2026-12-04: the keyboard is where the hands are): in the
  MIDI view and the recorder a select button held a second switches the select buttons
  between tracks and the selected track's 8 slots, and back. Each view keeps its own mode;
  the mixer has no slot mode (channel select with banking). In slot mode a button recalls,
  Save then a button stores (the same again empties it).
- **X-Touch F1-F8:** mixer scenes, MIDI view performances, recorder nothing. SHIFT+F does
  nothing in the MIDI view (it loaded a performance by mistake and replaced the tracks).
- Older rigs' rig-wide slots go to each track they named.
- Switching every track's sound at once is what a performance does.

## Calibration (agreed 2026-12-03, after calibrating the rig by hand)

**Built 2026-12-03:** Settings > Calibration (`libsurface` calibration.hpp, the page in
`apps/tormix/calibration_page.cpp`, saved in layout.json as `calibrations`). New / store /
apply now / apply to scenes / rename / delete. One row per instrument (stereo pairs joined):
what Tormix sets (trim/gain/PAD; the INTEGRA-7's System Master Level over SysEx, the only
device level documented in vendor-docs), the knobs only hands turn (found from the links, the
Scarlett's routing and the gear: "Scarlett 3", "Ultragain 1", the instrument's Output), the
target, a live peak-hold meter, advice, and a fix button where Tormix can turn it itself.

Part of the setup. **Only input levels, never the mix** (no faders, pan, mutes, sends).

- **What Tormix sets:** per input on the Quantum, gain (XLR, preamp active), trim (line
  inputs) and PAD. Never 48V (phantom power stays manual). Where a device has a documented
  level over MIDI (the INTEGRA-7's System Master Level), that too.
- **The target per input:** what its loudest real playing should peak at (about -10 dBFS).
  The calibration rests on this measured result, not on knob positions: those were never
  known exactly (turned by ear until the meter was right).
- **What only hands can set** (the Scarlett's and Behringer's gain knobs, a synth's output
  knob): the user enters the position on **knobs in the calibration window** that look like
  the device's own (a Scarlett gain knob, "GR-55: output"), as a note of where they were.
  No pictures (decided 2026-12-03, held back).
- **Store** (reads the interface now), **apply now** (gain/trim to the calibration; the mix
  stays), **apply to scenes** (recall each, apply, store again; ends on the scene it started
  on), **check** (which inputs differ).
- **Check calibration mode**, as done by hand on 2026-12-03: pick an input, play the
  loudest, Tormix measures live and says "-4 dB: turn the Scarlett's gain down a little"
  or "OK".

Decided (2026-12-03):
1. **Several named calibrations** (e.g. studio, live).
2. **Applied only by hand**, never after a scene recall by itself: a scene may want other
   settings altogether.
3. **No pictures for now**: the hand-set positions go on knobs in the calibration window.

## The calibration belongs to the setup

The Quantum's scenes hold the **input levels** too (measured 2026-12-03: a recall brought
back a changed trim, a fader and a channel name). A scene stored before the calibration
undoes it when recalled; Settings > Calibration > apply to scenes fixes those. Order: calibrate, store a base
scene, make the other scenes from it.

## Open

1. ~~The user's own views~~: dropped (decided 2026-12-03).
2. ~~What a Quantum scene stores~~: trims, faders, channel names (measured 2026-12-03).
   Still unknown: whether a recall can leave parts out (nothing in the protocol suggests so).
