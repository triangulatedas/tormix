# Code review, 2026-12-24

The whole codebase at 6d8c147: logic errors, duplication, complexity and coding standards. Ticked = fixed.

How sure each one is: **R** reproduced with a small program, **T** traced in the code but not run,
**P** plausible, the unverified part is said. Nothing was run on real hardware, macOS or Windows.
Files are in `apps/tormix` unless a path is given. Line numbers are those of 6d8c147.

Baseline: no warnings with `-Werror`; 432 tests pass with the address and undefined-behaviour sanitizers;
the thread sanitizer finds one race, in a test's fixture (`tests/test_scarlett2_alsa.cpp:92`, `FakeControls`).

## 1. Crashes and lost work

- [x] 1. **T** Lanes: a `Track&` is used after an edit rebuilt `tracks_` (`recorder_lanes.cpp:622, 658, 1188, 1400, 1432, 1594, 1789`, `recorder_view.cpp:1010`).
- [x] 2. **R** A wrongly typed field or invalid UTF-8 throws and nothing catches it: `libmidi/src/rig_transfer.cpp:147`, `libmixer/src/device_settings.cpp:116`, `libaudio/src/plugins.cpp:55-92`, `recorder_view.cpp:357` (T), `libmidi/src/xml.cpp:29` (code points from U+10000).
- [x] 3. **T** Importing a rig overwrites its instrument sounds with the loaded ones; the backup of the old rig lacks its sounds (`midi_view.cpp:265`).
- [x] 4. **T** Unsaved takes are lost when a save fails and another reel is opened or made (`recorder_view.cpp:253`).
- [x] 5. **T** Saving a reel without the mixer or a plug-in there erases its recorded scene, mix and sounds (`reel_links.cpp:23`). Recording while "Saved with the reel" waits skips the guard `saved()` has (`app.cpp:155`).
- [x] 6. **T** "Apply to scenes" stores whatever mix is loaded, also when another scene was recalled meanwhile (`calibration_page.cpp:716`).
- [x] 7. **T** Quitting during a firmware update stops it without asking (`main.cpp:691`, `sysex_tool.cpp:119`).
- [x] 8. **R** A WAV with no samples aborts builds with `_GLIBCXX_ASSERTIONS`, as Arch's packages are (`libaudio/src/audio_tape.cpp:79`); recording an instruments track with the stream closed makes one (T).

## 2. Wrong sound or timing

- [x] 9. **R** Found notes can end before they start, and hang (`libaudio/src/find_notes.cpp:366`).
- [x] 10. **R** The last pitch-bend reset is dropped at the take's end (`note_events.cpp:27`).
- [x] 11. **R** One long, mostly quiet take gives "No notes found" (`libaudio/src/find_notes.cpp:293, 624`).
- [x] 12. **R** A tempo change while recording puts the take outside its range (`libmidi/src/tape.cpp:726`).
- [x] 13. **R** A sounding tape note hangs when its track is muted, recorded over, or its take deleted or moved (`libmidi/src/tape.cpp:1363`). **T** Also when a DAW pauses the engine (`libmidi/src/engine.cpp:298, 393`).
- [x] 14. **R** A gap in the audio stream while recording isn't filled: what follows is early (`libaudio/src/audio_tape.cpp:609`). **T** A new sample rate keeps the old one in the file.
- [x] 15. **R** Silence for a slow disk goes before the audio still queued (`libaudio/src/audio_tape.cpp:545`).
- [x] 16. **R** Undo reverts mix and view settings and removes tracks added since; it doesn't restore tempo changes and markers a take shifted (`libmidi/src/tape.cpp:762`).
- [x] 17. **R** Loop recording with a pre-roll before 0:00 cuts the first pass short (`libmidi/src/tape.cpp:1503`).
- [x] 18. **R** Notes hidden by trimming come back at 0:00 after save and load (`libmidi/src/reel.cpp:66`).
- [x] 19. **R** Copy, paste and combine get note ends wrong after a cut or trim (`libmidi/src/tape.cpp:1046, 1108`).
- [x] 20. **R** A third take brings back controls the second replaced (`libmidi/src/tape.cpp:184`).
- [x] 21. **R** MIDI clock stops after slowing down and bursts after speeding up (`libmidi/src/midi_clock.cpp:35`).
- [x] 22. **R** Notes and pedals the app releases aren't recorded as released (`libmidi/src/router.cpp:67, 159, 173`).
- [x] 23. **R** Pitch bend sticks when the selected track changes (`libmidi/src/router.cpp:60`).
- [x] 24. **R** Starting mid-song sends CC 6 before its RPN (`libmidi/src/tape.cpp:1444`).
- [x] 25. **P** Stop can race the deck thread and send a Note Off before its Note On; 20,000 cycles never showed it (`libmidi/src/deck.cpp:40`).

