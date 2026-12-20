# Behringer FLOW 8 – USB MIDI control notes

Tormix's implementation (`backends/flow8`) follows the "MIDI Implementation" table in Behringer's FLOW 8 user guide.
The USB facts below were read from the device itself (USB `1397:050d`, firmware 2.10 as `bcdDevice`).

## USB
- **Audio** is class compliant (UAC2), 48 kHz only, 32-bit: **2 channels to the computer** (the main mix) and **4
  from it**. That is all the firmware offers. No driver can open the other inputs to the computer.
- **MIDI**: one class compliant MIDI port, `FLOW 8 MIDI 1`. The mixer **takes** MIDI. It sends none back: not its
  settings, not changes made on its knobs or in the FLOW app, not its meters. (Behringer support, as quoted in user
  forums; nothing arrives on the port in practice.)
- A DFU interface for firmware updates. Tormix doesn't touch it.

## MIDI channels
| channel | what |
|---|---|
| 1–4 | Ch 1–4 |
| 5, 6 | Ch 5/6, Ch 7/8 (stereo) |
| 7 | USB/BT |
| 8–12 | buses: Main, Mon 1, Mon 2, FX 1, FX 2 |
| 13, 14 | FX 1, FX 2 slots |
| 15 | not used |
| 16 | global |

## Input channels (MIDI channel 1–7)
| CC | parameter | values |
|---|---|---|
| 7 | level to Main | 0 = off, 1–127 = −70…+10 dB |
| 10 | balance to Main | 0 left, 64 centre, 127 right |
| 5 | mute | 0 off, 1–127 on |
| 6 | solo | 0 off, 1–127 on |
| 1, 2, 3, 4 | EQ low, low mid, high mid, high | −15…+15 dB, 64 = 0 dB |
| 8 | gain (not USB/BT) | −20…+60 dB |
| 9 | low cut (not USB/BT) | 20…600 Hz |
| 11 | compressor (not USB/BT) | 0…100 %, above 100 = 100 % |
| 12 | 48V (Ch 1 and 2 only) | 0 off, 1–127 on |
| 13 | shown in the FLOW app | 0 hidden, 1–127 shown |
| 14, 15, 16, 17 | send to Mon 1, Mon 2, FX 1, FX 2 | as the level |

## Buses (MIDI channel 8–12)
| CC | parameter | values |
|---|---|---|
| 7 | bus level | as an input's level |
| 10 | balance (Main only) | 64 = centre |
| 8 | limiter (not FX 1/2) | −30…0 dB |
| 11–19 | 9-band EQ 62 Hz … 16 kHz (not FX 1/2) | −15…+15 dB, 64 = 0 dB |

## FX slots (MIDI channel 13, 14)
| message | parameter |
|---|---|
| program change 1–16 | preset (0 and above 16 ignored) |
| CC 1 | parameter 1, 0…100 % |
| CC 2 | parameter 2: 0 = value A, 1–127 = value B |

## Global (MIDI channel 16)
| message | parameter |
|---|---|
| program change 1–15 | load snapshot 1–15; **16 resets the mixer** (Tormix doesn't offer it) |
| CC 1 | mute both FX sends |
| note 0, velocity 1–127 | tap tempo (FX 2's delays) |

## What Tormix makes of it
- Levels: the guide gives −70…+10 dB over 1–127 and doesn't say the curve. Tormix assumes even steps in dB
  (`levelValue`). Check this on a real unit.
- With nothing coming back, Tormix keeps every value set from it (`<settings>/Devices/flow8.json`) and sends those
  again whenever the FLOW 8 connects. Values never set from Tormix aren't sent: they show the factory default.
