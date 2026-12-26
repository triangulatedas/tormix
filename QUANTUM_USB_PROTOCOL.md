# Quantum HD 8 – USB control protocol notes

These notes come only from watching USB traffic (usbmon on Linux) between Windows' "PreSonus Hardware
Access Service" (behind Universal Control) and the Quantum, the Quantum handed to a Windows 11 VM.
No binary disassembly was used. Captured 2026-12-19, Quantum HD 8 firmware v3.03.112204, Universal
Control for Windows. The captures (not in git) are in `captures/quantum-usb/`; `tools/quantum_usb_pcap.py`
decodes them. Facts marked **(guess)** are not confirmed.

Universal Control on the Mac and Windows talks to a daemon (`ucdaemon`, PROTOCOL.md); the daemon talks
to the Quantum as described here. On Linux Tormix has to be that daemon.

## The device
- USB **`1ed8:0210`** ("Fender", "Quantum HD 8"; Fender bought PreSonus), high speed, bcdDevice 3.03.
- Audio and MIDI are class compliant (UAC2, USB MIDI 1.0): interfaces 0–4. Linux' `snd-usb-audio`
  drives them; this protocol doesn't touch them.
- **Interface 5, "Quantum HD 8 Control"**, vendor class 0xff. Altsetting 1 has **bulk OUT 0x01** and
  **bulk IN 0x81** (512 bytes). The control protocol runs there. No Linux driver claims it.
- Interface 6 is DFU (firmware updates). Never touched.
- The device carries Microsoft OS 2.0 descriptors (vendor request 0xA5) giving interfaces 5 and 6 the
  compatible ID `WINUSB`, so Windows binds Microsoft's WinUSB to them: the service does plain bulk I/O.
  libusb does the same on Linux.

- **Names come from the descriptors.** The audio control interface's input terminals carry
  `iChannelNames`: the jacks' terminal names the 30 channels to the computer ("Instrument / Mic /
  Line 1" … "Mic / Line 8", "Loopback 1 Left" … "Loopback 2 Right", "SPDIF In Left/Right", "ADAT In
  1" … "16"), the USB stream's terminal the 30 from it ("Main Left/Right", "Output 3" … "10", "Reamp
  1/2", "SPDIF Out Left/Right", "ADAT Out 1" … "16"). The clock sources carry `iClockSource`
  (Internal, S/PDIF, ADAT, Wordclock). So these are read, not kept per model.

## Opening
Seen from the service, in order:
1. `SET_INTERFACE` interface 5, altsetting 1.
2. Vendor IN requests to interface 5 (`bmRequestType 0xC1`, `wIndex 5`):
   `bRequest 0`, 2 bytes → `01 00`; `bRequest 1`, `wValue 0` and `wValue 1`, 4 bytes each → `00 08 00 00`
   (2048: **(guess)** the largest message per direction).
3. Then messages on the bulk pair, below. The service starts polling the status at once.

- **Sequence numbers start at 1** after opening, and go up by one. A message with sequence 1001 as
  the first got no answer; the same message with 1 did (2026-12-19).
- **After 255 comes 1 again** (never 0): Universal Control's sequence runs 1..255, 1..255 through
  every capture. The device doesn't answer 256: Tormix lost it every 255 messages (about 9 s of
  status at 30 a second) until it wrapped as Universal Control does (2026-12-20).

## Messages
Little endian. Every message gets an answer on 0x81 with the same sequence number.
```
len:u16 | 01 | dir:u8 | seq:u32 | op:4 | target:4 | section:u32 | kind:4 | size:u32 | body
```
- `len` is the whole message. `dir` is `01` from the host, `81` in answers. `seq` counts up per message.
- `op`, `target`, `kind` are four-letter codes **stored byte-reversed** (`"PteS"` on the wire = `SetP`).
- `size` = 8 + the body's length (it counts `kind` and `size` themselves).
- The answer to a `SetP` is the 8-byte header alone (`len` 8, `dir` 81, the same `seq`): an ack.

