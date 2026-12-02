# To do

Ideas and wishes not planned in detail yet, newest last. Each moves to its own plan when work starts.

- **VST3 hosting:** play software instruments from the keyboard without a DAW (plan first).
- **X-Touch footswitches:** e.g. next/previous performance, panic.
- **More sound lists** for the synths.
- **Scarlett 2nd gen 6i6 / 18i8:** their layouts from the driver documentation, marked untested.
- **Custom window bar on Windows/Linux:** done on macOS (2026-11-30: native window buttons in the toolbar, drag/double-click on its empty parts, `apps/tormix/mac_app.mm`). Windows and Linux still show the system title bar; there Tormix would draw its own buttons (borderless window + SDL hit test for move and resize).
- **Any audio interface:** every Core Audio / WASAPI / ASIO / ALSA device as a Tormix device (listed, meters, the OS's own controls, maybe a software mixer); software instruments warned or switched off without a low-latency driver. Agreed plan: `docs/AUDIO_DEVICES_PLAN.md` (2026-12-01).
- **Recorder:** MIDI first, audio later, as an 8-track tape machine (no bars or grid), with an ARMED mode that keeps the last N seconds for Record or Keep. Agreed plan: `docs/RECORDER_PLAN.md` (2026-12-01).
- ~~**Recorder: rename reels**~~ done 2026-12-02 (reel menu > Rename...; the folder is renamed with it).
- ~~**Recorder: short fades at audio take borders**~~ done 2026-12-02 (5 ms in and out at every piece; a take cut in two plays on without one).
- ~~**Recorder: export the master as one multitrack MIDI file:**~~ done 2026-12-02 (reel menu > Export, a save panel that remembers the last folder; muted tracks left out). what plays on every MIDI track (the top lane, the comp of its takes), one track each with its name, in a format 1 file at 1 tick = 1 ms like the reel's own files. Fast: no playing needed.
- **Recorder: export audio** (a stereo mix, maybe also stems), with or without the MIDI tracks played through their sounds (2026-12-01):
  - ~~Audio tracks only~~ done 2026-12-02 (mix and stems, 32-bit float WAV, where the user chooses; stems as a folder): rendered from the recorded files, faster than real time. Which mix: the mixer's fader and pan settings applied in software (the interface's own EQ, compressor etc. are not); or stems, one file per track, exactly as recorded.
  - With MIDI on software instruments (VST3): also faster than real time, since Tormix hosts them (the plugins are run offline, as fast as the computer allows).
  - With MIDI on hardware instruments (INTEGRA-7, GR-55 ...): only in real time. The tape plays and Tormix records what comes back through the interface's inputs (or its loopback, where it has one).
  - So the export dialog says which it will be: "fast" when everything can be rendered, "real time (n:nn)" when a hardware instrument plays; with a choice to leave the hardware tracks out to keep it fast.
