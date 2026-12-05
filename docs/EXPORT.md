# Export

What the recorder's export makes of a reel: a MIDI file, an audio mix or stems, a master of
everything, or a DAWproject for Cubase and other DAWs. The recorder itself is described in
[RECORDER.md](RECORDER.md).

## The export window

Opened with Cmd+E, the toolbar's export icon or the reel menu's *Export...* (not while
recording). `tormix --export [master|mix|stems|midi|cubase]` starts with it open.

Five tiles choose the kind. Under them, chips say what goes in (track counts, "fast" or
"real time 3:42", the tempo), or a warning says why there is nothing to export.

| Tile | Produces | Options |
|---|---|---|
| MIDI file | `<reel>.mid` | where |
| Master | `<reel> master.<ext>` | tracks on/off, hardware returns, format, loudness, where |
| Mix | `<reel> mix.<ext>` | format, loudness, where |
| Stems | folder `<reel> stems/`, one file per track | format, where |
| Cubase | `<reel>.dawproject` | where |

**Where:** the last export's folder, else `~/Music`. The name is numbered past existing
files (`<reel> mix 2.wav`). The file icon opens a save panel (macOS). After writing, the
file is shown in Finder and the status line says what was done.

The chosen format, loudness target and folder are kept in `recorder.json`.

## Formats

For Mix, Stems and Master. Default: WAV 24-bit.

| Format | Notes |
|---|---|
| WAV 24-bit, 32-bit float, 16-bit | float keeps peaks over 0 dB; 16-bit gets TPDF dither |
| FLAC 24-bit, 16-bit | lossless (libFLAC, compression level 5) |
| MP3 320 or 192 kbit/s | constant bit rate, joint stereo (LAME) |
| OGG Vorbis quality 8 or 5 | variable bit rate (libvorbis) |

Every integer format clips at full scale. When a mix or stem would clip, the status line
says CLIPPED and by how much.

## MIDI file

Every MIDI track that plays (not muted, with events) as one track of a format 1 file, with
its name. The first track holds the reel's tempo map and time signatures, so bars line up.

## Mix and stems

Rendered from the take files, faster than real time, at the takes' sample rate.

- **Mix**: the audio tracks with their faders, pan and mute, and the tape's master, to one
  stereo file. MIDI tracks are not in it (the Master has them).
- **Stems**: one file per audio track, as recorded (no fader or pan; muted tracks too), all
  from 0:00 to the same end so they line up anywhere. Mono stays mono. Two tracks with one
  name get "Name" and "Name 2".

## Master

Everything mixed to one stereo file: the audio tracks as in the Mix, and the MIDI tracks
played again through their sounds. The window lists every track with an on/off switch;
muted tracks are always out.

- **Software instruments (VST3)** are rendered offline, faster than real time. Each one is
  loaded a second time with the playing one's sound (else its saved state, else its preset),
  gets its tracks' set-up messages, then the tape's messages, each at its own sample. It
  plays on past the end until it falls silent (-80 dBFS, at most 10 s). The instruments'
  level from Settings > Audio is applied, as when they play live.
- **Hardware instruments** can only be recorded in real time. For each device the window
  asks which mixer channel it comes back on (saved in the rig as `deviceReturns`). The tape
  plays from 0:00, without loop and click, while those inputs are recorded. Past the end it
  goes on until they have been quiet (-60 dB) for half a second, 10 s at most. Two devices
  on one channel are recorded once.
- The recordings go into the master with their mixer channel's fader and pan; a channel
  muted on the mixer is left out. They are deleted afterwards. The status line gives each
  device's recorded level, or says it came back SILENT.
- An audio track recorded from a channel that a replayed device comes back on is left out,
  as it would sound twice. Turn the device's MIDI track off to use the recording instead.
- Stopping the tape before the end, or Cancel, ends the real-time pass and deletes what was
  recorded. If the inputs are not ready within 8 s, the export stops and says why.

With no hardware track on, the chip says "fast"; otherwise "real time" and the length.

## Loudness

For Mix and Master. A toggle chooses *As mixed* (default) or a target, set on a ruler from
-24 to -6 LUFS in whole steps; -14 (Spotify, YouTube, Tidal) and -16 (Apple Music,
podcasts) snap.

- Measured as ITU-R BS.1770-4: K-weighting, 400 ms blocks, gates at -70 LUFS and -10 LU.
- A gain brings the file to the target. Where peaks then pass -1 dBTP, a look-ahead limiter
  (3 ms look-ahead, 100 ms release, true peak 4x oversampled) turns them down. What it takes
  off is made up, at most 3 dB over the plain gain.
- The status line says the result: "-14.0 LUFS, peaks -1.0 dBTP, +3.2 dB (limited)".
- *As mixed* only measures and reports LUFS and peaks.

## DAWproject (Cubase tile)

The open DAWproject format: a zip with `project.xml`, `metadata.xml` and the take files under
`audio/`. Cubase 14 opens it with File > Import > DAWproject; Studio One and Bitwig read it too.

- Every track with content, muted ones included (as muted), with its name and colour.
- MIDI tracks: one clip each, with notes, and controllers, pitch bend and channel pressure
  as automation points.
- Audio tracks: a clip per played piece of a take, at its tape time, with 5 ms fades,
  volume, pan and mute. Files play at their own speed whatever the tempo.
- The reel's tempo and time signature, with tempo markers as automation. The master
  carries the tape's master volume.

## Developer notes

- `apps/tormix/tape_export.*`: the export without UI. `midiTracks`/`writeMidi`,
  `mixJob`/`renderMix`, `planMaster`/`renderMaster`, `LivePass` (the real-time pass, driven
  once a frame), `projectExport`/`writeProject`. Covered by `tests/test_tape_export.cpp`.
- `apps/tormix/recorder_export_window.cpp`: the window, settings and starting jobs; renders
  run on a background thread (`std::async`).
- `libaudio/src/encode.cpp`: `audio::encode`, `Format`, `Encoding`.
- `libaudio/src/loudness.cpp`: `integratedLufs`, `truePeakDb`, `toLoudness`, `measureLoudness`.
- `libaudio/src/offline.cpp`: `renderOffline`, `mixInto`. `SoftSynths::loadOffline` loads
  the second copy of an instrument. `tormix-cli plugins render NAME FILE.wav` renders a
  short arpeggio the same way.
- `libmidi/src/dawproject.cpp`: `dawProjectXml`, `writeDawProject` (own stored zip writer).
- Codecs (libFLAC, libvorbis + libogg, LAME) are fetched in `cmake/Dependencies.cmake`;
  licenses in `THIRD_PARTY_NOTICES.md`.
