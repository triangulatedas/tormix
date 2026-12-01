# Any audio interface: plan (draft 2)

Status: **agreed, ready to build** (2026-12-01, after two rounds with the user).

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
