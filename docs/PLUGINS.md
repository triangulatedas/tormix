# Software instruments (VST3)

Tormix hosts VST3 instruments and plays them from the keyboard like hardware sound modules.
A software instrument is one more **device** in the rig, not a new kind of track: tracks
send to it as they send to a MIDI port, so splits, layers, transpose, velocity and
performances work the same.

```
 Keyboard ─► Track "Piano" (C3–C7) ──► INTEGRA-7        (MIDI port)
          └► Track "Pad"   (all)   ──► HALion Sonic     (software instrument)
          └► Track "Bass"  (–B2)   ──► HALion Sonic, ch 2
                                          │ audio
                                          ▼
                          interface USB playback pair ──► the mixer's strip
```

An instrument is loaded once and stays loaded. Several tracks can play one instance on
different channels (a multitimbral plug-in). Recalling a performance changes what the tracks
send; it never reloads a plug-in.

## Finding plug-ins

- Tormix reads the `.vst3` files in `~/Library/Audio/Plug-Ins/VST3` and
  `/Library/Audio/Plug-Ins/VST3` (and their subfolders).
- Each file is read in a **child process** (`Tormix --probe-plugin FILE`) with a 60 s limit,
  so a plug-in that crashes or hangs while being read can't take Tormix down.
- The result is cached in `plugins.json` in the settings folder
  (`~/Library/Application Support/Tormix/`), by file and modification time. Only new or
  changed files are read again. Files that failed keep their error in the cache.
- The scan starts in the background the first time the add window opens. **Look again** reads
  every file again.

## Adding and removing

- **Add**: the **+** in the rack, or a track's **Output** list > *Add a software instrument...*
  (that track then plays it). The window lists the instruments by maker, with a search box.
- Pick one, choose **Plays into** (the output pair) and **Add**. Its window opens once it has
  loaded. A second copy of the same plug-in gets a number ("The Grand 3 2").
- A track's **Output** list shows the software instruments under their own heading.
- **Remove from the rig** (the instrument's menu in the rack): tracks and performances that
  used it get no output, and its saved sound file is deleted.

## The rack

The rack is the column right of the MIDI page (toolbar button, or Cmd+Opt+R).

- One card per instrument: the plug-in's picture, a light while it plays, a thin level meter.
- **Click** a card: the plug-in's own window. **Right-click** or **More**: *Open its window*,
  *Plays into*, *Remove from the rig*.
- Header: **+** adds an instrument, the gear opens **Settings > Audio**.
- Problems show under the card: it failed to load, the DAW has the interface, the latency is
  over the limit.

Pictures, in this order:

1. The picture the plug-in ships (`Contents/Resources/Snapshots/<class id>_snapshot[_2.0x].png`, the sharpest).
2. One Tormix takes of its window: 2 s after the window opens, every 5 s while it is open,
   and when it closes. Kept in `Snapshots/<class id>.png` in the settings folder.
3. Else a card in a colour of its own, with the name on it.

## Plug-in windows

- A plain macOS window per instrument, titled with its name, sized as the plug-in asks.
  Opening it again brings it to the front.
- Opened from the rack, from the track's Sound card, or with the command
  *Open the selected track's instrument window* (key **E**).
- Closing the window saves the rig, so changes made in it are kept.
- On other systems the window is not available yet.

## Sounds

A track that plays a software instrument has a **Sound** card:

- **Preset**: the `.vstpreset` files in `/Library/Audio/Presets/<vendor>/<name>/` and the same
  folder in `~/Library`, grouped by folder. Picking one loads it.
- **Sound** (named) or **Program** (numbers): when the plug-in switches its sounds by program
  change. Names come from its program list (`IUnitInfo`) for the part that plays the track's
  channel, else its main list. Placeholder lists ("Empty" 128 times, numbers only) don't count.
  Past 128 sounds, bank select MSB picks the next 128: program = MSB × 128 + program.
- The track's program is saved with it and sent again when the instrument loads.
- Many plug-ins are silent until a preset is loaded. When an instrument loads, Tormix loads
  its saved sound, else the preset chosen, else the first preset it finds.

**Sound slots**: each track has 8 slots. For a software instrument a slot holds a snapshot of
its whole sound (a `.vstpreset`). See [SCENES.md](SCENES.md#sound-slots).

## MIDI to the plug-in

- Notes and poly pressure go as VST3 events. Controllers, pitch bend and channel pressure go
  as the parameters the plug-in maps them to (`IMidiMapping`).
- Messages wait in a lock-free queue and reach the plug-in at the start of the next audio block.
- **Volume (CC 7) and pan (CC 10)** are Tormix's own, like a DAW's channel fader: applied to
  the instrument's output and not passed on. 100 plays as the plug-in sounds, 127 is about
  +4 dB, 0 is silent. Pan works as a balance.
- When notes come on two or more channels (one part per track), CC 7 and CC 10 go to the
  plug-in on their channel instead, and Tormix's own level goes back to unity.
- Panic (Cmd+Period) releases every held note and the pedal.
- Tormix is the plug-in's `IComponentHandler` (what is turned in its window reaches its audio
  side) and `IUnitHandler` (program lists that change are read again).

## Audio output

Instruments play into a **stereo pair** of an audio device's outputs. On an interface with a
hardware mixer these are its USB playback channels, so each instrument gets a strip in the
mixer view with a fader, sends and meters. On a plain interface, Tormix's software mixer takes
them as playback channels.

- Pairs are named after their mixer strips. Pairs the interface doesn't mix (the Quantum mixes
  only USB 1-4 in "Analog + ADAT" mode) are shown but greyed out, with the reason.