## 3. Mixer and backends

- [x] 26. **R** Quantum over USB: stereo pairs are stale after a link or unlink (`backends/quantum/src/usb_backend.cpp:626`).
- [x] 27. **T** Notepad-8FX: the feedback guard is lifted even when the USB command failed, as it always does on Linux (`backends/system/src/system_backend.cpp:442`).
- [x] 28. **R** Settings import loses pans when a link changes, and writes the speakers before the speaker mode (`libmixer/src/device_settings.cpp`).
- [x] 29. **R** CLI `set` and `import --write` confirm FLOW 8 changes never sent; **T** likewise the system backend's hardware values.
- [x] 30. **T** Scarlett: letting go for Focusrite Control keeps `saveAt` and `ownLevel` (`backends/scarlett2/src/scarlett2_backend.cpp:186`).
- [x] 31. **T** Quantum over UCNET follows any device's announcement: two Quantums reconnect forever (`backends/quantum/src/quantum_backend.cpp:186, 255`). **P** Another computer's daemon too.
- [x] 32. **T** Unreadable backend state files are overwritten without `platform::keepAside`.
- [x] 33. **P** macOS: SIGPIPE when ucdaemon closes the connection (`libmixer/src/net.cpp:162`).
- [x] 34. **T** UCNET and Scarlett `set()` differ from the contract in `backend.hpp`.
- [x] 35. **T** Scarlett writes routing before the mix gains: a short burst at the old gains (not measured).
- [x] 36. **T** System: a volume change can jump back for up to 1 s (`check()` runs before `flushHardware()`).
- [x] 37. **P** Quantum USB: no rate or clock until reconnect if ALSA's card comes later than the control interface.

## 4. App and controllers

- [x] 38. **R** Double-click reset of a fader or pan jumps back on the next mouse move (`widgets.cpp:179, 359`).
- [x] 39. **T** Shortcuts stay off, and MIDI learn armed, after leaving Settings while it waits for a key (`app_commands.cpp:66`).
- [x] 40. **T** A fader touched while the bank, mix or view changes stays held until reconnect (`libsurface/src/xtouch.cpp:215`, `app_surface.cpp:374`).
- [x] 41. **T** LoopbackSends adopts sends the user made, sets them to 0 dB and later turns them off (`loopback_sends.cpp:62`).
- [x] 42. **T** Started at login without a tray, Tormix is invisible (`main.cpp:672`).
- [x] 43. **T** Track mute and solo act on the hidden mixer channel in the recorder view (`app_commands.cpp:175`). Check the intent.
- [x] 44. **T** Exports add `.json` after the overwrite question (`app_devices_page.cpp:211`, `app_rig_transfer.cpp:59`); a device export takes the device shown when the dialog closes.
- [x] 45. **T** Soft-linked strips: the X-Touch shows width but turns pan (`app_surface.cpp:189, 415`); EQ and dynamics sections are missing (`app_mixer_page.cpp:996`).
- [x] 46. **T** Control surfaces stay lit on quit and on a port change (`surface_bridge.cpp:17`).
- [x] 47. **T** "Add a sound list" keeps a port index into a list that changes (`add_device.cpp`).
- [x] 48. **T** The strip menu's rename can show and use another track's name (`midi_page.cpp:462`, `midi_track_panel.cpp:131`).
- [x] 49. **T** Selections survive a change of reel: Delete can hit an unselected take (`recorder_view.cpp`).
- [x] 50. **T** A new MIDI track can reuse a deleted track's id and its recordings (`midi_view.cpp:36`).
- [x] 51. **T** The note search is tied to the reel's name and the take's old position (`recorder_view.cpp:775`).
- [x] 52. **T** Moving the reels folder moves every subfolder, and stops half-way on an error (`recorder_view.cpp:34`).
- [x] 53. **T** A failed rig save still deletes slot snapshots and isn't retried (`midi_view.cpp:282`).
- [x] 54. **R** Ports that move keep the sound lists on the old location, and `sibling` isn't updated (`libmidi/src/rig.cpp:319`).
- [x] 55. **R** XML: `>` in an attribute ends the tag; a million nested tags overflow the stack (`libmidi/src/xml.cpp`).
- [x] 56. **T** A command button needs an extra press after opening the controller help (`libmidi/src/engine.cpp:205`).

