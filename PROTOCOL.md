# Quantum HD 8 – ucdaemon protocol notes

These notes come only from watching network traffic between Universal Control and `ucdaemon` on macOS, and from our own client connecting to it. No binary disassembly was used.

Observed setup: Universal Control on macOS, Quantum HD 8 firmware v3.03 (build v3.03.112204).

## Transport
- `ucdaemon` runs as root and listens on **TCP 49154**, on `127.0.0.1` *and* the LAN interface.
- The client also opens a **UDP** port and announces it in a `UM` packet. The daemon sends meter data there.
- Universal Control also has UDP *:47809 open. That is the UCNET discovery port: the daemon
  announces `DA` packets there ("UC 00 01", its TCP port where the length would be, "DA", the
  endpoint, then a u32 kind and a name). Kind 2 is a device ("Quantum HD 8/771", "AUD", serial).
  On Windows the daemon is the "PreSonus Hardware Access Service" (no fixed port, 49670 when
  captured), and it also announces software endpoints, kind 0 ("OBSRemoteAdapter", "DAW"),
  which are not the mixer.

## Framing (TCP and UDP)
```
"UC" 00 01 | len:u16 LE | type:2 ASCII | cbytes:4 | payload
```
- `len` covers `type + cbytes + payload`.
- `cbytes` = `[src_id, 00, dst_id, 00]`. The daemon swaps the two IDs in its replies. The *dst* byte picks the endpoint inside ucdaemon:

| endpoint | meaning |
|---|---|
| `0x65` | MIDI endpoints (`UpdateMidiEndpoints`) |
| `0x67` | device list (`UpdateDevices`, `InvokeMethod`) |
| `0x66` | **the Quantum HD 8 mixer session** (`Synchronize`, `PV`, meters) |

- The client picks its own src ID. Universal Control uses `0x69`/`0x64`/`0x6a`.

## Packet types seen
| type | dir | payload |
|---|---|---|
| `UM` | C→D | `u16 LE` UDP port for meters. The cbytes are `00 00 <endpoint> 00`. |
| `JM` | both | `u32 LE` length + JSON (`Subscribe`, `SubscriptionReply`, `InvokeMethod`, `MethodResponse`) |
| `ZM` | D→C | `u32 LE` **compressed** length + zlib-compressed **JSON** (`Synchronize`, `UpdateDevices`, `UpdateMidiEndpoints`). The inflated size is not sent. |
| `KA` | C→D | keep-alive, empty payload. Universal Control sends one about every 1.5 s per endpoint. |
| `PV` | both | parameter value: `path\0` + `00 00` + `f32 LE` |
| `PC` | both | color value: `path\0` + `00 00` + 4 color bytes (see "Channel colors") |
| `PS` | both | text value: `path\0` + `00 00` + UTF-8 text + `\0` (names: `line/chN/username`, `aux/chN/username`) |
| `FR`/`FD` | C→D / D→C | file request and data (scene list, for example `FR` "Listscene" → JSON file list) |
| `MS` | D→C (UDP) | meter levels (`"levl"`), 171-byte datagrams, about 340/s. See "Meters". |

## Session handshake (endpoint 0x66)
1. `UM` with cbytes `00 00 66 00`, payload = our UDP port.
2. `JM` with cbytes `<id> 00 66 00`:
   ```json
   {"id":"Subscribe","clientName":"...","clientInternalName":"...","clientType":"Mac",
    "clientDescription":"...","clientIdentifier":"...","clientOptions":"...","clientEncoding":23106}
   ```
   The daemon accepts any client name. It doesn't have to be "Universal Control".
3. The daemon replies with `ZM {"id":"Synchronize", ...}` (about 33 KB of JSON) and then `JM SubscriptionReply`.
4. The client sends `KA` regularly. Parameter changes from either side then arrive as `PV` messages.

