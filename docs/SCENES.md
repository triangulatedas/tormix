# Setup, scenes, performances and reels

Tormix keeps what you set up in four layers. Each one holds its own part, so a song can
change the instruments without touching the mix, and the other way round.

| Layer | What it holds | Where it is kept | Recalled by |
|---|---|---|---|
| **Setup** | port names, device channels and sound lists, device returns, software instruments, audio settings, device links, calibrations | `rig.json`, `layout.json` | nothing: there is one |
| **Scene** | the interface's mix **and** the channels shown | the mix on the interface; the channels in `layout.json` | the mixer's scene list, F1-F8 in the mixer, Opt+[ / Opt+] |
| **Performance** | the MIDI tracks: routing, splits, transpose, sounds, volume, pan, each track's 8 sound slots; optionally a scene | `rig.json` | the performance list, F1-F8 in the MIDI view, pedal, commands |
| **Reel** | the recording: takes, tempo, the recorder's settings; and a copy of what it was recorded with | the reel's folder | opening the reel |

Links go one way only: a performance can name a scene, and a reel points to a performance.

## Setup

What stays the same from song to song: how the gear is cabled and named. It is never
recalled; it is just there. The calibration (Settings > Calibration) is part of it: it sets
input gain, trim and PAD, never the mix.

An interface's own scenes also store its input levels. **Apply to scenes** on the calibration
page recalls each scene you tick, sets its input levels and stores it again.

## Scenes

A scene is the interface's mix (faders, pan, mutes, aux mixes, monitors; stored on the
device) plus the channels Tormix shows with it.

The scene dropdown in the mixer toolbar:

- lists the device's scenes; the first 8 are marked F1-F8, each with how many channels it shows;
- **recall** a scene: the device recalls its mix, Tormix shows its channels;
- **Store "name"**: the mix as it is now and the channels shown;
- **Store as a new scene...**, **Delete "name"...**, **Choose channels...**.

Hiding or showing a channel changes the current scene: its name shows `*` until it is stored.
Showing the channels as stored again clears the `*`.

The **eye** beside the dropdown is *All channels*: every channel on screen for a moment, to
find a hidden one. It changes and recalls nothing.

- A scene made on the device itself (no channels stored yet) shows every channel.
- A device without scenes (the Scarlett) keeps only the channel choice.
- X-Touch: F1-F8 recall the first 8 scenes in the mixer view.
- **Save** (Cmd+S, SAVE on the X-Touch and the KeyLab) stores the loaded scene in the mixer view, the
  performance in the MIDI view, the reel in the recorder.

## Performances

A performance is a song on the instruments: the MIDI tracks with everything about them, the
play mode and the selected tracks. Loading one replaces the tracks. Software instruments stay
loaded; only what the tracks send changes.

The performance menu in the MIDI toolbar: *Update "name"*, *Save as new performance...*,
*Rename...*, *Mixer scene*, *Move earlier / later in the list*, *Delete*.

Loading a performance:

- the performance list in the MIDI toolbar;
- **F1-F8** on the X-Touch in the MIDI view (in setlist order). SHIFT+F does nothing there;
- PageUp / PageDown (*Previous / Next performance*), also as MIDI-learn commands;
- a foot controller: program change N from the chosen source recalls performance N
  (Settings > MIDI). These program changes are not passed on.

With unsaved changes Tormix asks first; the foot controller's program change loads at once.

**Mixer scene**: a performance can name a scene (*Mixer scene: ...* in its menu). Loading the
performance recalls that scene too, on the first interface that has scenes. *None* leaves the
mixer as it is.

## Sound slots

Every track has **8 sound slots**, saved with the track, so each performance keeps its own.

- A hardware sound is the program, bank (MSB, LSB) and scene (a whole-module setup, such as an
  INTEGRA-7 Studio Set).
- A software instrument's sound is a snapshot of its whole sound: a `.vstpreset` in
  `Plugins/Slots/` next to `rig.json`, a new file on every store. Files no track and no
  performance uses are deleted when the rig is saved.

Slots are played from a **KeyLab mkII**'s select buttons:

- Hold a select button for a second: the select buttons switch between tracks and the
  selected track's 8 slots, and back. The MIDI view and the recorder each keep their own mode.
  The mixer has no slot mode.
- In slot mode a button recalls its slot. **Save**, then a button, stores the track's sound
  in it. Storing the same sound again empties the slot.
