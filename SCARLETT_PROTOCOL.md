# Focusrite Scarlett 2nd gen – USB control protocol notes

Tormix's implementation (`backends/scarlett2`) is its own, written from the protocol as documented by the Linux kernel
driver `sound/usb/mixer_scarlett2.c` (Geoffrey D. Bennett and others, GPL-2.0). Only facts are taken from it: command
numbers, packet layout, port ids, offsets. No code. The meter and dim/mute notes below were checked on a real 18i20.

Known model: **Scarlett 18i20 2nd Gen**, USB `1235:8201`. The same protocol ("Scarlett 2") covers other 2nd and 3rd gen
Scarletts and the Clarett range, with other port counts and offsets; Tormix knows only the 18i20 2nd gen.

## Transport
- Audio is class compliant (macOS uses its own driver). Mixer, routing and meters go through a separate
  **vendor-specific interface** (class 255) with one **interrupt IN endpoint**. Tormix finds it by vendor id `0x1235`,
  class 255 and a known product id, and uses its interface number as `wIndex`.
- The system's audio driver leaves that interface alone. Focusrite Control 2 (and the older Focusrite Control) open it
  while they run, so only one program can use it at a time.

| step | USB transfer |
|---|---|
| request | class control OUT (`bmRequestType 0x21`), `bRequest 2`, `wValue 0`, `wIndex` = interface; data = header + payload |
| ack | 8 bytes on the interrupt endpoint; bit 0 of the first u32 LE set |
| response | class control IN (`bmRequestType 0xA1`), `bRequest 3`, `wIndex` = interface; data = header + payload |

- Other bits in the interrupt word are notifications (for example the monitor knob was turned). Tormix waits up to 1 s
  for the ack, and drops a stale ack before it sends the next request.

## Windows: through Focusrite's driver

Focusrite's driver (`FocusriteUsb.sys`) binds the whole device (`USB\VID_1235&PID_8201`); Windows' composite driver
isn't loaded, so no interface gets a device node of its own and WinUSB or libusb can't claim the vendor interface.
The driver runs the Scarlett 2 session itself (it sends the init step and keeps reading the interrupt endpoint), so a
second host sending raw requests would clash with it anyway. Its raw control-transfer IOCTLs exist only on the DFU
device the firmware updater uses.

The way in is the driver's own user-mode channel, which Focusrite's apps use through `FocusritePal64.dll`:

- The software root device `ROOT\FOCUSRITEUSBNEW\0000` (`FocusriteUsbSwRoot.sys`) has the device interface
  `{ac4d0455-50d7-4498-b3cd-9a41d130b759}\PAL`, which any user can open.
- IOCTL `0x222000`: the API version (`0x7000`).
- IOCTL `0x222008`: sends `{u64 device handle, u16 category, u16 op, u32 0}` + payload, gets back
  `{u32 status, u32 length}` + data. Category and op are the two halves of a Scarlett 2 command (category 1, op 1 is
  `GET_METER`, 0x1001). The driver adds the packet header and sequence number, waits for the ack and reads the answer.
- Category `0x400` with handle 0 is the driver itself: op 4 is its state (0x58 bytes: the device handle, the rate,
  channel counts).
- IOCTL `0x22200C`: a read that stays pending until the driver has news, then 16 bytes
  `{u32 kind, u32 bits, u64 device handle}`. Kind `0x20` is a device's notification word; 1, 2 and 8 are device-list
  changes. Tormix doesn't read it: it reads the whole state every 2 s.

`usb_win.cpp` is a `Transport` on this channel (Init 1 stays local, as the driver owns the session), so the client and
the backend are the same as on the Mac. Several clients can use the channel at once: Focusrite Control 2 doesn't block
it.

## Linux: the kernel driver's controls

The kernel's `snd-usb-audio` drives the Scarlett 2 protocol itself and offers the mixer, routing, outputs and meters as
ALSA controls (on by default for the 18i20 2nd gen in recent kernels). Tormix uses those controls instead of the
protocol (`alsa_connection.cpp`): routing by the driver's names, mix gains on its dB scale (the same grid), its "Level
Meter" (in destination order; put back into the device's meter order). The driver saves settings itself. Switching a
line out to the monitor knob sets its own level to the knob's, as described below.

## Packet
```
cmd:u32 | size:u16 | seq:u16 | error:u32 | pad:u32 | payload (size bytes)
```
- 16-byte header, all little endian. `size` is the payload length.
- `seq` goes up by one per request. A response has the request's `cmd`, `seq` and expected `size`, `error` 0 and
  `pad` 0.

## Init
1. Class control IN, `bRequest 0`, 24 bytes.
2. `INIT_1` with `seq` 1, empty payload, no answer payload.
3. `INIT_2` with `seq` 1 again; 84 bytes back. The firmware version is the u32 at byte 8.

During init a request with `seq` 1 may be answered with `seq` 0.

## Commands