## State tree (`Synchronize`)
```
children:
  global   values: mainOutVolume, mainOutVolumeLink, phones1_src, phones1_volume,
                   phones2_src, phones2_volume, spdifSource, mute, dim, dimLevel,
                   muteButtonMode, mixerMode, ledBrightness, adatEnable,
                   speakerSelectMode, speakerA, speakerB, buildNumber
           strings: enum labels per value (e.g. mixerMode: Mixer Bypass / Analog + ADAT / Analog)
  line/ch1..ch36   inputs: In 1-8, S/PDIF 1-2, ADAT 1-16, USB 1-10
           values: chnum, name, username, select, mute, solo, volume, pan, stereopan,
                   link, linkmaster, aux1..aux14, preampactive, trim, preampgain,
                   48v, hpf, autogain, autogainStatus, pad, clip, disabled, icon_id, color
           ranges: volume {min -96, max 10, units gain, curve fader},
                   preampgain {min 0, max 75, curve linear}
                   trim: no range given; Universal Control shows -12..+12 dB (0.5 = 0 dB)
  aux/ch1..ch14    outputs / cue mixes (Out 3/4 ...): volume, mute, mono, username, ...
  main/ch1         Main L/R: volume, mute, mono, ...
```
- Every value travels **normalized 0..1** as f32. The `ranges` section gives the engineering units and the taper curve.
- Parameter paths are `<section>/<chN>/<value>`, for example `line/ch5/48v` or `line/ch8/volume`.
- `global` values are probably `global/<value>` (not seen in a PV yet).

## Linking behavior
- When a channel is part of a stereo link, the daemon **echoes a PV for both channels**. A change to `ch8/volume` comes back as both `ch7/volume` and `ch8/volume`.
- Setting `line/chN/link = 1` makes the daemon update `link`, `linkmaster`, `pan`, `stereopan` and `mute` on both channels of the pair.

## Stereo width of a linked pair
- `line/chN/stereopan` **is the width** w (0..1) of a linked pair, on both channels. The two `pan` values stay **symmetric**:
  `left = 0.5 - w/2`, `right = 0.5 + w/2`. So `w = 1` is hard L/R and `w = 0` is both centred (mono).
- Universal Control sends `pan` and `stereopan` for both channels on every step of its width control
  (seen 2026-11-28 on the Integra7, 106 updates each). An earlier capture only looked at the pans (`left + right = 1.0` every time).

## Fader resolution (`volume`, curve `fader`)
- Moving a channel fader in Universal Control broadcasts `volume` only in **steps of 1/68**: there are 69 positions, k/68 for k = 0..68.
  Every value in `captures/fader-db-watch.txt` is an exact multiple of 0.0147. 0 is -inf and 1.0 is +10 dB (the range max).

## Fader taper (curve `fader`)
Measured on 2026-11-28 with `tools/fader_sweep.py`, which sets steps one at a time while the readout in Universal Control is noted.
The curve is **piecewise linear** in dB:

| Normalized | dB | Slope |
|---|---|---|
| 68/68 → 32/68 | +10.00 → -9.98 | 0.555 dB per step (2.22 per 4 steps, exact) |
| 32/68 → 8/68 | -9.98 → -37.82 | 1.16 dB per step |
| 8/68 → 4/68 | -37.82 → -47.25 | not measured in between (5–7/68) |
| 4/68 → 1/68 | -47.25 → -57.51 | about 3.42 dB per step |
| 0 | -96 (shown as -inf) | range min |

- Unity (0 dB) is at 50/68 (reads +0.01 dB).
- All readings: 68 +10.00, 64 +7.78, 60 +5.56, 56 +3.34, 52 +1.12, 51 +0.57, 50 +0.01, 48 -1.10, 44 -3.32, 40 -5.54,
  36 -7.76, 32 -9.98, 28 -14.60, 24 -19.24, 20 -23.89, 16 -28.53, 12 -33.17, 8 -37.82, 4 -47.25, 2 -54.08, 1 -57.51, 0 -96.
- Implemented in `libmixer/src/taper.cpp`. Steps 3 and 5–7 are interpolated, so they may be off by up to about 2 dB.

## Channel colors (`line/chN/color`, `main/ch1/color`, ...)
- In `Synchronize` the color is an **integer** (for example 4291439359). It doesn't fit a float exactly, so keep it as an integer.
- Changing a color in Universal Control does **not** send a `PV`. The daemon sends a **`PC`** packet instead:
  `line/ch23/color\0` + `00 00` + 4 bytes. Read as u32 LE, those bytes are the same integer that `Synchronize` reports.
- Byte order: the u32 is `0xAABBGGRR` (red in the low byte, alpha in the high byte). On the wire that's the bytes R, G, B, A.
  A color of 0 (alpha 0) means no color is set. Linked pairs share one color.