| op | target | kind | what |
|---|---|---|---|
| `GetP` | `Appl` | `QUSt` | read the status: meters and settings (below). Request body 724 zero bytes; answer `Rply` with the data |
| `SetP` | `Appl` | `Pari` | set an int setting |
| `SetP` | `Appl` | `Para` | set a float setting, **in real units** (dB), not 0..1 as ucdaemon |
| `SetP` | `Appl` | `St32` | set a name (32 bytes, NUL padded) |
| `SetP` | (zero) | `mprm` | set mixer gains (below) |

`Pari` / `Para` / `St32` body: `ch:u32 | id:u32 | value` (i32, f32 or 32 bytes). `section` 0 is the
global settings (`ch` 0), section 1 the 36 input channels (`ch` 0..35, in ucdaemon's order: In 1–8,
S/PDIF 1–2, ADAT 1–16, USB 1–10).

## Global settings (section 0)
| id | kind | setting | values seen |
|---|---|---|---|
| 0 | int | dim / mute, **bits** | 1 dim, 2 mute |
| 1 | int | mute button mode | 0 Mute, 1 Dim |
| 2 | float | main out volume, dB | −18.48 … −16.85 |
| 3 | float | dim amount, dB | −10.0 … −10.39 |
| 4 | int | what the main encoder controls (`mainOutVolumeLink`) | 0 None, 1 1-2, 2 1-4, 3 1-6, 4 1-8, 5 All, 6 All + ADAT (corrected 2026-12-22, below) |
| 5 | int | speaker switching | 0 Off, 26 A - B, 30 A - A + B |
| 6 | int | speakers on, **bits** | 1 A, 2 B, 3 A+B (0 with switching off) |
| 7 | float | phones 1, dB | −24.87 … −27.85 |
| 8 | int | phones 1 source | **a mix number**: 0 Main L/R, 1 Out 3/4 … 12 ADAT 15/16, 13 Loopback 1, 14 Loopback 2 |
| 9 | float | phones 2, dB | −96 |
| 10 | int | phones 2 source | as phones 1 |
| 11 | int | S/PDIF out source | a mix number as phones, or 15 "S/PDIF Out" (its own USB channels) |
| 14 | int | mixer mode | 1 Mixer Bypass, 3 Analog + ADAT, 5 Analog Out ("Sends" in Universal Control's settings) |
| 15 | int | LED brightness | 55–60 |

The labels are ucdaemon's (PROTOCOL.md, "Monitor section"), matched by their order; the values seen
fit them.

**The main encoder's values** aren't in the menu's order (None, All, 1-2, 1-4, 1-6, 1-8, All + ADAT). Picked
from the top, Universal Control sent 0, 5, 1, 2, 3, 4, 6 (capture 09); on the HD 2 its screen showed "1-2"
at 1 and "All + ADAT" at 6. Until 2026-12-22 Tormix labelled 1-5 as All, 1-2, 1-4, 1-6, 1-8.

**The mixer mode shows in the output meters** (it isn't in the status, and GetP can't read it). In
the captures, every mode change: bypass (1) puts all 32 output meters at exactly 0; Analog + ADAT
(3) has every mix playing (at least the noise floor, about −169 dBFS); Analog Out (5) silences
exactly the ADAT Out mixes (5–12, meters 10–25). Only a mix with every source fully off (−145)
reads 0 when it plays, so Analog Out and Analog + ADAT with every ADAT mix's sources off look
alike; with sources at the fader floor (−96, as Universal Control leaves them) a mix shows the
noise floor and the meters tell the modes apart. Tormix reads the mode from the meters on every
status read. It keeps only the mode chosen in Tormix, to turn the mixer on again at connect when it
is off; a mode set from another computer is followed but not kept. Read this way on the HD 8 (2026-12-19): Analog + ADAT, every mix at about −169 dBFS. Turning the mixer on (to 3 or 5) makes the service send the whole gain matrix; to 1, none.
After every sample-rate or clock change the service sends ids 8, 10, 4 and 11 again; at 192 kHz it
changed the main encoder from 6 (All + ADAT) to 5 (All) and left it there.

## Rules between settings (Universal Control's; Tormix follows them)
- **Speaker switching on (id 5 ≠ 0) disables the main encoder (id 4).** Universal Control greys the
  setting out; the service sends nothing for id 4, which keeps its value. Likely because the knob then
  follows the active speakers (A/B) instead of a fixed set of outputs (not confirmed).
- **Above 96 kHz, ADAT 9–16 are disabled** (the user, from Universal Control). Going to 192 kHz the
  service also moved the main encoder from 6 (All + ADAT) to 5 (All), and didn't move it back at 48 kHz.

Tormix keeps these in the model's table (`StatusLayout::settingRules`, `rateLimits`) and says so with
a read-only `<id>.blocked` text: the reason, or "" when the setting is free.

## Sample rate and clock (standard USB audio, not this protocol)
Universal Control's sample rate and clock source are plain UAC2 requests on EP0, to interface 0's
clock entities (the descriptors' clock source 7, internal, and selector 11):
- **Sample rate:** `SET_CUR` (`bmRequestType 0x21`, `bRequest 1`) `SAM_FREQ` (`wValue 0x0100`) to clock
  source 7 (`wIndex 0x0700`), u32 Hz: 44100, 48000, 88200, 96000, 176400, 192000 (its `RANGE` lists
  these six).
- **Clock source:** `SET_CUR` `CLOCK_SELECTOR` (`wValue 0x0100`) to selector 11 (`wIndex 0x0b00`), u8:
  **1 Internal** (source 7), **2 S/PDIF** (8), **3 ADAT** (9), **4 Wordclock** (10). The host then reads each
  source's `CLOCK_VALID` (`wValue 0x0200`) and frequency; Universal Control shows them as "Sync 48.0 kHz" /
  "No Lock". With nothing connected the external ones read invalid, 0 Hz.
- Buffer size sends nothing to the device (only the Windows driver).

On Linux `snd-usb-audio` sets the rate when a stream opens and picks a valid clock itself (at plug-in:
"clock source 8 is not valid, cannot use; found and selected valid clock source 7"). The names of
sources 8–10 are also in string descriptors 26–28.

The status (`QUSt`) has neither: in capture 14 (clock and rate changed, 13 802 status reads) no byte
outside the meters changed but the main encoder. And interface 0 belongs to snd-usb-audio, so usbfs
won't pass class requests to it. On Linux Tormix reads both from the ALSA card instead (sysfs:
`<device>/<device>:1.0/sound/cardN`; card 6 "Q8" here):
- **Clock source:** the mixer control "Quantum HD 8 Clock Source", an enum with the device's clock
  names (Internal, S/PDIF, ADAT, Wordclock), in the selector's order.
- **Lock:** a card control "<clock> Validity" per clock (boolean). On 2026-12-19: Internal and ADAT
  valid (the ADAT device connected), S/PDIF and Wordclock not.
- **Rate:** only while a stream is open: `/proc/asound/cardN/pcm*/sub0/hw_params` ("rate: 48000
  (48000/1)"; "closed" otherwise). The device keeps its rate while closed, so the backend keeps the
  last one it saw.
- Above 96 kHz ADAT In and Out 9–16 are off (Universal Control greys them out); the descriptors
  still list 30 channels for every rate, so this is kept per model.

## Input settings (section 1)
| id | kind | setting |
|---|---|---|
| 0 | St32 | name ("In 1", "ADAT 3", …) |
| 1 | int | stereo link with the neighbour; set on both channels of the pair |
| 2 | float | preamp **gain**, dB (Universal Control shows it as "Gain" on In 7–8 only; the device keeps one for every input: In 1–2 had 1.0, the service wrote its own 2.0 at the reconnect) |
| 3 | float | **trim**, dB (shown as "Trim" on In 1–6) |
| 4 | int | high-pass filter on/off |
| 5 | int | pad −20 dB on/off |
| 6 | int | **auto gain**: 1 starts it. Nobody sends 0: it runs about 10 s and ends by itself (status byte +15) |
| 10 | int | **48V** on/off |

S/PDIF and USB channels only get a name. ADAT channels get 1–5 and 10, no 6.

**Linked pairs:** the Quantum applies a gain, trim, HPF, pad, auto gain or 48V sent for one channel of
a linked pair to both (the status shows both change; trim, HPF and pad seen from Tormix 2026-12-19).
The link itself (id 1) is sent for both channels.

## Mixer gains (`mprm`)
The Quantum's mixer is **a gain matrix**: 15 stereo mixes × 2 sides × 36 sources = 1080 gains.
```
SetP, target 0, section 0, kind mprm, size 0x1f0
body: 00 00 00 00 | 60 slots × { src:u8 | 00 | mix:u8 | side:u8 | gain:f32 dB } | count:u32
```
- Always 516 bytes; `count` says how many slots count (60 in a full one).
- `side` 0 left, 1 right. Off is **−145 dB**; a fader at the bottom of Universal Control sends −96.

| mix | output (Universal Control's "Returns") |
|---|---|
| 0 | Main L/R (the channel faders) |
| 1–4 | Out 3/4, 5/6, 7/8, 9/10 |
| 5–12 | ADAT 1/2, 3/4, 5/6, 7/8, 9/10, 11/12, 13/14, 15/16 |
| 13, 14 | Loopback 1, Loopback 2 (mixes recorded back into the computer) |

| src | input |
|---|---|
| 0–7 | In 1–8 |
| 8–9 | S/PDIF 1–2 (S/PDIF 1 confirmed) |
| 10–19 | USB 1–10, the computer's playback (by default USB 1/2 → Main, 3/4 → mix 1, … 9/10 → mix 4, at 0 dB) |
| 20–35 | ADAT 1–16 (by their pattern: 16 unlinked channels, centre-panned) |

The order differs from section 1's (In, S/PDIF, ADAT, USB). In Universal Control the channel faders are
mix 0; the "Sends" rows of each channel are mixes 1–14 (the highlighted return doesn't change what the
faders drive).

Everything Universal Control shows as mixer controls is turned into gains by the service; the device has
no mute, solo, pan or master fader of its own:
- **Fader / send:** the source's gain in that mix. A linked pair sends 4 gains (both sources, both sides).
- **Pan:** the gains into the two sides, the same in every mix. Centre is exactly −3 dB on each side
  (fader −96 → −99 into both); hard is 0 dB and −145. A linked pair hard-panned: left source only to
  L, right only to R. In between, Universal Control's law is close to constant power but not it
  (capture 06, In 3/4: −0.21/−15.61, −0.82/−8.04, −1.99/−4.35, −3/−3); Tormix uses constant power
  scaled to −3 dB in the centre, which agrees at the centre and the ends.
- **Mute:** the source's gains in all 15 mixes go to −145; unmute sends the old values back.
- **Solo:** in-place, in Main only: every other source's Main gains to −145.
- **A mix's master fader** (Main L/R in Universal Control) is added to every gain of that mix.
- Turning the mixer on, changing the mixer configuration, and connecting send the **whole matrix**
  (18 packets). One fader move sends one packet with 4 gains; a drag sends one every ~20 ms.
- With the mixer off ("not enabled" in Universal Control), the service sends no gains at all.

**Universal Control's default mix** (capture 04, when the mixer was turned on on a fresh Windows):
USB 1/2 into Main, USB 3/4 into Out 3/4, 5/6 into 5/6, 7/8 into 7/8, 9/10 into 9/10, at 0 dB;
every other level at the floor (−96); masters 0 dB; pairs (In 1–8 as linked, S/PDIF, USB) hard
apart, ADAT centred. That rule gives all 1080 gains of capture 04 (but In 1/2, moved before), and
those of the reconnect (capture 10) with Main's master at +0.117 dB.

**The gains can't be read back:** the status has none of them. Whoever drives the Quantum has to keep
the mix and write it all at connect (as the service does).

## Status (`QUSt`)
`GetP Appl QUSt` → a 724-byte body. The service polls it every ~6 ms (about 170/s).
- Bytes 0–143: input meters, f32 linear, 36, in section 1's order (In 1–8, S/PDIF 1–2, ADAT 1–16,
  USB 1–10). Confirmed 2026-12-19 by a microphone on ADAT 1: the 11th meter shows its signal (around
  −76 dBFS at rest), the In 1–8 meters only their noise floor (−90 to −110), S/PDIF and USB 0.
- Bytes 144–271: output meters, f32 linear, 32, all 0 while the mixer is off: a left/right pair per
  mix in mix order (Main, Output 3/4–9/10, ADAT Out 1/2–15/16, Loopback 1, 2: meters 0–29), then the
  S/PDIF output (30, 31), which follows its source and reads 0 when that is "S/PDIF Out" (its own
  channels, no mix). From the captures: a send from In 7/8 to mix k moved meters 2k and 2k+1
  (capture 12, mixes 1–7; Main in capture 05); 30, 31 dropped to 0 the moment the S/PDIF source
  went to S/PDIF Out (capture 09). Whether they are before or after a mix's master isn't known.
- From byte 280, the settings:

| byte | setting (global id) | | byte | setting |
|---|---|---|---|---|
| 280 | dim/mute (0) | | 312 | speakers (6) |
| 284 | main volume f32 (2) | | 316 | LED brightness (15) |
| 288 | dim amount f32 (3) | | 320 | firmware string ("v3.03.112204") |
| 292 | mute button mode (1) | | 336 | phones 1 source (8) |
| 296 | phones 1 f32 (7) | | 340 | phones 2 source (10) |
| 300 | phones 2 f32 (9) | | 344 | S/PDIF source (11) |
| 304 | main encoder (4) | | 348 | inputs, 19 bytes each, packed |
| 308 | speaker mode (5) | | | |

Per input (from 348 + 19 × ch, packed, so the floats are unaligned):

| offset | | offset | |
|---|---|---|---|
| +0 | gain f32 (id 2) | +12 | pad (id 5) |
| +8 | 1 = a jack in the combo socket: the preamp out of the path, the trim works ("Trim" in Universal Control); 0 = XLR, through the preamp ("Gain") | | |
| +4 | trim f32 (id 3) | +13 | link (id 1) |
| +9 | 48V (id 10) | +15 | auto gain state: 0 idle, 1 measuring, 3 done |
| +11 | HPF (id 4) | +18 | auto gain on (id 6) |

+8 (2026-12-20) follows the cable: on the user's HD 8, In 1-6 have jacks (1, Universal Control
shows "Trim") and In 7-8 balanced XLR (0, "Gain"). The network Quantum's preampactive, inverted.
Universal Control offers 48V, PAD, HPF, link and auto gain either way. +10, +14, +16, +17 read 0 on
every input, not yet known.

Universal Control (2026-12-20) offers no polarity for the HD 8 and stores no scenes for it.

There is room for 19 channels (In 1–8, S/PDIF 1–2, ADAT 1–9); checked for In 1–8.

## What the service does at connect
Every time the Quantum arrives it reads the status, then writes **its own state** back: all globals, every
input's name and settings, the mixer configuration and the whole gain matrix (some parts twice), within
about 0.3 s. The first time on a fresh Windows (the mixer off) it wrote back the values it had just read.

## Writes from Tormix (Linux)
Sent as Universal Control sends them, one message per change, each answered by an ack; the next
status read shows the value. Tried on the HD 8 (2026-12-19), each changed and put back, read back
from the status each time: LED brightness, dim amount, mute button mode, main and phones volumes,
phones 1/2 and S/PDIF sources, mute, dim, speaker switching (mode, then id 6 = 1 as the service
does) and the speakers, In 5 trim, In 7 gain, In 3 HPF, In 5 pad. 48V (2026-12-20, In 1, a jack
plugged in, the user's go-ahead): on and off, the status showed In 1 and In 2 (linked) both
change. Not tried on the device: auto gain (it sets the gain itself), the link.
- **The mix** (`mprm`): Tormix keeps faders, pans, mutes, solos, sends and masters, and sends the
  gains a change makes (the whole matrix the first time, after the mixer is turned on, and at
  every connect once it holds the mix; none while bypassed).
- **Input names** (section 1, `St32` id 0): acked; they can't be read back. Universal Control's
  names are "In  1".."In  8", "S/PDIF  1/2", "ADAT  1".."ADAT  16", "USB  1".."USB  10" (two
  spaces), written at every connect.
- **Mute and dim** are one value (id 0): Tormix sends both bits.
- **Speakers** (id 6) are one value: in "A - B" 1 or 2 (one speaker), in "A - A + B" 1 or 3 (A always).
  With switching off there is nothing to send.

## What can't be read
`GetP` works for the status only. Asked for one setting (`GetP Appl` with `Pari`, `Para` or `St32`
and a body `ch | id | zeros`), the device answers `Rply` with the zeros it was sent: tried for the
mixer mode (global 14), LED brightness (15; the status says 60), main volume (2), In 1's name and
gain (2026-12-19). So what isn't in the status can't be read back: **the mixer mode, the input
names, and the mixer gains**. Whoever drives the device keeps them, and writes them at connect.

Probed again 2026-12-19, reads only, every request body filled with a marker (`A5`) so an echo
can't pass for a reading:
- `GetP` for a single setting (`Pari`, `Para`, `St32`: the LED, whose value the status gives,
  the mixer mode, main volume, In 1's name and gain), with target `Appl` and with target 0 (the
  one `mprm` is written to): the answer is the request, marker and all.
- `GetP mprm` (target 0 and `Appl`; a record list for Main L, or all marker): the request back.
- `GetP Appl QUSt`: section 0 and section 1 give the same status, byte for byte; sections 2–5,
  8, 16 and 255 get a bare ack. `QUSt` with target 0: the request back.
So the firmware answers one read, the status; any other `GetP` comes back as sent. In the
captures (all 14, 409 515 reads) Universal Control's service never asks for anything else
either, and the device never sends anything it wasn't asked for: each of its 2 829 acks answers
one of the service's 2 829 writes. A read for a kind not tried here can't be ruled out from the
wire alone.

**Powered up without a computer** (the user, 2026-12-20): the HD 8 keeps the last mix it was
sent and plays it.

## Not seen yet
- The speaker A/B bits' meaning in each switching mode.
- Universal Control's "Device Mode" setting: greyed out on the HD 8, and on the HD 2 (firmware 3.03, where
  it shows "Full"; 2026-12-22). From search results on the Quantum HD software manual (not checked on
  the units): it is the unit's own "Mobile Mode", chosen on the unit (hold the knob for its Settings
  screen). "Off", for macOS, Windows and iOS, has no limits; the Android modes give fewer channels (2 inputs on
  the HD 2, 8 on the HD 8). "Full" is probably "Off" **(guess)**.

