# Controller help: press a control, see what it does (plan, 2026-12-03)

Status: **built 2026-12-03** (steps 1-5), tested in code (surfaces: `explainSurface` in
libsurface; MIDI inputs: `explainInput` in libmidi; the engine's inspect mode). Not yet
tried on the real controllers. Opens from Help (?) > "What does a button do?", Cmd+Shift+/,
and the ? beside CONNECTED CONTROLLERS in Settings > Controller.

A help screen that answers "what does this button do?" by pressing it. Every connected
controller works the same way: the X-Touch, the KeyLab, the MPC, a pedal, a keyboard's keys.

## What you see

```
┌ What does it do? ───────────────────────────────────────────────── × ┐
│  Press a button, pad, key or pedal on any controller.                │
│                                                                      │
│  ▣ X-Touch · RECORD                                     built-in     │
│    Record                                                            │
│    Records on the tracks marked Record, from the playhead.           │
│    With Shift: ARMED on/off (keep the last 15 seconds).              │
│    Keyboard: R  ·  Shift+R                                           │
│  ──────────────────────────────────────────────────────────────────  │
│  Earlier:  MPC · Pad 3 (Strings, D2)   KeyLab · Metro (click)   ...  │
└──────────────────────────────────────────────────────────────────────┘
```

- **Top:** the controller (its icon and short name) and the control's name as printed on it
  ("RECORD", "Pad 3", "F2", "Fader 4"). Without a profile: what it sends ("CC 64 · ch 1").
- **The name of what it does** (one line), then **a description** (one or two sentences).
- **What it does here and now:** for the view that's open and the page the faders are on.
  Where that changes it (F1-F8: a scene, a performance or a sound slot), the other views
  follow below, dimmer.
- **With Shift** (or the controller's held button) when it has a second meaning. Holding
  Shift while pressing shows that meaning first.
- **Where the meaning comes from**, as a small tag: *built-in* (the surface's layout),
  *learned* (Settings > Commands), *suggested* (the controller's profile), *plays*.
- **The same on the computer keyboard**, when the command has a key.
- **Nothing assigned:** "Free. Learn a command for it" with an icon that opens Settings >
  Commands with that control already picked.
- **Earlier:** the last presses as chips; clicking one shows it again.

## What counts as a control

| Control | What it says |
|---|---|
| A Mackie surface's button (X-Touch, Mackie, KeyLab) | its built-in use, after the model's remap (the KeyLab's "Metro" is the click) |
| A fader | the channel or track it moves on the current page and bank ("Fader 4: Strings, volume") |
| An encoder | what the encoder mode makes it do ("Pan: Vocal") |
| The jog wheel | playhead or zoom (recorder), sounds (KeyLab) |
| A learned trigger (pedal, pad, free button) | its command; "only while Shift is held" for one held with another button |
| A pad on the MPC | the pad bank and the note it plays, then the tracks that note reaches |
| A key on a keyboard | the note and the tracks it plays (splits, layers, transpose), as the rig routes it now |
| A sound knob (soundTurn/soundPush) | browses or loads the selected track's sounds |

## While the help is open

- **Buttons and pads only explain; they don't act.** Pressing STOP or RECORD to find out
  what it does must not stop or record anything. Shift and other held buttons still count.
- Faders, encoders and the jog wheel also only explain. A motor fader goes back to where
  it was when you let go.
- Keys explain and do **not** sound.
- Closing: the × or Esc. A controller can't close it, since its buttons don't act.

## Where it opens

- A **?** icon in the toolbar (next to Settings), with the tooltip "What does a button do?".
- A keyboard shortcut (proposal: Cmd+Shift+/, the Mac's own help key).
- From Settings > Controllers, beside each controller.

## How it is built

1. **One description per command.** `kCommands` gets a `description` next to its `label`
   (the label stays short for menus and the shortcuts list). Tested: every command has one.
2. **The Mackie layout as data.** `xtouchButtonUse()` returns one string today. It becomes a
   table: per button, the name, the description, the Shift meaning and, for F1-F8, a meaning
   per view. The model's remap is applied first. It is used both by the help and by the
   existing "learned onto a used button" warning. Tested against what the surface does
   (each button's command matches its description).
3. **Inspect mode in the MIDI engine**, beside learn mode: while on, every message from
   every input goes to the app as "pressed" and is neither played nor triggered. The
   Mackie link gets the same switch. A pure function `explain(control, context) -> Help`
   builds the card from the profiles, the triggers, the surface table and the rig. Tested.
4. **The window** (as above): compact, icons and tooltips, no text buttons except Close.
5. Notes and pads through the rig: which tracks a note reaches, by asking the router
   without sending.

Steps 1-4 first (buttons, pedals, faders), then step 5 (keys and pads).

## Decided (2026-12-03)

1. While the help is open, buttons, pads, faders, knobs and keys **only explain**; nothing
   acts or sounds.
2. It opens **only from the app** (the ? icon, Cmd+Shift+/, Settings > Controllers). No
   controller button opens it.
3. Keys and pads show **which tracks they play** (step 5).
4. **The computer keyboard works too:** a key pressed while the help is open shows its
   command ("Space: Recorder: play / pause"), and is not run. Esc still closes the help.