- Captured 2026-11-28 on ADAT 13 (`captures/color-probe/`): `94 2a ff ff`, `ff 2a 2a ff`, `e5 ff 2a ff`, `2a ff b2 ff`,
  `1e 2d ff ff`, `38 fc 2a ff`. That reads as purple, red, yellow, mint, blue, green, which matches what was picked. Confirmed live afterwards: picking red then blue showed up as #FF2A2A, then #1415B2.
  The last one, green, read back from `Synchronize` as 0xFF2AFC38.
- Writing: a client sends the same `PC` (R, G, B, A bytes); the daemon echoes it to every client. Universal Control repeats
  `PC` many times while its picker is open. Tested from our client on 2026-11-28 (ADAT 13 → green → back).

## Names (`PS`)
- Channel and aux names are `line/chN/username` and `aux/chN/username`. Universal Control renames with
  `PS` `line/ch23/username` + `Test13`; the daemon echoes the `PS` to every client (`captures/uc_names.pcap`).
- Tested from our client on 2026-11-28: ADAT 13 → "OQM13" → back, Loopback 1 → "OQM Mon" → back; a fresh `Synchronize` shows the new name.
- `chnum` (the hardware label, "ADAT  13") is read-only; names from the device are padded with double spaces.

## Meters (`MS` over UDP)
- The daemon sends meters to the UDP port given in `UM`, about **340 datagrams/s**, 171 bytes each.
  Read them all: a client that reads slowly only sees stale packets from its socket buffer (an earlier probe did, and
  saw "4/s" and values that never followed the fader).
- Layout: `UC\0\1`, 2 bytes (`02 c0`), `MS`, cbytes, `levl`, u16 LE offset (0), u16 LE count (66),
  then count × u16 LE levels, then a 19-byte trailer (`03 00 00 00 00 24 00 04 00 24 00 1c 00 07 00 40 00 02 00`, meaning unknown, never changed).
- Levels are **linear peak amplitude, 65535 = full scale** (dBFS = 20·log10(v/65535)). The main mix pinned at 65535 when driven
  into clipping, and inputs read above 32767.
- Slots (36 inputs on the HD 8):
  - 0–35: inputs 1–36 (In 1–8, S/PDIF 1–2, ADAT 1–16, USB 1–10), **pre-fader**: they ignore the channel fader.
  - 36–63: **aux mixes 1–14, L/R each** (aux k at 36 + 2(k-1)). A send of the Integra7 to aux 13 (Loopback 1) showed up on 60/61.
  - 64, 65: **main mix L/R**, post channel fader (they follow it and go silent at -inf). Not affected by the hardware main knob.
  - Aux 1 (Out 3/4) read the same as main while `speakerB` was on, so Speaker B probably feeds Out 3/4 from the main mix (to be checked).
- Seen on 2026-11-28 with the Integra7 on S/PDIF 1/2 at fader -12.3 dB: main = input - 15.3 dB (fader + 3 dB centre pan law).

## Aux mixes (`aux/ch1..14`, sends `line/chN/auxM`)
- 14 stereo aux mixes on the HD 8: Out 3/4, 5/6, 7/8, 9/10, ADAT 1/2 … 15/16, Loopback 1, Loopback 2. Each has `volume`, `mute`, `mono`.
- Sends (`line/chN/auxM`) come **without a range** in `Synchronize`; they behave like `volume` (fader curve, -96..+10 dB, 0 dB = 50/68).
- Sends are **pre-fader** and keep L/R apart: with the Integra7 (linked S/PDIF 1/2, fader -12.3 dB) sent to aux 13 at 0 dB,
  aux 13 L/R read exactly input 9/10; at -20 dB, exactly 20 dB less. No pan law applied.
- Default sends: USB 3/4 → aux 1, USB 5/6 → aux 2, USB 7/8 → aux 3, USB 9/10 → aux 4, all at 0 dB.
- There is **one pan per channel** (`line/chN/pan`), shared by all mixes. Universal Control's "fader flip" (faders show the
  sends to one aux) only changes its own view; its pan controls then still send `line/chN/pan`.
- Universal Control's aux strip, as seen on the wire (2026-11-28, Loopback 1):
  - headphone icon → `global/phones1_src` = that aux (enum: Main L/R, Out 3/4 … ADAT 15/16, Loopback 1, Loopback 2).
  - link icon → `aux/chN/mono` (toggles mono; nothing changes on screen).