## Quantum HD 2, PreSonus firmware 1.64
Read on Linux 2026-12-22, before Universal Control updated it; nothing written to it. Readings and
tools (not in git): `captures/quantum-usb/hd2-presonus-fw1.64/`.
- USB **`194f:060d`** ("PreSonus", "Quantum HD 2"), bcdDevice 1.64. Interfaces as the HD 8's: 0-4 audio
  and MIDI, 5 control (bulk 0x01 / 0x81), 6 DFU (its descriptor: download only, no upload).
- **24 channels each way.** In: Instrument / Mic / Line 1-2, Loopback 1-2 (stereo), S/PDIF, ADAT 1-16.
  Out: Main, Output 3-4, Reamp 1-2, S/PDIF, ADAT 1-16. Clocks: Internal, S/PDIF, ADAT (no Wordclock).
- **The channel count follows the rate**, one altsetting each: 24 at 44.1/48 kHz, 16 at 96, 8 at 192
  (capture tested; 88.2 and 176.4 follow from the packet sizes). ALSA lists every rate for all three,
  but opening another combination fails.
- **Same protocol:** vendor requests answer `01 00` and 2048 twice, and `GetP Appl QUSt` works. The
  answer is as long as the request's body; the status fills the first 670 bytes. No firmware string.

Status bytes. The firmware leaves its struct's padding as the request had it, so a request filled with
`A5` shows which bytes it writes:

