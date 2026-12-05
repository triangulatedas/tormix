# X-Touch controller plan

Status: **steps 2–5 done** (2026-11-29), all tested live on the user's unit with the mock mixer: faders (INPUTS / MIDI TRACKS), master, mute/solo/select, banking, Flip, Stop, motors, scribble strips with colours, encoder modes, and the master section (F1–F8 / << >> / jog + ENTER / CANCEL for performances, SAVE lit with unsaved changes, NAME/VALUE, 7-segment display with number and name). Shift+F1–F8 recalled scenes on the real Quantum on 2026-11-29. Not yet tried: footswitches (no pedals). Controller window and DAW hand-off: see below.

## Principles

- The labels come from DAWs; the app has no timeline. Reuse a label where its meaning carries over, leave the rest unbound.
- The X-Touch and the desktop show the same state: what the faders control, which strips are on the unit, the encoder mode, the performance.
- Nothing risky on the controller: **no 48V**, Quantum scenes only behind Shift.
- One list of commands (`surface::Command`) for keyboard shortcuts and X-Touch buttons, so unbound buttons can be bound later.

## Mapping

### What the faders show (Global View row)

| Button | Faders 1–8 |
|---|---|
| **INPUTS** | Quantum input channels: their level in the mix the faders control (Main L/R or an aux) |
| **MIDI TRACKS** | MIDI tracks: volume (CC7). A track without MIDI volume (e.g. TD-25) parks its fader at the bottom and shows "no vol" |
| **AUX / BUSES** | Mix outputs (Main L/R and each aux), like the aux master strips |
| **GLOBAL VIEW** | Follow the page the app shows |
| **AUDIO INST** | Reserved for VST3 instruments |

**Master fader:** the level of the mix the faders control: Main L/R, or the aux when the faders control an aux (decided).

### Banking

**Fader Bank ◀ ▶** by 8, **Channel ◀ ▶** by 1. The desktop marks the 8 strips on the X-Touch.

### Encoders (Encoder Assign)

One press changes what all 8 encoders do; the button lights, the second scribble line shows the value, the app's toolbar shows the mode.

| Button | INPUTS | MIDI TRACKS | Push |
|---|---|---|---|
| **PAN/SURROUND** | pan (width on stereo pairs) | pan (CC10) | centre |
| **TRACK** | gain / trim | transpose | reset to 0 |
| **SEND** | send to the chosen aux | – | next aux |
| **INST** | – | sound: patch or Studio Set | load it (when browsing, see below) |
| **PLUG-IN** | – | velocity response | linear |
| **EQ** | free | free | |

**INST browsing (decided):** configurable. Default: turning changes the sound **right away**. Option: turning only shows the name, pushing loads it.

### Strip buttons

- **MUTE / SOLO:** as labelled.
- **SELECT:** selects the strip in the app (the settings panel follows). In MIDI play mode Selected it also switches what plays.
- **REC:** **unbound** (decided): kept free for recording later. No 48V on the controller.
- **Fader touch:** shows the exact value.
- **Scribble strips:** name on top, value or patch below, in the strip's colour (nearest of the X-Touch's colours).

### Master section