## Monitor section (`global/*`)
- Seen in `Synchronize`: `mainOutVolume`, `mainOutVolumeLink` (enum: None, All, 1-2, 1-4, 1-6, 1-8, All + ADAT), `mute`, `dim`,
  `dimLevel`, `muteButtonMode`, `speakerSelectMode`, `speakerA`, `speakerB`, `phones1_src`, `phones1_volume`, `phones2_src`,
  `phones2_volume`, `spdifSource` (enum: Main L/R, the aux outputs, S/PDIF Out), `mixerMode` (Mixer Bypass / Analog + ADAT /
  Analog), `ledBrightness`, `adatEnable`, `buildNumber`. `global` has no `ranges`.
- `mainOutVolume` is the knob on the interface. At the bottom the daemon reports -0.0.
- Writing `PV global/<key>` works for all of these (tested 2026-11-28: mute, dim, speakerA/B, mainOutVolume, phones volumes;
  each comes back as a PV). Speaker A off sent no echo while `speakerSelectMode` was 1, although Universal Control showed it.
- Main out and phones volume share one curve (read from Universal Control's H/W Controls panel):

  | value | 0 | 0.05 | 0.1 | 0.2 | 0.3 | 0.4 | 0.43 | 0.5 | 0.6 | 0.64 | 0.7 | 0.8 | 0.9 | 1.0 |
  |---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
  | dB | -inf | -77.2 | -62.0 | -39.8 | -25.4 | -16.1 | -14.0 | -10.0 | -6.0 | -4.9 | -3.5 | -1.8 | -0.7 | 0.0 |

- Settings without labels in `Synchronize`, read from Universal Control's settings page (2026-11-28):
  - `speakerSelectMode` ("Speaker Switching"): Off, A - B, A - A + B (0, 0.5, 1).
  - `muteButtonMode` ("Mute Button"): Mute, Dim (< 0.5 = Mute).
  - `dimLevel` ("Dim Amount"): linear, 0 = -30 dB … 1 = 0 dB.
  - `ledBrightness`: shown as 0–100.
  - Universal Control's "Sends: Analog Out / Analog + ADAT" is `mixerMode`; "Main Encoder" is `mainOutVolumeLink`.
- Phones sources use the same labels as `spdifSource` without "S/PDIF Out". Universal Control's headphone icon on an aux strip
  sets `phones1_src` to that aux.

## Scenes
- Scene files are `scene/<name>.scene` on the device. Captured from Universal Control on 2026-11-28 (`captures/uc_scenes*.pcap`).
- `FR` is a file request: u16 LE request id, a 4-letter command plus argument, two zero bytes. The daemon answers with
  `FD`: the same request id, 12 header bytes (lengths), then the content.
  - **List**: `FR` "Listscene" → `FD` `{"files": [{"name": "No sound.scene", "title": "No sound.scene"}, ...]}`.
    ("Listpreset" answers an empty list; asking for a scene file by name answers an empty `FD`.)
  - **Delete**: `FR` "Dele" + "scene/OQM Test.scene" → `JM {"id": "DeletedPreset", "presetFile": "scene/OQM Test.scene",
    "presetName": ..., "presetType": "scene"}` and an empty `FD`.
- **Store** (current mix): `JM {"id": "StorePreset", "url": "presets", "presetTarget": "", "presetFile": "scene/<name>.scene"}`
  → `JM {"id": "StoredPreset", "presetFile": ..., "presetName": ..., "presetType": "scene"}`. Storing an existing name replaces it.
- **Recall**: `JM {"id": "RestorePreset", "url": "presets", "presetTarget": "", "presetTargetSlave": 0, "presetFile": "scene/<name>.scene"}`
  → `JM {"id": "RecalledPreset", ...}`. The daemon sends a `PV` for every value the recall changes, so clients stay in sync
  (tested: Integra7 fader at -20 dB came back to -12.3 dB on both channels).
- Universal Control asks for the list again after a store or delete.
- Factory scenes on this HD 8: "No sound", "Default mix".

## Open questions
- The `MS` trailer.
- Paths and values for `global/*` writes, and scene recall (`FR`/`FD`, maybe `JM InvokeMethod`).
- Which `clientOptions` flags matter (Universal Control sends an empty string).