| byte | what |
|---|---|
| 0-255 | meters f32 linear: 0 and 4 are In 1 and 2 (confirmed); the others 0 so far, not known |
| 256 | dim/mute; 2 = mute (confirmed at the device) |
| 260 | main volume f32 dB (confirmed) |
| 264 | dim amount f32, -10 **(guess)** |
| 268 | phones volume f32 dB (confirmed) |
| 272 | never written |
| 276, 280 | 0, not known |
| 284 | LED brightness, 100 **(guess)** |
| 288 | In 1, In 2: records of 24 bytes (below), room for 8; bytes written: 0-8, 12-14, 16-21 |
| 480 | 16 records of 12 bytes: ADAT 1-16 **(guess)**; bytes written: 0-3, 8-9 |

Per input (288 + 24 x ch), from the buttons and knobs on the unit:

| offset | what |
|---|---|
| +0 | gain f32 dB, in 0.5 dB steps; 0 to 11 seen (both inputs) |
| +8 | 48V (In 2, on and off) |
| +16, +20 | auto gain: both went to 1 at the Auto button and back to 0 1.1 s later (In 2); which is the state and which the switch isn't known |

The Input 1 / Input 2 select buttons show nowhere in the status. Nothing arrived on the "Control" MIDI
port for any button or knob. The volume knobs step through the same dB values as the HD 8's.