| Control | Job |
|---|---|
| **◀◀ / ▶▶** | previous / next performance |
| **Jog wheel** | browse performances on the display; **ENTER** recalls, **CANCEL** goes back |
| **F1–F8** | performance 1–8; **Shift+F1–F8** Quantum scene 1–8 |
| **SAVE** | Update the current performance |
| **WRITE** | Save what the view shows: mixer the loaded scene (on the Quantum), MIDI the performance, recorder the reel (as Cmd+S); lit when there are changes to save |
| **STOP** | MIDI panic |
| **FLIP** | faders: Main L/R ↔ last aux (the app's G) |
| **NAME/VALUE** | second scribble line: names or values |
| 7-segment display | performance number, play mode |
| Footswitches | next / previous performance |
| Rest of the automation row, UNDO, cursor keys, MARKER … | unbound (decided: nothing for now) |

## What the unit sends (captured 2026-11-29, port "X-Touch INT", MC mode over USB)

Standard Mackie Control numbering, confirmed for everything captured. Strip *n* = 1..8; all on channel 1 except the faders.

| Control | Message |
|---|---|
| Fader *n* | pitch bend, channel *n*, −8192 … +8188 |
| Master fader | pitch bend, channel 9 |
| Fader touch *n* / master | note 104+*n*−1 / note 112, on = touched, off = released |
| Encoder *n* | CC 16+*n*−1, relative: 1–7 = right (faster = higher), 65–71 = left |
| Encoder push *n* | note 32+*n*−1 |
| REC / SOLO / MUTE / SELECT *n* | notes 0 / 8 / 16 / 24 + *n*−1 |
| Encoder Assign: TRACK, SEND, PAN, PLUG-IN, EQ, INST | notes 40, 41, 42, 43, 44, 45 |
| Fader Bank ◀ ▶, Channel ◀ ▶, FLIP | notes 46, 47, 48, 49, 50 |
| GLOBAL VIEW | note 51 |
| NAME/VALUE, SMPTE/BEATS | notes 52, 53 |
| F1–F8 | notes 54–61 |
| MIDI TRACKS, INPUTS, AUDIO TRACKS, AUDIO INST, AUX, BUSES, OUTPUTS, USER | notes 62–69 |
| SHIFT, OPTION, CONTROL, ALT | notes 70–73 |
| Automation row (READ … GROUP) | notes 74–79 |
| SAVE, UNDO, CANCEL, ENTER | notes 80–83 |
| Cursor ▲ ▼ ◀ ▶, ZOOM, SCRUB | notes 96, 97, 98, 99, 100, 101 |
| Jog wheel | CC 60, relative: 1 = right, 65 = left |
| MARKER, NUDGE, CYCLE, DROP, REPLACE, CLICK, SOLO (transport) | notes 84–90 |
| ◀◀, ▶▶, STOP, PLAY, REC | notes 91, 92, 93, 94, 95 |
| Footswitches | not captured (no pedals plugged in) |

Buttons send note on (velocity 127) when pressed and note off when released. The unit lights a button's LED when it receives that note back (velocity 127 on, 0 off) — to confirm in step 2/3, as are fader motors (send pitch bend back), encoder rings (CC 48+*n*−1), meters (channel pressure) and the scribble strips and their colours (sysex).

## Controller settings and DAWs (decided 2026-11-29, works live)

- **Controller window** (toolbar icon on both pages, green when connected): unit (None / Behringer X-Touch, Mackie Control), port, On/Off, status. **Off by default**; saved in `layout.json` (`controller`).
- **When a DAW runs** (Cubase, Nuendo, Logic, Live, Bitwig, Studio One, Reaper, Pro Tools, FL Studio, Reason, Digital Performer; process names checked every 2 s): the app blanks and lets go of the controller, and pauses its MIDI routing (held notes and pedal released; on resume every track's setup is sent again). Both are options in the window. Toolbar shows "Paused for <DAW>" with **Take over** (until that DAW quits).

## Learned on the unit (2026-11-29)

- **The motor drives each fader to the last position it was sent**, by itself: when a touch ends, and all the time on a fader whose touch isn't sensed. So the app tells the unit where the hand left a fader (at once on touch release; once the fader has been still for 0.5 s when no touch was reported), and only then sends app changes again. Sending positions while a hand moves a fader makes the motor drag.
- **Touch is capacitive** (skin on the cap, not a fingernail) and X-Touches are known for grounding problems. On firmware 1.22 the user's unit reported touch only on faders 1–4, never on 5–8. Since the update to 1.25 (2026-11-30) **all eight report touch** (seen 2026-12-05 in "What does a button do?"): it was the firmware, not the hardware. The app still copes with a fader that reports no touch (above).
- **Scribble-strip colours** (`F0 00 00 66 14 72 c1..c8 F7`) work: 7 colours (red, green, yellow, blue, magenta, cyan, white). The app picks the nearest by hue.
- `TORMIX_XTOUCH_LOG=file` makes the desktop app log every message to and from the unit.

## Steps

1. **Capture** (live, with the user): what each button, encoder, fader, touch and footswitch sends, with `tormix-cli midi monitor`. Instructions first; record only when the user says go. Then test scribble-strip colours and the 7-segment display on this firmware.
2. **Surface layer** in `libsurface`: X-Touch controls → `surface::Command` and strip targets; banking; feedback (motor faders, LEDs, rings, scribble strips, meters). Tested without hardware.
3. Faders, mute/solo/select, banking, motor feedback (INPUTS and MIDI TRACKS).
4. Encoder modes.
5. Master section: performances, panic, Flip, display.
