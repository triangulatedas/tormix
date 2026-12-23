# Audio interfaces

Tormix controls an audio interface's mixer from its own window. How it does that depends on the interface:

| Interface | How Tormix reaches it | Mixer in Tormix |
|---|---|---|
| PreSonus/Fender Quantum HD 8 | macOS, Windows: Universal Control's background service; Linux: its USB control interface, directly | the interface's own |
| PreSonus/Fender Quantum HD 2 | macOS, Windows: Universal Control's background service; Linux: its USB control interface, directly | the interface's own |
| Focusrite Scarlett 18i20 2nd gen | macOS: its USB control interface, directly; Windows: Focusrite's driver; Linux: the kernel driver's controls | the interface's own, plus its routing |
| Behringer FLOW 8 | its USB MIDI port (all systems) | the interface's own, kept by Tormix (the FLOW 8 can't be read) |
| Any other interface | the system's audio (Core Audio, ASIO/WASAPI, PipeWire) | Tormix's software mixer |

The Quantum, the Scarlett and the FLOW 8 are *native* interfaces: Tormix drives the mixer inside them. Every other interface gets a
mixer that runs in Tormix. Choose the interfaces in **Settings > Devices**; the device switcher in the toolbar picks the
one on screen. Control surfaces (the X-Touch) work on the device on screen when it has a mixer.

## PreSonus Quantum HD 8

Tormix talks to `ucdaemon`, the service that comes with Universal Control and owns the USB connection to the Quantum.
Universal Control must be installed. Its app can stay open: changes show up on both sides.

- **Strips:** In 1-8, S/PDIF 1-2, ADAT 1-16 and USB 1-10, with preamp gain, 48V, pad, high-pass, trim, pan, stereo link,
  mute and solo. Names and colours are stored in the interface.
- **Mixes:** Main and 14 aux mixes, each with a level and a mute. The aux mixes have names.
- **Monitor section:** main volume, both headphone outputs, mute and dim.
- **Solo** is solo in place on the main mix. The aux mixes keep playing.
- **Scenes** are the interface's own: list, store, recall and delete.
- **Device settings** (mixer mode, S/PDIF source, what the Main Out knob controls, ADAT, dim level, mute button mode,
  speaker switching, LED brightness) are stored in the interface.
- **Software instruments** play into its USB pairs. In the "Analog + ADAT" mixer mode the Quantum mixes only USB 1-4;
  other pairs are still offered, marked as not mixed.

`ucdaemon` announces itself on UDP 47809. When it starts again on another TCP port, or the Quantum is switched off and
on (it then gets a new mixer endpoint), Tormix follows the announcement and connects again. A Quantum that is switched
off stays in `ucdaemon`'s list, so Tormix also checks that the system still has its audio device; when it is gone the
device shows as lost.

The protocol, as observed: [PROTOCOL.md](../PROTOCOL.md).

**On Linux** there is no Universal Control, so Tormix talks to the Quantum's own USB control interface
([QUANTUM_USB_PROTOCOL.md](../QUANTUM_USB_PROTOCOL.md)); the package's udev rule gives the logged-in user access. The
device reports its settings, preamps and meters, but can't tell its input names or its mix: Tormix keeps those (in its
`Devices` folder) and writes them whenever it connects, as Universal Control does. Its mixer mode is read from its
meters. It has no scenes there, and Universal Control has none for the HD 8 either.

### Quantum HD 2
It works as the HD 8 does: through Universal Control on macOS and Windows, directly over USB on Linux. It has fewer
channels: In 1-2, S/PDIF 1-2, ADAT 1-16 and USB 1-4; mixes for Main, Output 3/4, ADAT Out
and Loopback 1-2; one phones output.

On Linux it needs firmware 3.03; with the older PreSonus firmware its settings aren't read. Universal Control installs
the firmware and doesn't run on Linux, so an HD 2 with older firmware must be updated once on a Mac or Windows PC. The unit has fewer channels at higher sample rates: 16 above 48 kHz, 8 above 96 kHz.
In PipeWire it stays at 44.1 or 48 kHz, with all 24 channels; programs at other rates are converted.

## Focusrite Scarlett 18i20 2nd gen

Its audio is class compliant and goes through the system. Its mixer, routing and meters sit behind a separate
vendor-specific USB interface, which Tormix opens itself on macOS: no driver or Focusrite app needed. On Windows it goes
through Focusrite's driver (installed with Focusrite Control), on Linux through the kernel driver's mixer controls.