**An input with nothing plugged in seems to be off:** until line cables went in (16:47:07 In 2, 16:47:10
In 1, by the meters), captures were exact digital silence, the meters exactly 0, and presses of 48V,
Auto and Input 1/2 changed nothing in the status, while the volume knobs and mute worked. No settings
byte changed when the cables went in, so a meter that isn't 0 is the only sign of a plug found so far.
Seen once; not tried by unplugging, nor with a microphone on XLR.

## Quantum HD 2, Fender firmware 3.03
From the recording of the update and the 35 s after it (Universal Control in the VM, 2026-12-22):
- USB **`1ed8:020c`**, bcdDevice 3.03; firmware string "v3.03.112204", the same as the HD 8's.
- **The status has the HD 8's layout**, not 1.64's: 724 bytes, main volume at 284, dim amount 288, phones 1
  296, main encoder 304, LED 316, firmware 320. In 1 and 2 are meters 0 and 1. The input records (348 +
  19 x ch) were all 0 in this recording, so their offsets aren't checked on the HD 2 yet.
- **24 inputs in section 1:** In 1-2, S/PDIF 1-2, ADAT 1-16, USB 1-4 (the names Universal Control sends).
  All but S/PDIF and USB get ids 1-5 and 10; only In 1-2 get 6 (auto gain).