| name | cmd | request payload | answer |
|---|---|---|---|
| `INIT_1` | `0x00000000` | – | – |
| `INIT_2` | `0x00000002` | – | 84 bytes |
| `GET_METER` | `0x00001001` | pad u16 (0), count u16, magic u32 (1) | count × u32 |
| `GET_MIX` | `0x00002001` | mix u16, count u16 (mixer inputs) | count × u16 |
| `SET_MIX` | `0x00002002` | mix u16, then one gain u16 per mixer input | – |
| `GET_MUX` | `0x00003001` | table u16, count u16 | count × u32 |
| `SET_MUX` | `0x00003002` | pad u16 (0), table u16, then one u32 per slot | – |
| `GET_SYNC` | `0x00006004` | – | u32, non-zero = clock locked |
| `GET_DATA` | `0x00800000` | offset u32, size u32 | `size` bytes |
| `SET_DATA` | `0x00800001` | offset u32, size u32, value (`size` bytes, LE) | – |
| `DATA_CMD` | `0x00800002` | u32 value | – |

The `GET_*` and `INIT_*` commands only read. Tormix's client refuses every other command unless writes are switched
on for that one change.

## DATA_CMD values
After `SET_DATA` the device applies a setting only when told which kind changed:

| value | applies |
|---|---|
| 1 | line out volumes and mutes |
| 2 | dim / mute |
| 3 | "follows the monitor knob" switches |
| 6 | saves the settings to the device's memory (kept when powered off); also applies standalone |

Settings changed with `SET_DATA` are lost at power-off until a `DATA_CMD 6`. Like the Linux driver, Tormix sends it
2 s after the last change. `SET_MIX` needs no `DATA_CMD`.

## Ports
Ports are typed; a port's id is the type's base plus its index (0-based). Routing entries use these 12-bit ids.

| type | base | 18i20 sources | 18i20 destinations |
|---|---|---|---|
| None (off) | `0x000` | 1 | 0 |
| Analogue | `0x080` | 8 (inputs) | 10 (line outs) |
| S/PDIF | `0x180` | 2 | 2 |
| ADAT | `0x200` | 8 | 8 |
| Mix | `0x300` | 10 (Mix A–J) | 18 (mixer inputs) |
| PCM | `0x600` | 20 (playback from the computer) | 18 (recording channels to the computer) |

- 49 sources, 56 destinations. Flat order (used for meters and routing lists) follows the table: None, Analogue,
  S/PDIF, ADAT, Mix, PCM.
- Line outs on the 18i20: 1/2 Monitor L/R, 7/8 Headphones 1 L/R, 9/10 Headphones 2 L/R; 3–6 are plain line outs.

## Routing (`GET_MUX` / `SET_MUX`)
- One u32 per entry: bits 0–11 the destination id, bits 12–23 the source id. Slot value 0 = empty.
- One source may feed any number of destinations. A destination fed by nothing reads source None.
- The device keeps **three routing tables**, one per sample-rate range. Tormix reads table 0 and writes the same
  routing to all three, like the Linux driver. `SET_MUX` must list the destinations in the device's order, and the higher
  rates have fewer PCM and ADAT channels:

| table | rates | slots, in order |
|---|---|---|
| 0 | 44.1 / 48 kHz | PCM 18, Analogue 10, S/PDIF 2, ADAT 8, Mix 18, 8 empty |
| 1 | 88.2 / 96 kHz | PCM 14, Analogue 10, S/PDIF 2, ADAT 4, Mix 18, 8 empty |
| 2 | 176.4 / 192 kHz | PCM 10, Analogue 10, S/PDIF 2, Mix 18, 6 empty |

- A partial table would disconnect the outputs it leaves out, so Tormix always writes the whole routing.
- A mix routed into a mixer input would feed back into itself; Tormix refuses that.

## Mixer (`GET_MIX` / `SET_MIX`)
- 10 mixes (A–J) × 18 mixer inputs on the 18i20. The mixer mixes its inputs, not the ports: what a mixer input
  carries is set by the routing (its destination `Mix` k).
- Gain u16, linear: **8192 = 0 dB**, 0 = off. dB = 20·log10(v / 8192).
- Tormix writes on a 0.5 dB grid from -80 to +12 dB: v = int(8192 · 10^(dB/20)), truncated; -80 dB and below = 0.
- `SET_MIX` writes one whole mix (all 18 gains).

## Settings (`GET_DATA` / `SET_DATA`, 18i20)

| offset | size | meaning |
|---|---|---|
| `0x31` | 2 | byte 0 **mute**, byte 1 **dim** (of the outputs that follow the monitor knob) |
| `0x34` | 2 per line out | line out volume, s16 dB, -127 (quietest) .. 0 |
| `0x5c` | 1 per line out | line out mute |
| `0x66` | 1 per line out | 1 = the line out follows the front-panel monitor knob |
| `0x76` | 2 | the monitor knob, s16 dB |
| `0x8d` | 1 | standalone: keep the routing when no computer is connected |

- Changing a line out's "follows the knob" switch also writes the knob's volume and the monitor mute into that line out's
  volume and mute (`DATA_CMD 1`), then the switch (`DATA_CMD 3`), as the Linux driver does.
- Standalone is `SET_DATA 0x8d` followed by `DATA_CMD 6`.

## Meters (`GET_METER`)
- One u32 per destination (56 on the 18i20): linear peak, **4095 = full scale**, 0 = silence.
  dBFS = 20·log10(v / 4095).
- Meter order on the 18i20: meters 0–17 are the recording channels (destinations 38–55), then meters 18–55 are
  destinations 0–37.
- A meter measures the source that feeds its destination. The device meters each source once: only the **first
  destination in meter order** it feeds reads true. The same source at later destinations reads 5–30 dB low and
  wanders. Tormix takes each source's level from its first destination and shows that level wherever the source goes.