## 5. Plug-ins and audio

- [x] 57. **T** Updated Linux plug-ins aren't scanned again (`libaudio/src/plugin_scan.cpp:69`).
- [x] 58. **R** A plug-in that prints while loading is listed as broken (`libaudio/src/plugin_scan.cpp:245`).
- [x] 59. **T** Editor changes are lost while the instrument isn't processed (`libaudio/src/instrument.cpp:591`).
- [x] 60. **T** `Impl::program()` can allocate on the audio thread (`libaudio/src/instrument.cpp:448`).
- [x] 61. **T** Late blocks count twice on Linux (`libaudio/src/output.cpp:238`).
- [x] 62. **P** Use after free if an instrument is removed as the device is lost (`libaudio/src/rack.cpp:47`).
- [x] 63. **P** Other programs' sound may not return after a PipeWire restart (`libaudio/src/computer_sound.cpp:158`).

## 6. Smaller

- [x] CLI: `set … nan` passes the range check; `midi send 5g` sends `05`; `midi route --save` may free the rack before the engine when saving fails; `scarlett probe` can't work on Linux.
- [x] A key-range handle changes the range on a plain click (`midi_page.cpp:628`).
- [x] `sg` is used after `segments_.erase` (`recorder_lanes.cpp:497`).
- [x] New reel writes empty folders when there is any audio track (`recorder_view.cpp:329`).
- [x] The pending INST sound isn't cleared when the instrument list changes (`midi_view.cpp:412, 881`).
- [x] `saveSettings()` writes each frame while the tempo is dragged with a pre-roll in bars (`recorder_view.cpp:1119`).
- [x] **P** The SysEx tool may miss INTEGRA-7 dump blocks (`integra_link.cpp:84`).
- [x] **P** Windows: a reel can be named with characters a folder can't have (`recorder_toolbar.cpp:542`).
- [x] KWin's script file stays without KWin (`window_place_linux.cpp:96`); the Windows maximise hook isn't cleared at shutdown (P, `main.cpp:578`).
- [x] Esc in a port combo cancels the whole rig import (`app_rig_transfer.cpp:118`).
- [x] Sound list text cut at 2048 bytes inside a UTF-8 character reads as Latin-1 (`libmidi/src/sound_files.cpp:75`).
- [x] `readSmf` accepts data bytes from 0x80; `dawproject.cpp` leaves its `.tmp` on failure; one wrong field rejects all of layout.json (P).
- [x] `Info.plist.in` says "All rights reserved"; the rest says GPL-3.0-or-later.
- [x] A pre-release tag (`v0.10.0-rc1`) breaks the packages workflow.

## Duplication

- [x] The two input strips share `drawFaderSection`; the pan and width of a pair, `setStereoWidth`.
- [x] Mock and system backend: `setWithPair` and `scenes::` in `soft_model.hpp`. The system backend says when its mix can't be saved.
- [x] Tape edits end in `Tape::edited`, and `playTakes` after takes changed. The recorder's take notes come from `pairNotes`.
- [x] Snapping: `snapTargets`. Patches: `InstrumentProfile::patch`.
- [x] Write beside, then rename: `platform::replaceFile`, which also syncs to the disk.
- [x] `wantsInputs` takes the exact name first, as `Output::open`.
- [x] `decodeXml`, `collapseSpaces`, `lower`, `firstNumber`, `trailingNumber` in `platform/text.hpp`; little-endian readers in `platform/bytes.hpp`.

