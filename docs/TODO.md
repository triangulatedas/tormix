# To do

What is still open. Ideas not planned in detail yet; each moves to its own plan when work starts.
Done work is in the plans and in git history.

## To try on the rig

- **ARMED on an audio track:** built 2026-12-03, not yet tried live.

## Big

- **Any audio interface:** every Core Audio / WASAPI / ASIO / ALSA device as a Tormix device (listed, meters, the OS's own controls, maybe a software mixer); software instruments warned or switched off without a low-latency driver. Agreed plan: `docs/AUDIO_DEVICES_PLAN.md` (2026-12-01), maybe only steps 1-2 before the port.
- **Windows / Linux:** after the macOS version is feature complete. Includes the **custom window bar**: done on macOS (native window buttons in the toolbar, drag/double-click on its empty parts, `apps/tormix/mac_app.mm`); on Windows and Linux Tormix would draw its own buttons (borderless window + SDL hit test for move and resize).

## Small

- **X-Touch footswitches:** e.g. next/previous performance, panic.
- **More sound lists** for the synths.
- **Scarlett: mute and pan inside a mix.** The 2nd gen mixer has gains only: mute = gain to -80 dB and remember the level; pan needs two mixes chosen as a stereo pair. Only matters for a headphone mix on the Scarlett itself.
- **Scarlett 2nd gen 6i6 / 18i8:** their layouts from the driver documentation, marked untested.
- **X-Touch banking across devices:** one bank running from the Quantum's channels into the Scarlett's (today the X-Touch follows the focused device).