- The buttons light for stored slots and show which one plays.

Switching every track's sound at once is what a performance does.

## Reels and what they were recorded with

A reel points to the performance it was recorded with and keeps a copy of what was used, in
`recorded.json` in the reel's folder:

| Key | What |
|---|---|
| `performance` | the performance loaded ("" = none) |
| `scene` | the mixer scene shown |
| `tracks` | a copy of the rig's tracks (same format as `rig.json`) |
| `mixDevice`, `mix` | the interface's id and its `mix.*` values (levels, pans, mutes, sends) |
| `sounds` | software instrument id → its sound, `Sounds/<id>.vstpreset` in the reel |

It is written when recording starts, when the reel is saved (switching reels, quitting) and
when the rig is saved while the reel is open. A track holding a recording on the reel that the
rig no longer has keeps its copy (`tracks` never loses it).

The software instruments' sounds are saved for those a track plays. Slot snapshots are copied
into `Sounds/` too.

Opening a reel (from the reel menu, at start, after one goes to the Trash) loads its
performance (and with it the performance's scene). Then the reel's own tracks come back: every
track in `tracks`, and every MIDI track holding a recording, that the rig doesn't have now is
added to it (one known only from `reel.json` gets its id and name, and no output: the user
sets it up). Its mixer `scene` is recalled when the mixer has it and another is loaded (at
start Tormix waits up to 10 s for the mixer to connect). Track ids are unique across
performances, so a reel's `t1` is never another performance's track. Then Tormix compares, and
lists what differs:

- per track: sound (including a software instrument's sound), volume, pan, transpose, output,
  key range; tracks in the rig now that aren't on the reel (holding no recording on it);
- the performance no longer existing;
- the mixer scene, and how many mixer values differ.

When anything differs it asks. Either way the reel's tracks and recordings are all there (they
were added before the question); the answer is about settings:

- **As saved**: the tracks' settings as copied, the instruments' sounds and the mixer values
  come back. Rig tracks not on the reel go; a track holding a recording on the reel always
  stays. Missing slot snapshots are restored from the reel. The performance then shows `*`.
- **As now** (or Escape): the settings stay as they are.

A reel without `recorded.json` gets its tracks back and nothing else.

## Saved where

| What | Where |
|---|---|
| Performances | `rig.json`, `performances`: `name`, `tracks`, `playMode`, `selected`, `scene` |
| Sound slots | each track's `slots`: `slot` (1-8), `bankMsb`, `bankLsb`, `program`, `scene`, `state` (only stored slots) |
| Channels per scene | `layout.json`, per device: `sceneChannels` (scene name → channel numbers), `activeScene`, `sceneModified` |
| Calibrations | `layout.json`, `calibrations` |
| Recorded with | `<reel>/recorded.json`, `<reel>/Sounds/` |

Older rigs with one set of slots for the whole rig (`soundSlots`) are read into each track
they named.

## Developer notes

- `libmidi/include/tormix/midi/rig.hpp`: `Performance` (with `scene`), `Track::slots`,
  `SoundSlot`, `kSlotStateFolder`. `rig.cpp`: `recall`, `updatePerformance`,
  `performanceModified`, `slotStates`.
- `libmidi/src/rig_file.cpp`: `rig.json`, and `RecordedWith` (`saveRecordedWith`, `loadRecordedWith`).
- `libsurface/include/tormix/surface/layout.hpp`: `DeviceLayout` with `activeScene`,
  `sceneModified`, `showAll`, `sceneChannels`; `sceneRecalled`, `sceneStored`, `sceneDeleted`.
- `apps/tormix/app_mixer_page.cpp`: the scene dropdown, `App::recallScene`, `App::storeScene`.
- `apps/tormix/midi_page.cpp`: the performance menu and its *Mixer scene*.
  `midi_view.cpp`: `recallPerformance`, `storeSoundSlot`, `recallSoundSlot`, removing unused
  slot snapshots in `save()`. `MidiView::mixerScenes` is the hook to the mixer.
- `apps/tormix/reel_links.*`: `ReelLinks` writes `recorded.json`, compares and asks.
- `libsurface/src/xtouch.cpp`: F1-F8 per view (`fKey`), the select buttons as slots
  (`SurfaceModel::selectSlots`, the KeyLab mkII).
