# Moving a rig to another computer

*Settings > General > Rig*: **Export rig...** saves the whole setup in one file; **Import
rig...** on the other computer brings it in. macOS, Linux and Windows read each other's files.

## What the file holds

| Part | What |
|---|---|
| The rig | tracks, performances, input groups, port names, each output's sound lists and channel, clock outputs, the performance switch, MIDI learn, where hardware comes back on the mixer |
| Its files | software instruments' sounds, sound slot snapshots, imported sound lists (`Instruments/`) |
| The ports | every MIDI port connected when it was exported, with its device: for matching |
| Audio interfaces | each connected interface's settings, as *Export settings...* saves them (names, mix, preamps, ...) |

It is JSON (`"format": "Tormix rig"`), the files in it base64. `tormix-cli midi rig export FILE`
makes one without the audio interfaces.

A `rig.json` copied from another computer's settings folder imports too: without its files,
ports and interfaces.

## Ports

The same device's ports are named differently on each system: macOS says "ESI M4U eX Port 3",
Linux "ESI M4U eX MIDI 3"; a port renamed in Audio MIDI Setup ("MIDISPORT 1 B") keeps that
name only on that Mac. The import window lists every port the rig uses and where it goes here:

- **the same name**;
- **a similar name**: the same words, leaving out the ones systems add ("Port", "MIDI") and
  `_` as a space;
- **the same place on a device of the same name** (the file knows each port's device): the
  MIDISPORT 2x2 Anniv's second output is "MIDISPORT 1 B" on the Mac, "MIDISPORT 2x2 Anniv B" here;
- else **Not mapped**: the rig keeps the file's name, which plays if a port of that name appears.

Each row's dropdown changes it: Not mapped, or any port here of that direction. Matches by a
similar name or place are worth a look (their tooltip says so).

On Linux Tormix names USB MIDI ports as macOS does: the kernel's "X-Touch X-TOUCH_INT" is
"X-Touch INT", as on the Mac and in Windows.

## What the import does

- Replaces the MIDI setup with the file's, its ports as matched. The rig as it was, with its
  sounds, is kept as `rig before import.json` in the settings folder: import that file to go back.
- Writes the files into the settings folder (never outside it).
- Keeps this computer's audio output settings (device, buffer, level, latency limit).
- Writes each audio interface's settings when it is connected and ticked: the window says how
  many would change (the tooltip lists them). An interface that isn't connected is left out.

`tormix-cli midi rig import FILE` shows the port matching without importing.