- **At connect** the service reads the status, then writes globals 0-3, 5-7, 14, 15 and every input's name and
  settings, as on the HD 8. Never ids 4 (main encoder), 8-11 (phones sources, phones 2, S/PDIF source).
  The mixer mode was 1 (bypass), so no gains were sent.
- **The gain matrix keeps the HD 8's numbers, with gaps** (the whole matrix, sent when the mixer was turned
  on: 10 packets, 576 gains): sources 0-1 In, 8-9 S/PDIF, 10-13 USB 1-4, 20-35 ADAT; mixes 0 Main, 1 Out
  3/4, 5-12 ADAT Out, 13-14 Loopback. No mixes 2-4, and none for Reamp. Section 1 has no gaps (0-23).
  Default mix: USB 1/2 into Main, USB 3/4 into Out 3/4, 0 dB.
- **Output meters** keep the HD 8's places: with the mixer on, those of mixes 2-4 (160-183) read 0, the rest
  the noise floor.
- After turning the mixer on (id 14 = 3) the service wrote ids 8 = 0, 4 = 1 and 11 = 0.
- **Settings in Universal Control:** Sends (Analog Out, Analog + ADAT), Main Encoder, Speaker Switching, HP1
  Source, S/PDIF Source, Mute Button, Dim Amount, LED Brightness. One phones output. Main Encoder
  has None 0, All 5, 1-2 1, All + ADAT 6 ("All" from the menu's order **(guess)**). HP1 and S/PDIF sources are mix
  numbers (1, 5, 6, 12, 13, 14 sent; S/PDIF Out 15). Speaker switching, mute button, dim and LED as the HD 8.
- Choosing None for the main encoder also sent mute on (id 0 = 2).
- **Channels by rate** as 1.64: altsettings of 24, 16 and 8. Which ones go is taken to be the last: ADAT 9-16
  above 48 kHz, all of ADAT above 96 **(guess)**.
- **Input records** as the HD 8's: gain at 348, HPF +11 and pad +12 (In 1, from Universal Control).
- **Input meters keep the HD 8's places**, gaps included: a tone on USB 1 (Linux) showed on meter 26, In 1-2 are
  0 and 1; S/PDIF at 8-9 and ADAT at 10-25 follow from that **(guess)**.
- **Bypass isn't "all output meters 0" while audio plays** (tried on Linux, mode written 3, 5, 1): with a tone on USB
  1 in bypass, Main left and Loopback 1 left show it and the others read exactly 0; with the mixer on, every
  mix the mode feeds shows at least its noise floor. Tormix takes it as bypass when at least half of the
  always-fed mixes' sides read 0. Not tried on the HD 8.
- After the VM gave it back the mixer was off, though the service had left it on. Why isn't known.
  The user also often finds it off after booting Linux. Tormix keeps the mode chosen in it and turns the
  mixer on again at connect.

## Firmware update (HD 2, 1.64 to 3.03, recorded 2026-12-22)
USB DFU 1.1 with one vendor step. Recorded only; Tormix does none of this. The firmware is Fender's: the
copy in `captures/` must not go into git or a release.
1. `DETACH` (`0x21`, request 0, `wValue` 2000) to interface 6. The device re-enumerates as **`194f:060e`
   "Quantum HD 2 BOOTLOADER"**, one DFU interface (0) with three altsettings, the first "DFU Target:
   Application", the last "DFU Target: DeviceConfig"; altsetting 0 is used.
2. Vendor OUT `0x41`, request `0xD1`, 60 bytes: `3c 00 01 00 de ad be e1 "TL#IMG#M"...`, a header for the image
   (fields not worked out). Then vendor IN `0xC1`, request `0xD2`, 4 bytes: 0.
3. `DNLOAD` blocks of 4096 from `wValue` 0, a `GETSTATUS` after each until dfuDNLOAD-IDLE; the first took
   30 s (erasing, **(guess)**), the rest 10 s. 2 258 684 bytes in 552 blocks, then an empty block.
4. `DETACH` to interface 0; after about 5 s it comes back as `1ed8:020c`.