- A new instrument gets USB 3/4 when it can be heard, else the first pair that can.
- A device without that pair plays the instrument on 1/2.

**Settings > Audio**:

| Setting | What it does |
|---|---|
| Plays on | the device: by default the interface shown in the mixer, else the system output |
| Buffer | 32, 64, 128 (default), 256 or 512 samples. A change reloads the instruments |
| Level | -24 to 0 dB, all instruments into the device, to sit with calibrated hardware. Recordings and exports hear it too |
| Latency limit | 0-50 ms (default 20; 0 = none). Above it the instruments are switched off. **Play anyway** keeps one device playing |
| Now | rate, latency in ms, CPU load of the audio thread, late blocks |

- Tormix opens the device at the rate it already runs at and never changes it. When the rate
  changes under it, the stream opens again at the new rate.
- A plug-in is set up for one rate and buffer. At another one, Tormix saves each instrument's
  sound, loads it again and puts the sound back.
- The stream is closed while there are no instruments (and the recorder doesn't need it).
- **When a DAW runs** (with *Pause MIDI routing and the software instruments* on, under
  Settings > When a DAW runs), Tormix closes the stream, so the DAW gets the interface with its
  own rate and buffer. The instruments stay loaded. They play again when the DAW quits, or
  at once with **Take over** in the toolbar.
- With **Keep running in the menu bar** on, the instruments go on playing with the window closed.

## Saved where

| What | Where |
|---|---|
| The instruments | `rig.json`, `instruments`: `id`, `name`, `plugin` (class ID), `pluginName`, `vendor`, `file`, `outputPair` (1-based first output: `3` = 3/4), `state`, `preset` |
| A track playing one | `rig.json`, the track's `"out": {"instrument": "<id>"}` |
| Audio settings | `rig.json`, `audio`: `device`, `buffer`, `level`, `latencyLimit`, `playAnyway` (written only when not the defaults) |
| Each instrument's sound | `Plugins/<id>.vstpreset` next to `rig.json`, written whenever the rig is saved |
| Slot snapshots | `Plugins/Slots/` next to `rig.json` |
| Scan cache, pictures taken | `plugins.json` and `Snapshots/` in the settings folder |

## Command line

`tormix-cli` works without the app:

- `audio devices`, `audio tone`: the outputs, and a test tone into a pair.
- `plugins list [--all] [--rescan]`: the instruments found (`--all`: effects too).
- `plugins play NAME`: play one from a MIDI input into a pair.
- `plugins test NAME`, `plugins params NAME`, `plugins render NAME FILE.wav`: check one without
  an audio device; its parameters; an arpeggio rendered offline.

## Developer notes

- **VST3 SDK** 3.8.1 (MIT), fetched in `cmake/Dependencies.cmake` (base, pluginterfaces,
  public.sdk). Only its hosting parts are built, as `tormix_vst3sdk` in `libaudio/CMakeLists.txt`.
  Audio I/O is RtAudio.
- `libaudio/include/tormix/audio/plugins.hpp`, `src/plugins.cpp`, `src/plugin_scan.cpp`: the
  scan, the child process, the cache, the shipped pictures.
- `instrument.hpp` / `instrument.cpp`: `Instrument`, a loaded plug-in: presets, program lists,
  MIDI, CC 7/10, the editor, `process()`. Can also load offline for exports.
- `rack.hpp` / `rack.cpp`: `Rack`, the output and the instruments in it. The audio thread works
  from a snapshot of the list; an instrument is freed only after the audio thread has moved past it.
- `output.hpp` / `output.cpp`: `Output`, the device stream, latency, load and late blocks.
- `apps/tormix/soft_synths.*`: `SoftSynths` keeps the loaded instruments in line with the rig,
  draws the add window, the rack and the audio settings, and opens the editors.
- `apps/tormix/mac_app.mm`: `openPluginWindow` and the window captures for the rack's pictures.
- `libmidi` rig: `SoftInstrument`, `Sink::Kind::Instrument`, `AudioSettings`; the engine hands
  instrument messages to the rack (`Engine::setInstrumentSend`).
- Realtime rules on the audio thread: no locks, no allocation, no files or UI.
- `Tormix --capture-plugin NAME OUT.png` (macOS) checks the rack's picture of one plug-in.
