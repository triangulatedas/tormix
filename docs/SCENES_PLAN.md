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
- Why both: unlike a Cubase project (everything copied in, one world per song), Tormix's
  performances and scenes are a live rig that many songs share, so a reel points to them;
  the copy gives it what a .cpr has, a record of how it sounded.

## Scenes take over views (decided)

- A scene is the mix **and** the visible channels. Recalling it shows its channels;
  storing it keeps the channels shown now.
- Hiding or showing a channel changes the current scene (unsaved, like a fader move).
- **"All channels"** stays as a quick toggle: shows everything for a moment, recalls
  nothing, to find a hidden channel.
- The word "view" goes from the mixer.

## Sound slots per track (decided)

- **F1-F8 in the Recorder: 8 sounds for the selected track.** SHIFT+F stores the track's
  sound in that slot; F recalls it on that track only.
- The slots belong to the **track**, so a performance stores them: every song has its own 8
  sounds per track. (Today: one set of 8 for the whole rig, each holding every track's sound,
  OPTION for one track. That goes.)
- Switching every track's sound at once is what a performance does.

## The calibration belongs to the setup

The Quantum's scenes most likely hold the **input gains** too (to check). If so, a scene
stored before the calibration would undo it when recalled. Order: calibrate, store a base
scene, make the other scenes from it.

## Open

1. The user's own views today ("Tracking", "Mixing", own ones): turn each into a scene with
   the mix of the moment (proposed), or drop them.
2. Check what a Quantum scene stores (gains? routing? names?) and whether a recall can leave
   parts out.
