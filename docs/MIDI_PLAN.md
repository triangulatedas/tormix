# MIDI routing plan

Status: **steps 1–4 done** (2026-11-29): libremidi, `tormix_midi`, `tormix-cli midi ports|monitor|route|run|patches|panic|cubase|integra`, and the MIDI page in the desktop app. Next: step 5 extras, more device profiles, or the X-Touch. Next after this: the X-Touch controller layer, then VST3 instruments.

## Goal

Play the MIDI keyboard(s) through hardware sound modules **without launching a DAW**. Later, VST3 instruments as well.
The app grows from a Quantum mixer into a small rig host. MIDI gets its own view, beside the mixer.

What the user asked for:
- DAW-style **MIDI tracks**: MIDI In + channel in, MIDI Out + channel out, volume and so on.
- A grouped **"All MIDI In"** source. The user picks which input ports belong to it.
- A **separate MIDI view** in the app.

## What the user sees

### View switch
A segmented **[Mixer | MIDI]** control at the far left of the toolbar. The rest of the toolbar shows only what fits the current view.
- In MIDI view the toolbar holds the rig name, **Add track**, **Panic** and Settings.
- Use the existing toolbar style: captioned groups with `ui::segment`, as in `App::drawToolbar`.

### Inputs panel (left side of the MIDI view)
- One row per MIDI In port: name, an activity light, and a tick for "in All MIDI In".
- Ports that are saved but not connected show greyed with "(not connected)".
- Groups beyond All MIDI In ("Keyboards", "Pads") come later. Model groups as named sets from the start.

### MIDI track strips
Same look as the mixer strips: coloured header, captions in small caps, inset panels.

| Setting | Values | Notes |
|---|---|---|
| Name, colour | text, palette | right-click the header, like the mixer |
| In | a port, or a group (All MIDI In) | dropdown |
| In channel | Any, 1–16 | |
| Out | a port (a VST3 instrument later) | dropdown |
| Out channel | "Same as in", 1–16 | |
| Volume | 0–127, sent as CC7 | fader, detent at 100 |
| Pan | 0–127, sent as CC10 | knob, centre detent at 64 |
| Program / Bank | program 1–128, bank MSB/LSB | sent on rig load and when changed |
| Transpose | ±48 semitones (octave buttons) | |
| Velocity | scale %, offset ± | curve comes later |
| Key range | low note – high note | for splits |
| Pass filters | notes, CC, pitch bend, channel/poly aftertouch, program change, sysex, clock/realtime | sysex and clock **off** by default |
| On / Mute / Solo | toggles | Solo: only soloed tracks play |
| Activity | in light, out light | |

- **Layers and splits:** two tracks with the same In make a layer. Key ranges on them make a split.
- **Play mode (decided 2026-11-29):** toolbar **Play: All tracks | Selected**. All = every track that hears the note plays (splits and layers). Selected = only the selected tracks play, like a DAW; Cmd-click selects several (a layer); a track marked **Always plays** plays regardless. Mode, selection and pins are saved in the rig. Switching while a key or the pedal is down never cuts the note: Note Off and pedal-up still reach the old track.
- **Performances (decided 2026-11-29):** a named snapshot of the whole track setup (tracks with sounds, splits, levels; play mode and selection), kept in the rig in setlist order. Toolbar: prev / name / next. After a change the name shows `*`; Update saves, Save as new adds one; switching with unsaved changes asks. A pedal or controller (MIDI ports window: "Performance switch", from an input/group and channel) recalls performance N with program change N; those program changes are not passed to the modules. The X-Touch will use the same recall.
- **Panic** sends All Notes Off (CC123) and All Sound Off (CC120) on all 16 channels of every output. It also clears the held-note memory.