Left apart on purpose:

- The other note pairings: a key struck again counts differently for what a take covers, a cut, a segment and the display.
- The backends' state files share the reading and writing; what they hold differs. Their threads wake in different ways.
- `endpointVolume` (Windows) and `Output::open`: one walks Windows' own list, the other keeps every match to try.
- `systemDeviceId` and `instrumentId` make ids that are saved: their rules can't change.

## Complexity

| | At 6d8c147 | Now |
|---|---|---|
| Functions | 2,906 | 3,161 |
| Cyclomatic complexity over 30 | 91 | 76 |
| Over 60 | 24 | 8 |
| Over 100 lines | 46 | 30 |

| | Code | Was | Now |
|---|---|---|---|
| [x] | `RecorderView::handleLane` | 220 | hover, press, drag, release and menus apart |
| [x] | `XTouch::handle`, `update` | 147 each | by control group |
| [x] | `main()` | 127 | starts the program; `MainWindow` has the window, its place, the tray and the loop |
| [x] | `drawExportWindow` | 121 | a function per section |
| [x] | `App::run` | 121 | a function per command group |
| [x] | `rigFromJson` | 104 | a reader per section |
| [x] | `QuantumBackend::session` | 103 | a `Connection`, and a function per kind of message |
| [x] | `drawBody`, `drawTrackHeader`, `drawControlLane` | 92-100 | layout, drawing and the mouse apart |
| [x] | `drawRouterView`, `applySurface`, `drawToolbar` | 80-90 | by row and cell; by action; by menu |
| [x] | `AudioTape::process`, `usbWrite` | 72 | clock, inputs, meters, playback; one table of settings |

- [x] Calibration, the cables' picture and rig transfer are classes of their own (`CalibrationPage`, `Cabling`, `RigTransferPage`), on `AppPage`.
- [x] The CLI has a file per command group.
- [x] Found on the way: recalling a sound slot read a track after the rig had replaced it (`midi_view.cpp`, `recallSoundSlot`).

Left as they are:

- `App` keeps the settings window and what the control surfaces do: the surfaces' actions reach into the mixer, the MIDI view, the recorder and the scenes.
- `MidiView`, `RecorderView`, `tape.cpp` and `audio_tape.cpp` are still large. Splitting them changes who owns what, not only where the code is.
- `drawIcon` (129) and `mackieButtonName` (63) are flat switches.
- Next in line: `drawTakes` (74), `readIns` (64), `drawMixer`, `drawAudioSettings`, `drawBrowser`, `drawTempoMarks` (61 each).

## Coding standards

- [x] Exceptions crossed library boundaries in the JSON readers (2).
- [x] `encode()` returns `std::expected`; the FLOW 8's thread is a `std::jthread` with a stop token; the rig file keeps its fields in order.
- [ ] About 1,700 lines are over 120 columns, 70 over 160; there is no `.clang-format`.
- [x] Every push to main is built and tested on Linux and Windows, warnings as errors (`.github/workflows/build.yml`). Not on macOS, on purpose.
- [x] Stale or misplaced comments. Two were wrong: the recorder's tap is called with the engine's lock let go (`deck.hpp`, `engine.hpp`).
- [x] The race in the test's fake sound card (`tests/test_scarlett2_alsa.cpp`).

## Review of the changes

6d8c147..7cdba94, read again by a second reviewer. Three faults, all from the fixes above; none from the restructuring.

- [x] **R** (the tape's half; the engine's is traced) A module switched on while recording: the sound Tormix sends it again was recorded, as a take over what is there. Only what is let go of is recorded then.
- [x] **R** Loopback sends Tormix turned on were taken for the user's after a restart, or when the interface had been away, and never turned off. They are kept in the layout, and until their interface is back.
- [x] **P** Saving failed on a file system that can't flush to the disk.
