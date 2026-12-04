# Any audio interface: plan (draft 2)

Status: **built 2026-12-04** (all four steps; see "As built" at the end). Agreed 2026-12-01 after two rounds with the user.

Decided (2026-12-01):
- A plain interface gets **Tormix's own software mixer**.
- Software instruments are **switched off above a latency limit**; the limit is a
  setting.
- This comes **before the Windows/Linux port**. The user builds a more or less
  feature-complete macOS version first and ports it after.
- The latency limit defaults to **20 ms** ("above that it gets uncomfortable").
- The Quantum and the Scarlett are Tormix's **native** interfaces and keep their own
  backends and hardware mixers; the software mixer is for other devices.
- **Devices without inputs** (the Mac's speakers, a monitor's audio) are not Tormix's
  concern: hidden.

## The wish

Today Tormix controls the Quantum (UCNet) and the Scarlett 2nd gen (its USB control
interface). Someone with any other interface should still get a full Tormix: any device
Core Audio offers now, and later what Windows (ASIO, WASAPI) and Linux (ALSA,
PipeWire/JACK) offer.

## What already exists

- `libaudio` (RtAudio) opens any output device by name, at the rate it runs at, with a
  128-frame buffer; software instruments play into its stereo pairs.
- Devices are `IMixerBackend`s; the app adapts strips to what a device has.
- On this Mac, a plain test device is at hand: **INTEGRA-7 48kHz** (its USB audio), as are
  the Mac's own outputs.

## The idea: a "system" backend with a software mixer

A new backend, `system`, makes every audio device Core Audio lists into a Tormix device,
except the devices a native backend already controls (the Quantum and the Scarlett) and
devices without inputs. Each one gets:

1. **Its channels:** inputs and outputs by the names Core Audio gives them, renamable
   (names kept in Tormix's layout, as for the Scarlett).
2. **Meters** of its inputs.
3. **Tormix's software mixer:** the device's inputs (and Tormix's own instruments) as
   strips with fader, pan, mute and solo, into a Main mix and aux mixes on its output
   pairs. In the app it looks and works like the Quantum's mixer: same strips, X-Touch,
   MPC screen and selection. Only the "Stored on the device" parts (names, scenes) are
   Tormix's own.
4. **Its own controls,** where the driver has them: per-channel volume and mute. Most
   interfaces have only a master volume, or nothing.

The software mixer runs in Tormix's audio stream, the one that already plays the
instruments. It opens the device for input as well as output (duplex), so the cost is
one round trip, from input buffer to output buffer.

> Pushback: the software mixer runs only for a device Tormix plays into, so **one plain
> device at a time**. Mixing two plain devices together means clock drift between them.
> macOS solves that with an aggregate device (Audio MIDI Setup), and Tormix can use one
> like any other device. Two plain interfaces at once without an aggregate device: not
> planned.

## Hardware mixer or software mixer (decided 2026-12-01)

A hardware mixer always wins when Tormix can reach it. Core Audio doesn't expose an
interface's own mixer (RME TotalMix, MOTU, UA Console, the Quantum's, Focusrite's are all
behind the vendor's protocol), so Tormix can only drive one it has a **native backend**
for.

| Interface | Mixer in Tormix |
|---|---|
| Native backend (Quantum, Scarlett, later others) | its hardware mixer |
| Plain, no mixer of its own | Tormix's software mixer |
| A hardware mixer, but no native backend | software mixer available, with a warning |

The last case risks hearing every input twice (the vendor's mixer and Tormix's both send
it to the outputs, a few ms apart: phasing), and Tormix can't see the hardware mixer to
know. So each plain device has a **"Mix in Tormix"** switch, on by default, with the
note "If this interface has its own mixer app (TotalMix, Console...), use that for
monitoring and switch this off". Switched off, Tormix only meters and records the inputs
and plays its instruments into the outputs. Proper support for such an interface means a
new native backend, a project of its own, like the Scarlett.

## Latency

- Tormix shows what a device gives: buffer, the driver's reported latency (Core Audio:
  device latency + safety offset + buffer), and the total "key to sound" and "input to
  output" in ms, in Settings > Audio and in the device's toolbar.
- **Settings > Audio: "Switch off software instruments above [ 20 ] ms"**.
  Above it, the instruments stop and their tracks show why, with a "Play anyway"
  override per device.
- The software mixer has the same limit. Above it, inputs can still be recorded and
  metered, but not heard through Tormix: the strips say so.
- Lower buffer sizes (64, 32 frames) can be chosen in Settings > Audio, with the
  resulting ms shown next to each.

## The recorder

Audio tracks on a plain device record its inputs directly; that's the same path as the
software mixer's strips, so ● on a strip works the same way as on the Quantum
(see `docs/RECORDER_PLAN.md`).

## Steps

1. **The `system` backend, read-only:** devices with inputs, channels, names, and meters
   through an input stream. Tried with the INTEGRA-7's USB audio.
2. **Latency figures** in Settings > Audio, buffer sizes, the limit, and instruments
   switched off above it.
3. **The software mixer:** strips, Main and aux mixes, saved in the layout, on the
   X-Touch like any mixer.
4. **The device's own volume and mute**, where Core Audio has them.

## As built (2026-12-04)

- **Choosing devices:** Settings > Devices lists "Other audio interfaces": every device with
  outputs (speakers and HDMI too, 2026-12-04: an interface whose inputs are blocked, like the
  INTEGRA-7, is output-only in effect anyway) except the Quantum and the Scarlett 2nd gen. A device is used once ticked (not all
  automatically: the list would fill with every mic and monitor). Its id in the layout is
  `system:<device name>`.
- **Backend** `backends/system`: one per device. Channels: the inputs by the driver's names
  ("In n" where it names none), then a playback channel per output ("Play n", pairs linked).
  Mixes: Main on outputs 1/2, an aux per further pair. At first each playback pair plays on
  the outputs of its own number at 0 dB (as without a mixer) and every input is down: nothing
  is heard until the user raises a fader.
- **Kept by Tormix:** names, colours, the mix and scenes, in `<settings>/Devices/<id>.json`.
  A scene holds the mix and names, not the device settings.
- **Software mixer** (`libaudio` `SoftMixer`): per channel a trim (inputs, ±24 dB), a fader
  per mix; mute, solo and pan in Main (solo in place, like the Quantum); aux mixes follow the
  channel's pan; constant-power pan. Mute/DIM in the monitor strip act on every mix (DIM -20
  dB). Gains glide over a block (no zipper noise).