- **Routing:** a matrix of every source (inputs, the computer's playback, Mix A-J) against every destination (line outs,
  S/PDIF, ADAT, the mixer's inputs, the channels to the computer). Click a cell to connect. A mix can't feed a mixer input.
  The Scarlett's view opens on the routing; its mixer is the other view.
- **Mixer:** Mix A-J, with the channels (inputs, then playback) as strips. A channel's level in a mix is the gain of the
  mixer input it is routed to. The mixer has 18 inputs. Moving the fader of a channel that isn't in the mixer routes it to a
  free mixer input; "In the mixer" off frees it. Levels go from -80 to +12 dB in 0.5 dB steps.
- **Outputs:** per line out pair (Monitor, Line 3/4, Line 5/6, Headphones 1, Headphones 2) a volume, a mute and "follows
  the monitor knob". A pair that follows the knob shows the knob's level and can't be set from Tormix. Mute and Dim act
  on the outputs that follow the knob.
- **Device settings:** standalone (keeps the routing when no computer is connected), the monitor knob and the clock
  lock (both read-only).
- **Meters** for every channel and every destination, about 20 times a second.
- Names are kept by Tormix: the Scarlett stores none. It has no scenes of its own.

Tormix reads the whole state every 2 seconds, so front-panel changes show up. Settings changes (outputs, mute, dim)
are saved in the Scarlett 2 seconds after the last one, and when Tormix quits. While Focusrite Control or Focusrite
Control 2 runs, Tormix lets go of the Scarlett and takes it back when the app quits. Unplugged, it keeps looking.

Other Scarletts (the 6i6 and 18i8 2nd gen too) aren't native yet: they show up as plain interfaces with the software
mixer. The protocol: [SCARLETT_PROTOCOL.md](../SCARLETT_PROTOCOL.md).

## Behringer FLOW 8

Its audio is class compliant: 2 channels to the computer (the main mix) and 4 from it, at 48 kHz. That is all the FLOW
8 offers over USB, so its other inputs can't be recorded separately. Its mixer listens on its USB MIDI port, which
Tormix uses. The FLOW 8 sends nothing back.

- **Strips:** Ch 1–4, Ch 5/6, Ch 7/8 and USB/BT (the stereo channels are one strip each, as on the device), with gain
  (not USB/BT), 48V (Ch 1–2), pan, mute and solo.
- **Mixes:** Main, Mon 1, Mon 2, FX 1 and FX 2, each with a level and every input's send.
- **On the strips:** per input the low cut, compressor and 4-band EQ; on the Main, Mon 1 and Mon 2 mix strips the
  9-band EQ, limiter and (Main) balance; on the FX 1 and FX 2 mix strips the effect's preset and parameters. A section's
  caption folds it on every strip.
- **Device settings:** the FX mute, loading one of the FLOW 8's 15 snapshots, and which inputs the FLOW app shows.
- **No meters, no reading back.** Tormix can't see the FLOW 8's knobs, its phone app or a loaded snapshot. It keeps
  every value set from Tormix and sends them again each time the FLOW 8 connects. Values never set from Tormix show the
  factory default, which the mixer may not have. Changes made on the device stay until Tormix sets that value again.
- Names are kept by Tormix.

The MIDI table: [FLOW8_MIDI.md](../FLOW8_MIDI.md).

## Any other interface

### Choosing one

Settings > Devices lists **Other audio interfaces**: every device with outputs that the system has, except the Quantum,
the Scarlett 18i20 2nd gen and the FLOW 8. Speakers and HDMI outputs are listed too. A device is used once ticked. One that is
ticked but not plugged in stays listed, so it can be unticked.

### Channels and mixes

- **Channels:** the device's inputs, by the names the driver gives them ("In n" where it gives none), then one
  playback channel per output ("Play 1", "Play 2", ...): what Tormix plays there. Playback pairs start linked.
- **Mixes:** Main on outputs 1/2, and an aux mix on every further pair (a mono last output gets one too).
- **At first** each playback pair plays on the outputs of its own number at 0 dB, as without a mixer, and every input
  is down. Nothing from the inputs is heard until a fader goes up.

### The software mixer

- Per channel a fader per mix (-96 to +10 dB); for inputs also a trim (±24 dB).
- Mute, solo and pan in Main. Solo is solo in place, like the Quantum's. The aux mixes use the channel's pan too.
- Pan is constant power: a centred mono channel is -3 dB on each side.
- Each mix has its own level, mute and name. Mute and Dim in the monitor strip act on every mix (Dim is -20 dB).
- Gains glide over a block, so faders don't zipper.
- Channel meters are pre-fader; each mix has its own meters.

The mixer runs in the software instruments' stream when they play on this device. Otherwise it opens a stream of its
own, with the buffer chosen in Settings > Audio. Either stream opens the device's inputs too, so macOS asks once for
microphone access.

Several plain interfaces can be ticked; each runs its own mixer.

### Mix in Tormix

A device setting, on by default. Off, Tormix doesn't mix: what it plays goes straight to the outputs of the same
number, and the inputs are only metered and recorded. Switch it off for an interface that has a mixer of its own
(TotalMix, Console, ...) that Tormix can't reach; otherwise each input is heard twice, a few milliseconds apart.

### The driver's own controls

Where the driver offers them, Tormix shows them and reads them back every second:

- output volume and mute per pair, or for the whole device, in the monitor strip;
- input volumes, as gain knobs on the strips.

Most interfaces offer only a master volume, or nothing.

### Latency

Settings > Audio sets it up for every interface:

- **Buffer:** 32, 64, 128 (default), 256 or 512 samples.
- **Latency limit:** 0-50 ms, default 20 ms, 0 = no limit.
- **Key to sound** and **input to output**, from the driver: device latency, safety offset, the stream's latency and a
  block, on each side.

Above the limit:

- software instruments are switched off, measured key to sound, and their tracks say why. **Play anyway** (per device)
  lets them play.
- a software mixer stops hearing its inputs, measured input to output. They are still metered and recorded. The toolbar
  warns, and the device settings show the input to output time.

### What Tormix keeps

The device stores nothing of this, so Tormix keeps the names, colours, links, the mix and the scenes in
`<settings>/Devices/system-<device>.json`, saved shortly after each change. A scene holds the mix and the names, not the
device settings (Mix in Tormix, USB source) or the driver's controls.

### Interfaces with special handling

- **Soundcraft Notepad-8FX:** its USB send (what reaches In 1/2) is a device setting, **USB source**: Mix L+R, Mic
  input 1+2, Stereo input 3+4 or Stereo input 5+6. Tormix sends it as Soundcraft's Control Panel does, but can't read it
  back. Mix L+R, the factory setting, carries what Tormix plays (its USB return), so In 1/2 are then blocked: silent,
  marked on the strip, still recorded.
- **Roland INTEGRA-7:** its inputs always carry its whole output, with what Tormix plays in it. They record, but are
  never heard through the mixer.

### Recording

Audio tracks record a plain device's inputs by the driver's names. A "Play n" source records what Tormix's instruments
play there.

## For developers

- Every interface is an `IMixerBackend` (`libmixer/include/tormix/mixer/backend.hpp`). The contract is in that header.
- The registry (`backends/registry`) lists the backends by id: `quantum`, `scarlett2`, `system`, `mock`. A plain
  interface's id is `system:<device name>` ("Roland: INTEGRA-7 48kHz", as RtAudio names it); `kindOf()` and
  `optionsFor()` split it. `nativeAudioDevice()` decides which devices aren't offered as plain ones.
- Device model ids: `quantum-<serial>`, `scarlett2-<serial>`, `system-<device name slug>`.
- `apps/tormix/device_set.cpp` runs a session per chosen backend and passes `<settings>/Devices` as the state folder.

| Part | Files |
|---|---|
| Quantum | `backends/quantum`: over the network (`ucnet.cpp` framing, `model.cpp` paths to parameter ids, `quantum_backend.cpp`); over USB on Linux (`usb_protocol.cpp`, `usb_client.cpp`, `usb_linux.cpp`, `usb_backend.cpp`) |
| Scarlett | `backends/scarlett2` (`protocol.cpp` pure protocol, `client.cpp`, `device_model.cpp` parameters; transports `usb_mac.mm`, `usb_win.cpp`; on Linux `alsa_connection.cpp`) |
| Any interface | `backends/system/src/system_backend.cpp`, `libaudio/src/soft_mixer.cpp` |
| System audio | `libaudio/src/devices.cpp` (devices, latency, driver controls, USB vendor requests), `libaudio/src/output.cpp` (streams) |
| Latency limit, buffer | `apps/tormix/soft_synths.cpp` (Settings > Audio) |
| Devices list, device settings, routing matrix | `apps/tormix/app_devices_page.cpp` |
