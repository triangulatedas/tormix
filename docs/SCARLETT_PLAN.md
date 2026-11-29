# Focusrite Scarlett 18i20 2nd Gen

Started 2026-11-29. Second mixer device next to the Quantum.

## The device

- Scarlett 18i20 USB, USB `1235:8201`, firmware 1653.
- Audio is class compliant on macOS (Apple's driver). Mixer, routing and meters go through a separate vendor interface, **"Focusrite Control", interface 5** (class 255, one interrupt IN endpoint). Apple's audio driver leaves it alone; Focusrite Control 2 opens it while it runs, so the two can't run together (registry rule: FC2 is *Conflicting*, like a DAW for the X-Touch).
- Focusrite Control 2 supports this unit as a beta (release 1.1081.0+).

## Its role in the rig (confirmed 2026-11-29)

An **8-channel ADAT expander for the Quantum**: synths on Analogue in 1–8, which go out over ADAT 1–8 (and line outs 1–8). Standalone mode keeps that routing without a computer. First probe: mixes C–F hold Focusrite's default headphone mixes but nothing routes them to an output.

So what matters most from Tormix: input names and meters, the routing (what goes to ADAT and the line outs), standalone mode. Its internal mixer comes second.

## Protocol

Our own implementation (`backends/scarlett2`), written from the protocol as documented by the Linux kernel driver `sound/usb/mixer_scarlett2.c` (Geoffrey D. Bennett et al., GPL-2.0). Only facts are taken (command numbers, packet layout, port ids, offsets); no code.

- Request: class control OUT, bRequest 2, wIndex 5: 16-byte header (cmd u32, size u16, seq u16, error u32, pad u32) + payload.
- The device ACKs on the interrupt endpoint (8 bytes, bit 0), then the answer is read with class control IN, bRequest 3.
- Init: IN bRequest 0 (24 bytes), then `INIT_1` and `INIT_2` with seq 1; `INIT_2` returns the firmware version.
- 18i20 Gen 2: 49 routing sources (8 analogue in, 2 S/PDIF, 8 ADAT, 10 mixes, 20 playback), 56 destinations (10 line outs, 2 S/PDIF, 8 ADAT, 18 mixer inputs, 18 recording channels). Mixer: 10 mixes × 18 inputs, gain 8192 = 0 dB.
- Settings (GET_DATA offsets): dim/mute 0x31, line out volume 0x34 (s16 dB), mute 0x5c, "follows monitor knob" 0x66, monitor knob 0x76, standalone 0x8d.

## Steps

1. **Read-only probe** (done, worked on the real device) (`tormix-cli scarlett probe [--meters]`): init, clock, monitor section, line outs, routing, mixes, meters. The client refuses any command that changes the device (`Client::allowWrites` off; tested).
2. **In the app, read-only** (done, tested live 2026-11-29): the Scarlett as the mixer's ADAT expander. Its input levels show on the mixer's ADAT strips (names from the mixer), a toolbar icon and warnings (clock, empty ADAT out, lost), an "ADAT expander" window (feeds ADAT 1-8 or 9-16), steps aside while Focusrite Control runs. Meters: each source is valid only at the first destination it feeds in meter order; the values at later destinations wander 5-30 dB low.
3. **Writes, with the user's OK** (routing and standalone done, tested live 2026-11-29): a source picker per ADAT output, "Inputs 1-8 to ADAT 1-8", the standalone switch; `tormix-cli scarlett adat|standalone ... --write`. SET_MUX writes all three sample-rate tables (like the Linux driver); standalone is SET_DATA 0x8d + DATA_CMD 6 (also saves). Later, if wanted: mix levels/mute/pan, line out levels, dim/mute. 48V never on the controller.
4. **Two devices** (done 2026-11-29, except X-Touch banking): the Scarlett is an `IMixerBackend` (`scarlett2`); the app runs one session per device with a switcher in the toolbar, strips that adapt to what a device has, a generic routing window, and `DeviceLink`s (layout "links") for one device's outputs feeding another's inputs. The X-Touch follows the focused device; banking across devices is still open.

5. **Outputs** (done 2026-11-29, used live): per line out pair (Monitor, Line 3/4, Line 5/6, Headphones 1/2) a volume, mute and "follows the monitor knob"; Mute and Dim. A pair that follows the knob shows the knob and refuses a volume. Writes: SET_DATA + DATA_CMD activate (volumes/mutes 1, dim/mute 2, knob 3; the knob switch also writes the knob's volume and the monitor mute, like the Linux driver); then DATA_CMD 6 (save) 2 s after the last change. Dim/mute: byte 0 is **mute**, byte 1 **dim** (the probe had them swapped).
6. **The internal mixer** (done 2026-11-29, used live): Mix A–J as mixes, the strips stay the channels (inputs, then the computer's playback). A channel's level in a mix is the gain of the mixer input it is routed to; "In mix" routes it to a free mixer input or frees it, and moving the fader of a channel that isn't in the mixer adds it. SET_MIX writes one whole mix (no activate, no save); gain = int(8192 x 10^(dB/20)), -80..+12 dB in 0.5 dB steps. The Scarlett's view has Mixer | Routing (Routing by default); the X-Touch follows it like any mixer.
7. **Other 2nd gen models** (6i6, 18i8): later, untested; see docs/TODO.md.

Linux/Windows: not supported (the kernel driver / Focusrite's driver own the interface there).