- **Who plays it:** the software instruments' stream when they play on this device (their
  pairs become the playback strips, the recorder's tape too), else a stream of the device's
  own. "Mix in Tormix" (device settings) off: Tormix's sound goes straight out, the inputs are
  only metered and recorded.
- **Latency** (Settings > Audio): key to sound and input to output from the driver (device
  latency + safety offset + stream latency + a block); buffers 32-512; the limit (20 ms,
  0 = none). Instruments over it are switched off (their tracks say why) unless "Play anyway"
  is ticked for the device. A mixer whose *input to output* is over it stops hearing its
  inputs; the toolbar warns.
- **The driver's own controls:** output volume and mute per pair (or the whole device's) in
  the monitor strip, input volumes as gain knobs, read back every second.
- **Recorder:** a plain device's inputs record by the driver's names; "Play n" records what
  Tormix plays there.
- Tried on this Mac with the INTEGRA-7's USB audio (2 in, 2 out; 18 ms input to output at 128):
  model, meters, the driver's mute. The INTEGRA plays no USB audio at all (a test tone to its
  USB outputs was silent), so it can't test the output side.
- Tried live 2026-12-04 with a Soundcraft Notepad-8FX (2 in, 2 out, 44.1 kHz, 3.5 ms key to
  sound): a software instrument through the mixer (Play 1/2, Main faders), the latency limit
  and Play anyway, inputs heard once its USB source is a channel pair.
- **Notepad-8FX USB source:** its USB send is chosen with the vendor request Soundcraft's
  Control Panel sends (0x40/0x10, data `00 00 04 00 <c> 00 00 00`; c: 3 Mix L+R, 0 Mic 1+2,
  1 Stereo 3+4, 2 Stereo 5+6), shown as "USB source" in its device settings. With Mix L+R
  (the factory setting) the mix holds what Tormix plays (USB return on 7/8), so In 1/2 are
  blocked: silent, faders locked, a warning on the strip.
- Fixed on the way: an instrument on a pair the device lacks (USB 3/4 on a 2-output box) now
  plays on 1/2 instead of into nothing.
