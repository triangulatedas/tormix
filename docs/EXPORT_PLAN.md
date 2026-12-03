# Export plan (agreed 2026-12-02)

The reel menu's Export offers three kinds, each with a save panel. Done already (2026-12-02):
the MIDI file (every MIDI track) and a plain audio mixdown / stems as WAV.

## 1. Mixdown: the audio tracks, in a chosen format

What it is today (faders, pan, master, mute; faster than real time), plus a format:

| Format | Library | License | Notes |
|---|---|---|---|
| WAV | own code | — | 16 / 24 bit, 32-bit float (today: float only) |
| FLAC | libFLAC | BSD | lossless, about half the size |
| MP3 | LAME | LGPL | 128-320 kbit/s; patents expired |
| OGG Vorbis | libvorbis + libogg | BSD | quality 0-10 |

All fetched and built like the other libraries (cmake/Dependencies.cmake), on macOS, Windows
and Linux. GPL-3 (Tormix) allows all four. Their licenses go to THIRD_PARTY_NOTICES.md.
Stems: the same formats, one file per track.

## 2. To Cubase: a project with the MIDI and audio tracks lined up

Cubase's own .cpr is closed. **DAWproject** is open (Bitwig and PreSonus, MIT): a zip with
an XML project and the audio files. Cubase reads it from version 14 (File > Import >
DAWproject); Studio One, Bitwig and Reaper (with an extension) do too.

- Every MIDI track as a MIDI track, with its name and what plays (the takes as trimmed).
- Every audio track as an audio track, its takes as clips at their tape times, with the
  fades; volume, pan and mute carried over.
- The tempo is 120 BPM, as in the reel's own MIDI files (1 tick = 1 ms), so nothing implies
  bars and everything stays where it was played.
- Where a MIDI track plays (INTEGRA-7 part 1, a VST3) as the track's name or comment;
  Cubase picks its own outputs.
- Fallback, for older Cubase: the stems and the MIDI file in one folder, all from 0:00.

## 3. Master: everything mixed, the MIDI tracks too

What you hear: the audio tracks and the MIDI tracks played through their sounds, mixed to
one stereo file, optionally to a loudness target.

- **Software instruments (VST3)**: rendered offline, faster than real time (Tormix hosts them).
- **Hardware instruments** (INTEGRA-7, GR-55 ...): only in real time: the tape plays and
  Tormix records what comes back on the interface's inputs where they are cabled (the
  rig's links), with their mixer channel's level and pan.
- The export says which it will be before it starts: "fast" or "real time (3:42)", with a
  choice to leave the hardware tracks out to keep it fast.
- **Target** (optional): "as mixed", Streaming (-14 LUFS), Apple Music (-16 LUFS), or own
  value; a true-peak limiter at -1 dBTP only where needed. The status line says what it did
  ("-14.0 LUFS, peaks -1.0 dBTP, +3.2 dB").
- Format: as for the mixdown (24-bit WAV by default).

## Steps

1. ~~The formats~~ done 2026-12-02: WAV 16/24/float, FLAC 16/24, MP3 320/192, OGG q8/q5, for
   mixdown and stems (reel menu > Audio mix / Audio stems > format); the status line warns
   when an integer format clips.
2. DAWproject export (built 2026-12-02: the export window's "Cubase" tile; project.xml validates
   against the official Project.xsd), checked by opening it in the user's Cubase 14: not yet.
3. Master: VST3 offline, then hardware in real time, then the loudness target.
   - VST3 offline: built 2026-12-02 (the export window's "Master" tile). Each software
     instrument is loaded a second time, offline, with the playing one's sound; it gets its
     tracks' setup (bank, program, volume, pan) and then the tape's messages, each at its own
     sample, and plays on past the end until it falls silent (at most 10 s). Mixed with the
     audio tracks as the Mix tile mixes them. Tracks on hardware are left out, and the status
     line names them. `tormix-cli plugins render NAME FILE.wav` does the same with an arpeggio.
     Not taken into account: the Quantum's own faders for the instruments' pair.
   - Hardware in real time: built 2026-12-03. Where each device comes back is chosen in the
     export window (a mixer channel; saved in the rig as `deviceReturns`, by the MIDI output's
     name). The tape plays from 0:00 without loop and click while the recorder's audio records
     those inputs as extra sources (ids "export:n"); past the end it goes on until they have
     been quiet (-60 dB) for half a second, 10 s at most. The recordings go into the master with
     their mixer channel's fader and pan (a muted channel is left out) and are deleted after.
     Stopping the tape or Cancel ends it. "Leave the hardware out" keeps it fast.
   - Loudness target: built 2026-12-03 (the export window's "Loudness" row, for Master and Mix):
     As mixed, Streaming -14 LUFS, Apple Music -16 LUFS, or an own value (-30..-6). Measured as
     ITU-R BS.1770-4 (K-weighting, gates at -70 LUFS and -10 LU); a gain to the target, then a
     look-ahead (3 ms, 100 ms release) true-peak limiter (4x oversampled) at -1 dBTP only where
     the peaks pass it; what it takes off is made up (at most +3 dB more). "As mixed" only
     measures. The status line says it: "-14.0 LUFS, peaks -1.0 dBTP, +3.2 dB (limited)".

## Decided (2026-12-02)

1. Formats: WAV, FLAC, MP3 and OGG Vorbis, for mixdown, stems and master.
2. To Cubase: DAWproject (the user checks the import in Cubase 14).
3. Master: automatic. Fast when everything can be rendered; real time when a hardware
   instrument plays, recording it back through the interface.
