# VST3 instruments: plan

Status: **steps 1-7 done** (2026-11-30). Next: the "Later" list below.

Decided (2026-11-30): the first instrument to test with is **Steinberg The Grand 3**.
**Cubase comes first:** when Cubase (or another DAW) starts, Tormix lets go of the audio
interface completely, so the DAW gets it with its own rate and buffer.

Step 1 done (2026-11-30): `libaudio` (RtAudio), `tormix-cli audio devices|tone`. The
Quantum HD 8 shows 30 outputs at 48 kHz; a 128-frame buffer gives 2.7 ms, no late blocks.
Its outputs 1/2 are the playback strip the user named "USB Spotify": the app should name
pairs by their playback strips, and not put instruments there by default.

Step 2 done (2026-11-30): the VST3 SDK 3.8.1 (hosting parts), the scanner (each file read
in a child process with a time limit; cached in plugins.json), `tormix-cli plugins list`.
This Mac: 11 instruments, 0 failures, 3 s for a full scan.

Found in step 3 (2026-11-30): the Quantum's mixer mode limits the pairs. In "Analog + ADAT"
(the user's: ADAT brings the Scarlett's 8 channels) its DSP mixes only USB 1-4; USB 5-10
are "disabled" (their meters move, nothing is heard, UC doesn't show them). So instruments
play into **3/4** (free; Cubase uses it too, and Tormix releases the interface while Cubase
runs); 1/2 is Spotify. Tormix must offer only pairs the interface can mix (the inputs'
`disabled` flags and `global/mixerMode`). Plug-ins such as The Grand 3 and HALion Sonic are
silent until a preset is loaded: Tormix loads one (`.vstpreset`, Library/Audio/Presets).

Step 3 done (2026-11-30): The Grand 3 plays from the KeyLab into Quantum 3/4 at 2.7 ms,
no late blocks. `Instrument` (load, preset, MIDI queue, IMidiMapping), `tormix-cli plugins
play|test` (test: silent, no audio device). Retrologue and CS-80 V4 play too.

Step 4 done (2026-11-30): `SoftInstrument` in the rig and `Sink::Kind::Instrument`
(rig.json: `instruments`, a track's `"out": {"instrument": id}`); the engine hands their
messages to `audio::Rack` (instruments + output; lock-free snapshot for the audio thread).
`tormix-cli midi route --out "The Grand 3"` / `midi run` play it through the real routing.

Step 5 done (2026-11-30): in the app. Tools > Instruments lists software instruments (pair,
preset, their own window, remove); a track's Output offers them and "Add a software
instrument..." (plug-ins scanned in the background by `tormix --probe-plugin`); the Sound
card shows presets and "Open its window"; pairs named by their Quantum strips, the ones it
doesn't mix greyed out; audio released while a DAW holds the devices; each instrument's
sound saved as Plugins/<id>.vstpreset. Tested live with Phoscyon 2 and The Grand 3.

Step 6 done (2026-11-30): program change reaches plug-ins. For each channel Tormix finds
the program-change parameter (`kIsProgramChange`) of the part (`IUnitInfo` unit) that plays
it, else of the main unit; program = bank MSB × 128 + program. Its names come from the
unit's program list (`getProgramName`, category from `getProgramInfo`) or from the
parameter's value texts; placeholder lists ("Empty" × 128, "ProgramChan", numbers) don't
count. The track's Sound card then shows **Sound** (the names, the hardware patch picker)
or **Program** (numbers only) above **Preset**; the choice is the track's program/bank,
saved and sent again when the instrument loads. Tormix is now also the plug-ins'
`IComponentHandler` (what is turned in their own window reaches their audio side) and
`IUnitHandler` (lists that change are read again). Found on this Mac (`plugins test`):
none publishes names out of the box. HALion Sonic and HALion 7 switch programs per slot
(their program table, empty until filled in their window, then its names show); CS-80 V4
switches by number (names are placeholders); The Grand 3, Retrologue, Padshop, Backbone,
Groove Agent (SE), Phoscyon 2 and Omnivocal have no program change: presets only.

Step 7 done (2026-11-30): audio settings under Tools > Instruments > SOFTWARE INSTRUMENTS:
**Plays on** (the mixer's interface by default, or any output device), **Buffer**
64/128/256/512 (default 128), and **Now**: rate, latency in ms, CPU load of the audio
thread (time rendering a block over the block's length, averaged over about a second; the
bar's colour follows the busiest block of the last second) and late blocks (the device's
underflows plus blocks that took longer than they last). Saved in rig.json (`"audio":
{"device", "buffer"}`, written only when not the defaults; older files load with them).
A change reopens the output; at another rate or buffer the instruments are saved and loaded
again with their sound. README: a "Software instruments too (VST3)" section.

## Goal

Play software instruments (VST3) from the keyboard exactly like the hardware modules: a
track picks "HALion Sonic" instead of "INTEGRA-7" as its output, and splits, layers,
transpose, velocity, performances and the X-Touch all work as they do now. No DAW.

## The big idea: a software instrument is a virtual device

Tormix already has a clean model: **tracks** (what you play, how) send to **devices on
output ports** (what makes the sound). A VST3 instrument becomes one more kind of device,
not a new kind of track.

```
 Keyboard ─► Track "Piano"   (keys C3–C7) ──► INTEGRA-7         (MIDI port)
         └─► Track "Pad"     (all keys)   ──► HALion Sonic 1    (software instrument)
         └─► Track "Bass"    (keys –B2)   ──► HALion Sonic 1, ch 2
                                                   │ audio
                                                   ▼
                                     Quantum USB playback 1/2 ──► Quantum mixer (faders, sends, X-Touch)
```

### Instrument separate from the track? Yes

- An **instrument** is a loaded plug-in instance with a name ("HALion Sonic 1"), its own
  state (the sounds you set up in it) and an audio output. It lives in the rig like a
  hardware module lives on a port.
- A **track** sends to it, as it sends to a port today: `Sink` gets a second kind,
  `Instrument { id }`. Several tracks can play one multitimbral instance on different
  channels (like the INTEGRA-7 parts), or one track can layer two instruments with two
  tracks, as now.
- Why not one instrument per track (DAW style)? Because the rest of Tormix already thinks
  in devices: per-device channels, sound lists per device, performances that only change
  tracks. Big sample players (HALion, Kontakt, Keyscape) take seconds and gigabytes to
  load; a performance switch must not reload them. Instances stay loaded; performances
  change what the tracks send (program, volume, splits), exactly like with hardware.

### How you add one

1. **Instruments** window → **Add a device...** gets a second tab, **Software
   instrument**: the VST3 instruments found on this Mac, grouped by maker, with a search
   box. Pick one → it loads and gets a name ("HALion Sonic 1") and an output pair.
2. It then shows up in every track's **Output** dropdown under its own heading, next to
   the MIDI ports.
3. Its **editor** (the plug-in's own window) opens from the Instruments window or a
   button on the track; a plain parameter list when a plug-in has no editor.
4. Remove = unload; tracks that used it show "No output" until changed.

Finding plug-ins: Tormix scans `/Library/Audio/Plug-Ins/VST3` and `~/Library/Audio/Plug-Ins/VST3`
**in a separate process** (`tormix --scan-plugins`), so a plug-in that crashes while being
probed can't take Tormix down; the result is cached and rescanned when files change.

### MIDI routing

- The router stays as it is. It decides per message which tracks play it and what comes
  out (channel, transpose, velocity). Only the **last step** changes: a message for a
  port goes to libremidi, a message for an instrument goes into that instrument's
  **event queue** (lock-free, single producer / single consumer).
- The audio thread takes the queue at the start of each audio block and gives the events
  to the plug-in with their **sample offset** (from the MIDI arrival time), so timing
  doesn't jitter by a block.
- VST3 has no raw CC events: the host turns CCs, pitch bend and aftertouch into parameter
  changes through the plug-in's `IMidiMapping`. Tormix does that, so volume (CC7), pan,
  the mod wheel and the sustain pedal just work. Program changes go to the plug-in's
  program list when it has one.
- **Sound names**: when a plug-in publishes program lists (`IUnitInfo`), Tormix turns them
  into a sound list, so the track's sound picker works as with hardware. Plug-ins that
  don't publish them get their own browser in the editor, as in a DAW.
- Panic, the DAW pause and Release-notes-on-change work for instruments too.

### Audio routing: let the Quantum do the mixing

Tormix doesn't need its own audio mixer. It already **is** a mixer, for the Quantum's
hardware one:

- Tormix opens the audio interface as an output (CoreAudio), at the rate the interface
  runs at, with a buffer you choose (64/128/256 samples; the latency is shown in ms).
- Each instrument plays into a **USB playback pair** of the interface ("Playback 1/2",
  "3/4", ...). Instruments on the same pair are added together.
- Those playback channels are already strips in Tormix's mixer view: a fader, mute, pan,
  aux sends (to the MidiVerb, to the headphone mixes), meters, and the X-Touch. Nothing new
  to learn, and the hardware mixer costs no CPU.
- The new instrument gets the first free pair by default. Pairs a DAW also uses are fine,
  because Tormix and a DAW never play at the same time (below).

### When Cubase starts

Tormix **releases the audio interface**: it stops and closes the audio stream (not just
silence), so Cubase opens the device as if Tormix weren't there, with its own sample rate
and buffer size, and on Windows (ASIO, one app at a time) it can open it at all. The
instruments stay loaded with their state, so nothing is lost; they just don't run. When
Cubase quits, Tormix opens the interface again at whatever rate it is at now, and the
instruments play again. The status line says so ("Cubase 15 is running: audio released").
This follows the same "a running DAW takes the devices" switch as the MIDI pause and the
X-Touch, and "Take over" works for audio too.
- Later, not in the first version: effect plug-ins on an input (a guitar through an amp
  sim), and a level fader per instrument inside Tormix (the X-Touch "AUDIO INST" page).

### Saved where

- `rig.json`: the instruments (id, name, plug-in id and path, output pair) and tracks
  pointing at them.
- `Plugins/<instrument id>.vstpreset` next to the rig: each instance's state, saved when
  the rig is saved and on quit. Performances don't snapshot plug-in state (heavy); a later
  option could.

## How it's built

| Part | What | Choice |
|---|---|---|
| Audio I/O | Opens the interface, runs the audio thread | **RtAudio** (MIT-style): CoreAudio now, and ASIO/WASAPI and ALSA/JACK for the Windows/Linux task |
| Plug-in hosting | Loads VST3 modules, processes, editor, state | **Steinberg VST3 SDK 3.8** (MIT since Oct 2025), its `hosting` helpers |
| New library | `libaudio` (`tormix_audio`): device, engine, instrument instances, scanner | pure parts (scheduling, pair allocation, cache) tested with doctest |
| Rig | `Instrument`, `Sink::Kind::Instrument` | `libmidi` rig, rig_file, router dispatch; tested |
| UI | Add-instrument tab, Output dropdown, editor windows (a native window per editor) | `apps/tormix` |
| CLI | `tormix-cli audio devices`, `plugins list`, `plugin play NAME` | for testing without the UI |

Realtime rules on the audio thread: no locks, no allocation, no file or UI work; the UI
talks to it through queues and atomics only.

## Steps

1. **Audio out**: `libaudio` with RtAudio; pick the device, rate and buffer; a test tone
   into a chosen playback pair. `tormix-cli audio devices|tone`. *Test: the tone shows up
   on the Quantum's playback strip.*
2. **VST3 SDK + scanner**: dependency, the scan process and cache, `tormix-cli plugins list`.
3. **One instrument plays**: load a plug-in, feed it MIDI from a port, hear it.
   `tormix-cli plugin play "The Grand 3" --in "Keystation" --out 1/2`. Measure latency.
4. **In the rig**: `Instrument` and `Sink::Kind::Instrument`, JSON, router dispatch to
   event queues with sample offsets, state files; tests.
5. **In the app**: Add a device → Software instrument, Output dropdown, editor windows,
   the output pair dropdown showing only pairs the interface can mix (read from the
   Quantum: `global/mixerMode` and each USB playback channel's `disabled`; in Analog + ADAT
   only USB 1-4) and named by their strips ("USB Spotify"),
   instruments loaded when the rig opens, audio released while a DAW runs, panic.
6. **Sound names** from program lists; program change to plug-ins.
7. **Settings and polish**: audio settings card (device, buffer, latency, CPU load),
   README.

Later: effect plug-ins on inputs, the X-Touch AUDIO INST page, Windows/Linux (same code,
other RtAudio backends).

## Open questions

- Which playback pair by default: not critical, since Tormix and Cubase never play at the
  same time. Starts with Playback 1/2; the pair is a dropdown per instrument.
- Other instruments on this Mac for later: Arturia CS-80 V4, D16 Phoscyon 2, HALion Sonic,
  HALion 7, Padshop, Retrologue, Backbone, Groove Agent (SE). Steinberg's need their
  license (Steinberg Activation Manager) active, which works in any host.

- Decided (2026-11-30): a track's volume and pan on a software instrument are Tormix's own,
  after the plug-in, like Cubase's channel fader (not CC 7/10 to the plug-in). 100 = unity.