### Volume (decided: CC7)
The track volume sends **CC7** to the module (user's choice, 2026-11-29).
- ~~Link the track to a mixer channel~~ **Dropped (2026-11-29):** the user has set the Quantum input faders so all sources are level-matched, so MIDI tracks must not touch them.

## Architecture

### New library: `libmidi` (`tormix_midi`)
Layout like `libsurface`:
- `libmidi/include/tormix/midi/`
- `libmidi/src/`
- `add_library(tormix_midi STATIC ...)`

**Dependency: [libremidi](https://github.com/celtera/libremidi)** (BSD-2), fetched with FetchContent in `cmake/Dependencies.cmake`.
- Pin a release tag plus its SHA256, as nlohmann_json does.
- It's modern C++, uses CoreMIDI on macOS (also ALSA and Windows), and has a port observer for hotplug.
- Add it to `THIRD_PARTY_NOTICES.md`.

Planned files:
- `message.hpp`: a small MIDI 1.0 message type (status, data, timestamp) plus helpers (`isNoteOn`, channel, ...).
- `ports.hpp/.cpp`: port enumeration and the hotplug observer, wrapping libremidi. A `PortRef` is `{name, index}`, where index tells apart duplicate names.
- `rig.hpp/.cpp`: the data model (tracks, groups) and its JSON (nlohmann, like `libsurface/src/layout.cpp`).
- `router.hpp/.cpp`: **pure** routing logic (no I/O). See below.
- `engine.hpp/.cpp`: owns the open ports. It feeds incoming messages to the router on the MIDI thread and sends the results.

### Data model (sketch)

```cpp
struct PortRef { std::string name; int index = 0; };      // saved by name; the Mac's port ids change between restarts
struct InputGroup { std::string id, name; std::set<PortRef> members; };   // "all" = All MIDI In
struct Source { enum Kind { Port, Group } kind; PortRef port; std::string groupId; };
struct Sink { enum Kind { Port /*, Plugin later */ } kind; PortRef port; };  // VST3 is added here later

struct Track {
  std::string id, name, color;
  Source in; int inChannel = 0;            // 0 = any, 1..16
  Sink out;  int outChannel = 0;           // 0 = same as in
  int volume = 100, pan = 64;              // CC7 / CC10; -1 = don't send
  int program = -1, bankMsb = -1, bankLsb = -1;
  int transpose = 0; int velScale = 100, velOffset = 0;
  int lowNote = 0, highNote = 127;
  struct Pass { bool notes = true, cc = true, pitchBend = true, aftertouch = true, program = true,
                sysex = false, realtime = false; } pass;
  bool enabled = true, mute = false, solo = false;
  std::optional<std::string> mixerChannel;  // link to a Quantum strip, e.g. "input.9" (later)
};
struct Rig { std::vector<InputGroup> groups; std::vector<Track> tracks; };
```

### Router: pure, unit-tested
`route(const Rig&, RouterState&, PortRef from, Message) -> small_vector<{Sink, Message}>`

Rules:
- **Match:** a track matches when its Source contains `from`, the channel matches, it is enabled and not muted, the solo rule allows it, and the filter passes the message type. Key range applies to note messages only.
- **Changes:** remap the channel, transpose (drop the note if it lands outside 0–127), velocity scale/offset (clamp to 1–127 for note-on; note-on with velocity 0 counts as note-off).
- **Held notes (important):** `RouterState` records each active note-on with its exact output (sink, channel, output note), keyed by (input port, input channel, input note).
  - A note-off is sent to what that note-on produced, **even if transpose, range or routing changed while the key was held**. It ignores the current settings.
  - When a track is disabled, muted or rerouted, or the rig changes, send note-offs for that track's held notes.
- **Sustain pedal (CC64):** held per (sink, channel), and released on Panic or when a track is disabled.
- Realtime and clock pass only when `pass.realtime` is on. Sysex likewise.

### Threading
- **Routing runs on libremidi's input callback thread**, never in the UI frame loop. Waiting for the UI would add up to 16 ms of delay and jitter.
- The UI owns the editable `Rig`. On every change it publishes an immutable snapshot (`std::atomic<std::shared_ptr<const Rig>>`), and the callback loads it.
- `RouterState` belongs to the MIDI thread. Rig changes that need note-offs are queued to that thread (a small lock-free queue, or a mutex the UI holds only briefly).
- Activity lights: per-port and per-track atomic counters or timestamps, which the UI reads each frame.
- Output sends are made from the callback thread. libremidi output is fine to call there, with one output object per port.

### Persistence
- Saved as `rig.json` next to `layout.json` in the app's preferences folder (`prefDir()` in `apps/tormix/main.cpp`), with a `--rig file.json` flag like `--layout`.
- Autosave on change with the same 1 s debounce as the layout (`kAutosaveDelay`).
- Ports are matched by name (plus index). Ports missing at load stay in the rig and reconnect when they appear (hotplug).
- Program, bank, volume and pan are sent to each track's output when the rig loads and when a port reconnects.

### Desktop app
- `App` gets `enum class View { Mixer, Midi }`, stored in the LayoutStore top level.
- `draw()` switches between `drawStrips` and a new `drawMidiView`.
- Put the MIDI UI in a new `apps/tormix/midi_view.cpp` so `app.cpp` (≈1300 lines) doesn't grow further.
- Reuse the widgets: `ui::fader`, `ui::knob` with detents, `ui::segment`, `ui::dropdown`, `ui::toggle`, plus `caption()` and `Inset`. These sit in the anonymous namespace in `app.cpp`; move them to a shared header.
- New `surface::Command` entries: `midi.panic`, `view.toggle` (Mixer/MIDI). They then appear in the Shortcuts window.

### CLI (`apps/tormix-cli`)
- `tormix-cli midi ports`: inputs and outputs, live.
- `tormix-cli midi monitor [--in NAME] [--clock]`: print incoming messages with timestamps, decoded. (`--in`, not `--port`: `--port` is already the mixer backend's network port.)
- `tormix-cli midi route --in NAME|all --out NAME [--ch N] [--transpose N]`: play through without the UI, for testing.
- `tormix-cli midi panic`

## Implementation steps (each ends with build + tests green; commit only when the user says so)

1. **Ports**
   - libremidi dependency, `tormix_midi` with `ports` and `message`, and the CLI `midi ports` / `midi monitor`.
   - Check against the user's real gear: they play, I watch the monitor output. Give the instructions first and start only when they say go.
2. **Router**
   - `rig` and `router` with full unit tests (`tests/test_midi_router.cpp`): channel filter and remap, transpose, range, velocity, filters, solo/mute, groups, held-note correctness when settings change, disabling a track releases its notes, sustain.
   - Then `engine` and the CLI `midi route`. The user plays through the modules from the CLI.
3. **Rig file**
   - JSON round trip (tests), name and index matching, hotplug reconnect, sending program/volume/pan on load and on reconnect.
4. **MIDI view**
   - The view switch, inputs panel with All MIDI In ticks, track strips, add/duplicate/delete/reorder tracks, activity lights, Panic.
   - Screenshot-check with `tormix --screenshot`, then the user tries it.
5. **Extras**
   - Done (2026-11-29): velocity curve with Min/Max per track; a shared keyboard under the strips showing each track's key range (drag the bar ends to set it).
   - Still open: program/bank names, more input groups.

Later, separate projects:
- the X-Touch controller (see memory `xtouch-plan`)
- **VST3 hosting**, which needs an audio engine that plays into the Quantum over USB, plugin windows, and `Sink::Plugin`
- a menu-bar or background mode so routing keeps running without the full window

## The user's MIDI gear (answered 2026-11-29)
- **Connections:** USB-MIDI, or legacy 5-pin DIN (through MIDI interfaces). To the app, both are just CoreMIDI ports.
- **Three kinds of instrument:**
  1. Modules with their own **MIDI implementation charts** (patch lists, bank select scheme, CCs).
  2. **GM / GS / XG** modules (standard patch maps).
  3. **Analog gear**, which often has no program change and may not respond to CC7/CC10.

### This adds instrument profiles
A track's Out gets an optional **instrument profile**, which says what the device understands:

```cpp
struct InstrumentProfile {
  std::string id, name;            // "Integra-7", "General MIDI", "Analog (notes only)"
  bool volumeCc = true, panCc = true, programChange = true;   // analog: often all false
  enum class Bank { None, Msb, Lsb, MsbLsb } bank = Bank::MsbLsb;
  std::vector<Patch> patches;      // {bankMsb, bankLsb, program, name, category}
  std::map<int, std::string> ccNames;   // e.g. 74 = "Cutoff", for later knob mapping
};
```

- **Built in:** General MIDI (GM1 128 programs + drum kit), Roland GS and Yamaha XG bank layouts, and "Analog (notes only)" with no program change, CC7 or CC10.
- **Imported:** device patch charts in two standard formats, so the user doesn't type lists by hand:
  - **MIDNAM** (`.midnam`, an XML standard Apple and DAWs use)
  - **Cakewalk `.ins`** instrument definitions (lists exist online for most hardware synths)
  - plus a simple CSV (`bankMsb,bankLsb,program,name,category`) for anything else
- Profiles live in their own folder (`<prefDir>/instruments/`), so they can be shared and reused across tracks.

**Effects on the track UI:**
- The Program field becomes a **patch browser** (search by name, filter by category) when the profile has patches. Otherwise it's a plain number.
- Volume and Pan are hidden or disabled when the profile says the device ignores them.
- For analog gear the strip shrinks to In/Out/channel/transpose/range/velocity.

Fits the steps: built-in profiles in step 3 (rig file), the patch browser and analog handling in step 4, and MIDNAM/.ins/CSV import in step 5.

## Step 1 findings (live test, 2026-11-29)
- **Ports seen:** INTEGRA-7; KeyLab mkII 88 "MIDI" and "DAW"; two MIDISPORT 2x2 Anniv (renamed by the user in Audio MIDI Setup to "MIDISPORT 1 A/B" and "MIDISPORT 2 A/B"); Quantum HD 8 "MIDI" and "Control"; Scarlett 18i20 USB; X-Touch INT/EXT.
- **Identical devices:** the MIDISPORT has no USB serial (`iSerialNumber = 0`). CoreMIDI names also end in a space, so names are trimmed. Before the rename both units had the same port names.
  - Step 3: save with each port, besides name + index, the USB location (`port_information::container`) and the CoreMIDI unique id (`port_information::port`). Match by name, then USB location, then index.
- **KeyLab "DAW" port speaks Mackie Control:** note 104 = fader touch, pitch bend on ch 1–7 = faders, CC 16–19 = encoders.
  - All MIDI In must **not** include control-surface ports by default: names containing "DAW", "Control", "X-Touch", "Mackie", "MCU", "HUI". The user can tick any port.
- **KeyLab "MIDI" port:** keys on ch 1, pads on **ch 10** (notes + poly aftertouch), mod wheel CC1, sustain CC64, channel aftertouch.
- No port sends clock or active sensing on its own.
- **Hotplug works** (`tormix-cli midi ports`): unplugging and replugging the KeyLab removed and re-added all four of its ports with the same names; unplugging the X-Touch removed its ports. Reopening an input on replug (the monitor does this) is still to be seen live; step 2 needs it.

## Step 2 notes (2026-11-29)
- **Played live:** KeyLab → INTEGRA-7 through `tormix-cli midi route` (straight, `--transpose 12`, `--in all`, Ctrl-C with held chord + pedal). The user: "worked like a charm".
- **Added beyond the plan:**
  - Loop protection: a track never sends to the device a message came from (input and output with the same name and index).
  - Identical outputs within one incoming message are sent once (layers on one module/channel don't double clock or CCs). A shared output note is released only when its last key is.
  - Pitch bend is reset along with the pedal when a track stops playing.
- **Panic goes only to outputs that tracks use,** never to every port: pitch bend moves X-Touch faders (Mackie), and the Quantum has a Control port. `tormix-cli midi panic` without `--out` skips control-surface ports.
- **Threading:** the engine uses one mutex around rig + router + outputs, held only while routing or sending. That was simpler than an atomic snapshot plus a queue, and fast enough.
- **Setup channel:** program/volume/pan go out on the out channel, else the in channel, else 1.
- **Setup on new outputs:** `midi route` sets volume and pan to "don't send", so it never changes a module's levels.
- **Scarlett 18i20 USB MIDI In receives MIDI clock** (~120 BPM) and active sensing from whatever is on its DIN input. Tracks block clock by default.

## Step 3 notes (2026-11-29)
- **Port identity:** `PortRef` = name + USB location when known, else name + index. Ports with the same name are numbered in USB-location order.
  - `resolvePorts` points a rig at the connected ports. Rules:
    - A rig file written without locations gets them filled in.
    - A single device moved to another USB socket is found again.
    - A track whose twin unit is unplugged waits; it never takes the other unit.
  - The engine resolves on `setRig` and after every port change. `poll()` returns true when the rig's refs changed, so the UI must re-read `rig()`.
- **rig.json:** in `platform::prefDir()` (new in libmixer; the same folder SDL gives the desktop app). Read tolerantly: defaults for missing fields, numbers clamped, duplicate ids renamed.
- **Instrument profiles:**
  - Built in: GM (no bank select), GS, XG (with drum kits), Analog (sends no program, CC7 or CC10), and the **Roland INTEGRA-7 with all 6023 presets**.
  - The INTEGRA-7 list comes from the user's own `cubase_patchnames` project (presets read from the device over sysex, used in Cubase), converted by `tools/convert_cubase_patchnames.py` into `libmidi/profiles/integra-7.json` and embedded in the build.
  - The 64 Studio Sets are not in the patch list: they are user memory. **Done (2026-11-29):** a track can load a Studio Set instead of a patch (bank 85/0 + program change on control channel 16; profile `scenes`). The app reads their names from the INTEGRA (catalog 0F 00 03 02, bank 85/0) and the loaded Studio Set's parts (RQ1 18 00 2n 00: receive channel, switch, tone bank/program, level), and shows which parts the track's channel plays. `tormix-cli midi integra sets` prints the same. The user's experience: picking a patch per channel can't give the layered Studio Set sounds.
  - A profile's `ports` list makes it the default for that output (INTEGRA-7).
  - **Profile file format** (`"format": "tormix-instrument"`): see the comment in `libmidi/src/profile_file.cpp`. Step 5 imports (MIDNAM, .ins, CSV) convert to this format.
- **Setup rules:** bank select goes out only together with a program change. Changing a track's profile resends its setup.
- **Live test passed:** `midi route --patch "Full Grand 1" --save rig.json`, change part 1 on the panel, `midi run` switches it back. (The first try looked like a failure only because the INTEGRA-7 display showed part 5.)
  - A virtual port (`OQM Test Sink`, python-rtmidi from `../cubase_patchnames/.venv`) confirmed the bytes: `B0 00 59`, `B0 20 40`, `C0 00`. That's a handy way to check output without hardware.
- **Not swapped:** Roland's INTEGRA-7 MIDI Implementation puts SN Acoustic on MSB 89. `[bank: do swap value bytes]` in the user's Cubase script is about how Cubase reads its script columns, not what the device expects.

## More device profiles (2026-11-29)
Roland documents are downloaded to `vendor-docs/`, which git ignores (copyrighted). Text extraction: pypdf + cryptography in a scratch venv.
- **Instruments page** (Tools > Instruments, 2026-11-30): which sound lists each output device offers (rig `portInstruments`); a track's Instrument shows only those. Defaults: the device's own list (by port name, or a list named like the device), else GM/GS/XG/notes only. Imported lists are files in `Instruments/` next to the rig.
- **Built in now** (from `tools/make_roland_profiles.py`, each fact cited in its header):
  - **MC-101:** program change switches **clips** 0–15 on a track channel and scenes on the control channel. There is no sysex, so its tones can't be selected over MIDI. The profile has Clip 1–16 plus CC names (knobs = CC 80–83).
  - **SE-02:** CC0 0–3 = banks A/B/C/User, program 0–127, 512 numbered patches (no names on the unit). CC7 yes, pan no. 51 knob CCs.
  - **TD-25:** program 0–35 = 36 kits (firmware 1.10+). **Checked on the unit (2026-11-30):** program = (variation − 1) × 6 + drum type (the dial turns through the types, pushing it changes the variation): PC 0 Custom Maple, 1 Rock Stage, 6 Pop, 14 Metal Live. It receives only over USB (the DIN socket is MIDI OUT only), channel 10. Pad notes: Roland's V-Drums default map, 12 confirmed by playing; CC 4 hi-hat pedal, CC 16/17/18 snare/ride/AUX position. No SysEx (Identity only), so kit names can't be read.
- **The build embeds every `libmidi/profiles/*.json`** (generated table). Adding a device = adding a file.
- **To do:**
  - **GR-55: done (2026-11-30)**, guitar mode. Built in (`tools/make_gr55_profile.py`): preset names from GR FloorBoard's `midi.xml` (checked against the PDFs). Program change ("FIX"), captured with PC TX on: bank MSB + PC on a running index, LSB 0; user 01-1..99-3 = 0-296 (MSB 0-2), LEAD/RHYTHM/OTHER 01-1..40-3 = 2048-2407 (MSB 16-18). The unit's order is LEAD, RHYTHM, OTHER, USER. SysEx (from FloorBoard): model 00 00 53, device 10; user name k at `20+k/128 k%128 00 01`, 16 characters; presets aren't readable. **Never request past 22 28**: that crashed the unit. Tools > SysEx asks for the 297 names (one request each, about 30 s).
    - **USB:** the GR-55 freezes when no app on the Mac has MIDI open (nothing reads its USB MIDI). Tormix opens every input, so start Tormix before plugging it in. Not the driver (RDUSB0127 1.0.6, the latest) or hubs.
  - **Sysex extractors in `../cubase_patchnames`:**
    - D-05: **done (2026-11-30)**. Built in (`tools/make_d05_profile.py`): bank MSB 87, LSB 0-7 = U1-U8, 8-13 = P1-P6, program 0-63; preset names from the Sound List; factory user names from the user's new unit (U1-U6 copies of P1-P6 with 18-character names, U7-U8 "Init Patch"). Own patches: import one user bank per bulk dump (Tools > SysEx; the dump doesn't say which bank, the user picks). The D-05's bulk dump uses the Roland handshake (WSD/DAT/EOD, each answered with ACK), which the SysEx window answers.
    - U-110: **done (2026-11-30)**, from a real dump in Tools > SysEx: 64 patches, two DT1 messages each at 02 pp 00 (model 23, 3-byte addresses, 4-bit halves low first, name at bytes 4-13). A patch is a whole-module setup: program change on the control channel 16 (profile `scenes` with imported names). `libmidi/src/sound_import.cpp`.
    - GX-700: **done (2026-11-30)**, asked over RQ1 (iRig MIDI 2, device id 00 = channel 1; no Identity reply). Model 79, 4-byte addresses. It ignores the requested size and sends whole patches: 14 DT1 per patch at `pp ss 00 00` (ss 00-0D), name = 12 ASCII characters at offset 0E of the first; a request with size `00 63 0D 7F` returns 100 patches (about 56 s per area). User 1-100 at `00`, preset 101-200 at `01`, system at `02 00 00 00`, program change map at `02 00 01 00`-`02 00 02 7F` (128 entries, 2 nibbles high first, value = patch 1-200). No bank select: the profile is the 128 programs named "patch name" through the map; preset names (ROM) are built in. Tools > SysEx > "Ask for" sends the three requests one after another. Both manuals are scans: OCR in `vendor-docs/*.ocr.txt` (`vendor-docs/ocr.swift`).
  - **MidiVerb 4: done (2026-11-30).** Alesis hosts the Reference Manual and Program Chart (alesis.com/products/view/midiverb4, in `vendor-docs/`). Built in (`tools/make_midiverb4_profile.py`): 128 Preset names; CC0 0 = Preset bank, 1 = User bank, then the program (Program Change Enable "On"; checked on the unit, channel 14, on MIDISPORT 1 B). User names come from the panel dump (UTIL page 6, Send MIDI Sysex: All): `F0 00 00 0E 11 <ch-1> 03`, 128 programs x 42 bytes, name at bytes 2-9 (worked out from a real dump; not documented). The same press also sends `00` system, `01` Program Table (264 bytes) and `02` edit buffer.
  - **MC-101 (2026-11-30):** on MIDISPORT 2 B. Its MIDI OUT needs `TxMIDI Out` ON per track (SHIFT + TRACK SEL). If a MIDISPORT 2x2 input seems dead, check its front-panel thru button: in thru mode it passes MIDI IN to OUT and sends nothing to the computer.

## Step 4 notes (2026-11-29)
- **Desktop:** `PAGE: Mixer | MIDI` switch (saved as `view` in layout.json, shortcut V; `--view` and `--rig` flags). The MIDI page works without a mixer connection.
  - Shared drawing helpers moved to `apps/tormix/ui_common.*` (strip colors, captions, Inset, palette, `Toolbar`).
  - `midi_view.*` owns the `Engine`, edits a copy of the rig, commits once per frame after drawing, and autosaves after 1 s.
- **MIDI page:**
  - Toolbar: Add track, Panic, Port names (import from Cubase), rig file.
  - Left panel: inputs (light + All MIDI In tick) and outputs; right-click a port to name it.
  - Track strip: header (right-click: name, color, duplicate, move, delete), On/M/S, PLAYED FROM + channel, PLAYS + channel, SOUND (profile + patch browser), KEYS (transpose, range), VELOCITY, message filter, pan knob + volume fader ("not sent" until touched).
- **Port names** (`Rig::portNames`, per direction):
  - Import from Cubase/Nuendo `Port Setup.xml` (macOS `~/Library/Preferences/Cubase N/`, Windows `%APPDATA%\Steinberg\Cubase N_64\`).
  - Matched by CoreMIDI unique id (`PortInfo::uniqueId`).
  - Fallback by system name when the id changed, but only for a port with no twin and no Cubase name for its current id.
  - Cubase 15 here gave: U110 / MidiVerb 4, TD-25 / GR-55 (the two MIDISPORTs), D-05 (Scarlett), SE-02 (Quantum MIDI, via the fallback).
- **INTEGRA-7 expansions** (`tormix/midi/integra.hpp`):
  - Catalog request (RQ1 `0F 00 04 02`, from cubase_patchnames) for the first patch of each of the 19 expansions; only loaded ones answer with a name.
  - The app checks in the background 1 s after the INTEGRA-7 connects. The patch browser hides or greys patches of expansions that aren't loaded ("Loaded only", "Check again").
  - Bank ranges per expansion are tested against all 6023 presets.
  - The user's unit (2026-11-29): SRX-05, ExSN1, ExSN2, ExSN3.
- **Engine additions:** activity counters (lights), `sendTo`, `takeSysex`; `Routed::track`.
- **The user's verdict:** "this was cool. I think it has potential for ... well me!"

## Open questions to ask the user first

## Open questions to ask the user first
1. ~~Their MIDI gear~~ (answered above). Optionally ask which modules they want first, to test patch-chart import with a real file.
2. ~~Volume~~ **Answered: CC7.** The track volume sends CC7 to the module. The mixer-channel link stays a later extra (step 5), as an option.

## Working conventions (from earlier sessions)
- Commit only when asked. Git identity is `Piano <piano@localhost.invalid>`; never use the user's real email. End commit messages with the Co-Authored-By line.
- Live tests: explain the steps first, start recording or watching only after the user says "go".
- Ask before writing to the real Quantum; read-only checks are fine.
- "show me" = launch the desktop app (mock backend unless asked otherwise).
- UI must be obvious to someone who hasn't seen the code: plain words, tooltips, and no jargon like "flip".
- Build: `cmake --build build`. Tests: `ctest --test-dir build` (doctest, `tests/`). C++23 with warnings on (`tormix_warnings`); keep the build free of warnings.
