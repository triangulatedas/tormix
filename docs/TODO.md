# To do

Ideas and wishes not planned in detail yet, newest last. Each moves to its own plan when work starts.

- **VST3 hosting:** play software instruments from the keyboard without a DAW (plan first).
- **X-Touch footswitches:** e.g. next/previous performance, panic.
- **More sound lists** for the synths.
- **Scarlett 2nd gen 6i6 / 18i8:** their layouts from the driver documentation, marked untested.
- **Custom window bar on Windows/Linux:** done on macOS (2026-11-30: native window buttons in the toolbar, drag/double-click on its empty parts, `apps/tormix/mac_app.mm`). Windows and Linux still show the system title bar; there Tormix would draw its own buttons (borderless window + SDL hit test for move and resize).
- **Any audio interface:** every Core Audio / WASAPI / ASIO / ALSA device as a Tormix device (listed, meters, the OS's own controls, maybe a software mixer); software instruments warned or switched off without a low-latency driver. Agreed plan: `docs/AUDIO_DEVICES_PLAN.md` (2026-12-01).
- **Recorder:** MIDI first, audio later, as an 8-track tape machine (no bars or grid), with an ARMED mode that keeps the last N seconds for Record or Keep. Agreed plan: `docs/RECORDER_PLAN.md` (2026-12-01).
