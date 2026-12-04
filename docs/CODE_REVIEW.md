# Code review checklist (2026-12-04)

Whole-codebase review: 7 parallel reviewers, findings merged and ranked. Tick each item when fixed (with the commit),
or mark it `won't fix` with a reason. Line numbers are from commit ac2fdae and will drift.

Severity: **C** data loss/crash · **H** high · **M** medium · **L** low · **N** nit.

## 1. Data loss and crashes

- [x] C1 `midi_view.cpp:240,499` A failed rig.json load runs with an empty rig, the next save overwrites rig.json and deletes every slot .vstpreset. Keep the bad file aside (`rig.json.bad`), block saving. Also make `rigFromJson` skip wrong-typed values and non-object tracks instead of throwing (`rig_file.cpp:239-245,320-324`).
- [x] C2 `recorder_view.cpp:407-452` Open reel / New reel while recording loses the take (finished into the old tracks, then `setTracks` overwrites). Disable while recording or finish + save first.
- [x] C3 `app.cpp:347`, `deck.cpp`, `audio_tape.cpp:207` Quit while recording loses the take (saveNow before deck finishes it); `~AudioTape` stops the writer without draining the ring or writing ARMED's caught audio.
- [x] C4 `reel.cpp:63` + `tape.cpp:150` MIDI events saved on a 1 ms grid, take begin/end exact: `flatten` drops the first note of ARMED / pre-roll takes (and re-struck notes after a cut) after reload. Round begin/end/pre to the grid or give flatten a tolerance.
- [x] C5 `audio_tape.cpp:413,564` + `recorder_audio.cpp:155-174` A writer is bound to a source index; sources are rebuilt every frame, so a mid-take change records another track's input. Bind by track id / freeze the input for the take.
- [x] C6 `tape.cpp:559-606` Pre-roll shift of the reel by `by` isn't applied to `w.fileStart`: audio of that pass plays `by` early.
- [x] C7 `app.cpp:321,347` + `layout.cpp:282-293` A broken layout.json is replaced by defaults on the next save; `LayoutStore::save` renames without checking the stream.
- [x] C8 Uncaught `nlohmann::type_error` terminates: `controllers.cpp:66-133` (`controllerFromJson`), `reel.cpp:299-330` (`loadReel`), `quantum_backend.cpp:197,224,311` + `model.cpp:153,319,328` (UCNet packets on the I/O thread).
- [x] C9 `audio_tape.cpp:144,459-499`, `recorder_audio.cpp:43`, `recorder_view.cpp:1335` fwrite/fclose unchecked, ring drops never counted (file shifts earlier), a failed fopen is never reported finished (stop returns a nonexistent file; live pass stuck in Closing).
- [x] C10 `audio_tape.cpp:75,463` + `recorder_view.cpp:2628` Crash mid-take: header size 0 → loads empty (treat 0/0xFFFFFFFF as "to end of file"). Reel never autosaves while recording (`saveAt_` pushed every frame); save after each loop pass.
- [x] C11 `audio_tape.cpp:35,45,498`, `encode.cpp:53,66` WAV sizes wrap over 4 GiB (≈3 h stereo float); 24-bit mono odd frames lack the pad byte. RF64 or refuse/split.
- [x] C12 `reel.cpp:254-295`, `rig_file.cpp:381-422`, `controllers.cpp:152` Save checks the stream before close, no fsync, `.tmp` left behind, stale .mid deleted before reel.json is replaced, .mid written in place, `savedVersion_` set on failure, one missing .mid fails the whole reel.

## 2. Live performance

- [x] H1 `app.cpp:2484` `Command::ShowMidi` shares the `ControllerHelp` case: X-Touch MIDI TRACKS opens help and sets inspecting (rig silent).
- [x] H2 `app.cpp:596` Learned MIDI commands only run in `draw()`: dead in menu-bar mode, then all fire at once. Drain in `update()`.
- [x] H3 `engine.cpp:58-79` Removing/reconnecting an input doesn't release its held notes/pedal in the router: stuck notes, note blocked from other keyboards. `Router::releaseFrom(PortRef)`.
- [x] H4 `router.cpp:91-93` Repeated Note On without Note Off is swallowed and `held_` grows forever. Retrigger / replace the entry.
- [x] H5 libremidi decoder via `ports.cpp:69` Realtime bytes inside SysEx are glued in (clock lost, checksum fails); an unterminated SysEx swallows every later note. Sanitise in `on_message`; `sysex::split` (`sysex.cpp:81`) also keeps realtime bytes.
- [x] H6 `midi_view.cpp:1755-1838,1261,1625,2298-2483` Surface / encoder / SAVE / Instruments edits only `changed()`, never `commit()`: no effect off the MIDI page, and `update()` discards them on the next port change.
- [x] H7 `instrument.cpp:680,704` + `rack.cpp:77` MIDI queue only drained in `process()`; while instruments are off it fills, drops note-offs, then fires stale notes. Drain/discard when off, panic on re-enable.
- [x] H8 `engine.cpp:307-345,118,150,176` CoreMIDI thread takes `mutex_` per message while the UI deep-copies/destroys the rig under it every edit frame; strings formatted under the lock. `shared_ptr<const Rig>` swap, structs for held buttons.
- [x] H9 `deck.hpp`, `audio_tape.cpp:383-411`, `tape.cpp:636-654`, `recorder_view.cpp:1852,3101,2629,1991` Slow work under the deck lock delays live routing: file I/O in `AudioTape::start`, `changeTempo` every drag frame over 100 undo snapshots, undo copies, per-frame `take()` copy. (Fixed: the tap runs outside the engine lock, tempo retimes on release, the take is copied only when it grows. Left: `AudioTape::start` stats a few file names under the lock — microseconds.)

## 3. Other bugs — app

- [x] M1 `daw_watch.cpp:37-39` `proc_listallpids` returns a count, divided by sizeof(pid_t): DAW often missed.
- [x] M2 `app.cpp:827-853` `channelMix` only for the focused device: master export ignores the other device's mix.
- [x] M3 `app.cpp:549,599,610` `model` reference used after Settings > Devices destroyed its session mid-frame. Defer `syncDevices`.
- [x] M4 `app.hpp:239`, `app.cpp:1427,3169-3217,3533` Hidden `focus_` swaps; focus change mid-frame mixes models. Pass `MixerSession&` explicitly. (Done as: focus changes wait for the next update(), swaps are one RAII FocusOn; the X-Touch Device Next no longer undone by the surface restore.)
- [x] M5 `midi_view.cpp:504` + `rig.cpp:152` Autosave deletes slot presets reels still reference.
- [x] M6 `sysex_tool.cpp:235,573,606` `fileForFirmware_` survives a cancelled dialog.
- [x] M7 `midi_view.cpp:1896,111` Deleted track ids reused with stale `instPending_`/`splitMode_`/`sceneMode_`/`slotSound_`/`lights_`.
- [x] M8 `midi_view.cpp:467,3681` + `calibration_page.cpp:226` `readIntegraParts` replaces the outbox (drops Master Level set); periodic level request can overwrite a pending set.
- [x] M9 `midi_view.cpp:1231`, `calibration_page.cpp:214` `std::stoul`/`stoi` on user data throw every frame.
- [x] M10 `calibration_page.cpp:481,115` MIDI-level dial rebuilt from the int each frame: slow/fine drags do nothing.
- [x] M11 `recorder_audio.cpp:93-95` "No input matches" check runs before out-of-range inputs are erased: empty take without warning.
- [x] M12 `recorder_audio.cpp:116,136-148,185` `files_.clear()` blocks on pending futures; cache keyed by bare name serves another reel's audio.
- [x] M13 `recorder_view.cpp:3381,2133` + `tape.cpp:189,601` Audio track removable while recording → recreated as MIDI track, take file dropped.
- [x] M14 `tape.cpp:509-545` + `audio_tape.cpp:417,523` ARMED record with reel shift: `startAudio` before `tellClock` → take off by `by`.
- [x] M15 `recorder_view.cpp:2672,161-381` `rebuildLanes()` every frame incl. full-reel `audioPeaks` allocations.
- [x] L1 `midi_view.cpp:2097-2124` On-screen key stuck if the keyboard stops being drawn while held.
- [x] L2 `midi_view.cpp:344,831` Performance pedal during the "Unsaved changes" dialog, then the dialog recalls the old index.
- [x] L3 `sysex_tool.cpp:793,65,184` Restore pace down to 0 ms; capture ignores input while closed (stalls handshake dumps).
- [x] L4 `soft_synths.cpp:204` Temp .vstpreset left on failed `loadPreset`.
- [x] L5 `sysex_tool.cpp:438,531`, `add_device.cpp:107` SDL dialog callbacks capture raw `this`.
- [x] L6 `midi_view.cpp:171,482` Keyboard visibility never saved.
- [x] L7 `app.hpp:208,237`, `app.cpp:376` `surfaceDevice_`/`prefsDevice_` are indexes into a rebuilt vector; store ids.
- [x] L8 `app.cpp:848` Stereo balance clamped before halving.
- [x] L9 `app.cpp:1340` X-Touch pan on a software-linked pair writes width/stereopan.
- [x] L10 `mac_app.mm:124` Reopen on any app activation (Cmd-Tab, plug-in window) — use `applicationShouldHandleReopen`.
- [x] L11 `app.cpp:3920,3946,4344` Function-local statics `dragging`/`editing`/`rename` (stuck cable drag).
- [x] L12 `main.cpp:151,160,169-172` `stoi` throws on args; `.front()` on empty arg.
- [x] L13 `main.cpp:281` + `mac_app.mm:266` Late ScreenCaptureKit completion writes to a dead stack frame.
- [x] L14 `recorder_view.cpp:377-420` / `audio_tape.cpp:377` `start()` while recording replaces writers without closing them.
- [x] L15 `tape.cpp:511-519,562` Reel shift doesn't move L/R markers and tempo grid. (markers move; the tempo grid has no offset — bar 1 is 0:00 — won't fix)
- [x] L16 `recorder_view.cpp:1966` `renameReel` allowed during the live pass.
- [x] L17 `recorder_view.cpp:3030` Tempo-marker chip ID contains its bar: drag moves one bar only.
- [x] L18 `recorder_view.cpp:459,2693` `std::system("open -R …")` with user names: shell injection. Use NSWorkspace.
- [x] L19 `audio_tape.cpp:632,810`, `recorder_view.cpp:1060,1389` Rate mismatch: nearest-sample playback vs export refusal.
- [x] L20 `recorder_view.cpp:3588`, `tape.cpp:189,662` "Remove and delete recording" deletes no WAVs; undo resurrects the track.
- [x] L21 `recorder_view.cpp:61` Time text rounds 59.97 → "00:60.0".

## 4. Other bugs — libraries and backends

- [x] M16 `output.cpp:289` `latencyMs` = max(reported, buffer), not sum: takes ≈3-6 ms late. Use `latencyOf()`.
- [x] M17 `output.cpp`, `rack.cpp:117` No sample-rate-change listener.
- [x] M18 `instrument.cpp:70,182,250,311,698` `ParameterChanges` capacity 64 but 256 edits drained per block → allocation on the audio thread; full `edits` ring drops silently.
- [x] M19 `device_model.cpp:397-457` Reused Scarlett mixer input keeps old gains in other mixes.
- [x] M20 `quantum_backend.cpp:89,145,299` `outgoing_`/`sceneListRequests_` survive disconnect; `set` accepted while disconnected.
- [x] M21 `usb_mac.mm:37-44,95-107` Completion block re-arms after close (UAF); failed `enqueueIORequest` ignored.
- [x] M22 `system_backend.cpp:273,494-511` `set()` does CoreAudio/USB I/O on the UI thread under the mutex.
- [x] M23 `registry.cpp:97` 6i6/18i8 excluded from system backend but no Scarlett model.
- [x] L22 `scarlett2/src/client.cpp:36` Late ACK consumed by the next request.
- [x] L23 `scarlett2_backend.cpp:181,238,277` `saveAt` survives close.
- [x] L24 `system_backend.cpp:278`, `mock_backend.cpp:117` `std::get<float>` throws on wrong variant; check kind in `set`.
- [x] L25 `mock_backend.cpp:146` `poll()` reads model without the lock.
- [x] L26 `system_backend.cpp:567` `connect()` drops all queued events.
- [x] L27 `ucnet.cpp:41` Body length cast to u16 unchecked.
- [x] L28 `mackie.cpp:37` Fader decode can exceed 1.0.
- [x] L29 `controllers.cpp:276` PadBanker bank out of range after `set()`; banks keyed by name.
- [x] L30 `input_help.cpp:34,48` CC 1..63 explained as a hit.
- [x] L31 `sound_files.cpp:688` "9.5" → 95 > 15; two `versionOf`.
- [x] L32 `ports.hpp:29` `PortRef::key()` ignores index when a USB location is set.
- [x] L33 `sysex.cpp:217`, `integra.cpp:107` Sizes must be pre-packed 7-bit; plain 128 → 0.
- [x] L34 `integra.cpp:73,141` INTEGRA-7 replies not checksum-checked.
- [x] L35 `rig_file.cpp:323` Duplicate track id rename can collide again.
- [x] L36 `loudness.cpp:189` Relative gate below −70 LUFS.
- [x] L37 `encode.cpp:114` LAME Info tag never written.
- [x] L38 `encode.cpp:28,67,98` Exports overwrite in place; fclose unchecked.
- [x] L39 `plugin_scan.cpp:65-98` Pipe not CLOEXEC, child keeps write end → 60 s wait.
- [x] L40 `output.cpp:186` RtAudio disconnect listener closes the stream on another thread.
- [x] L41 `rack.cpp:102` Snapshot freed after 1 s timeout even if still in use.
- [x] L42 `instrument.cpp:286` CC7/CC10 apply to the whole instrument on any channel.
- [x] L43 `output.cpp:95` No FTZ/DAZ on the render thread.
- [x] L44 `net.cpp:121` `connect` errno not checked for EINPROGRESS.
- [x] L45 `devices.cpp:73,176` Every volume/mute call re-enumerates devices.
- [x] L46 `types.cpp:105` `formatValue` casts a negative float to size_t.
- [x] L47 `session.cpp:27,39` `lastScene_`/`scenes_` survive disconnect.
- [x] L48 `controllers.cpp` ~~`controllerToJson` drops `lights`/`suggest`~~ (fixed); ~~`clamped()` maps negatives to 0~~ (fixed: -1); `DeviceReturn` keyed by name: won't fix (the recorder and the export name hardware by port name throughout; two identical modules would need PortRef along that whole path).

## 5. CLI

- [x] H10 `tormix-cli/main.cpp:1588-1608` `plugins test` hangs on a failed preset (jthread ignores its stop token).
- [x] H11 `tormix-cli/main.cpp:1688-1735,1512` `plugins play` early returns free `inst`/atomics while the audio callback runs.
- [x] M24 `tormix-cli/main.cpp:179-221` `stoi`/`stod` uncaught; ranges not checked. One `parseNumber<T>`.
- [x] L49 `tormix-cli/main.cpp:762` `startInstruments` lacks the GUI's output-pair fallback (silent on 2-output devices).
- [x] L50 `tormix-cli/main.cpp:1382,1353,1374` `destinationIndex` −1 and getData sizes unchecked.
- [x] L51 `tormix-cli/main.cpp:753,1496` Two `--pair` parsers, different defaults, second number unchecked.
- [x] L52 `tormix-cli/main.cpp:1690,1719` Rig-specific defaults ("Quantum", "KeyLab mkII 88 MIDI").
- [x] L53 `tormix-cli/main.cpp:1-27,110-158` Help out of date; unknown options ignored; `--backend` omits system.
- [x] L54 `tormix-cli/main.cpp:911` `migratePrefs` only in `midi run`.
- [x] L55 `tormix-cli/main.cpp:432` `set` hint omits dB for Volume.

## 6. Structure

- [ ] S1 Split `App` (DeviceSet, SurfaceBridge, CommandRouter, MixerPage, DevicesPage, RecorderBridge, ControllerHelp, ReelLinks).
- [x] S2 Split `RecorderView`: export + live-pass pipeline into a tested unit.
- [x] S3 Split `MidiView`: IntegraLink, ControllerFeedback, CubaseNames; `drawTrackSettings`, `drawCalibrationPrefs` long. — *`drawCalibrationPrefs` (App) goes with S1.*
- [x] S4 `Engine::onMessage` → pure dispatcher; `poll` split.
- [x] S5 Hidden state: `Toolbar` statics, Cubase `static setups`, `thread_local gTempo` (dawproject), `fileForFirmware_`.
- [x] S6 One backend contract before connect / after disconnect, documented in backend.hpp.
- [x] S7 `tormix_platform` library (paths, processes, net, text, files) usable by libmidi/libaudio; no more `getenv("HOME")`.
- [x] S8 `sound_import.cpp` recognise/read in different orders, parse twice: one table.
- [x] S9 Recorder `sync()`/`TapeTempo::sections()` rebuilt per call; `publishPlayback` formats a key per frame; `exportProject` loads whole WAVs for headers.
- [x] S10 `midi_view.cpp:291` `update()` pushes controls/pad banks to the engine every frame.
- [x] S11 `app.cpp:2316` `handleShortcuts` parses all bindings every frame.
- [x] S12 `xtouch.hpp:216,273` `follow_`/`page_` dead code.
- [x] S13 Destruction order: `recorder_` declared before `midi_` (`app.hpp:137,295`).

## 7. Duplication

- [x] D1 Atomic file write ×7 + in-place writes ×6 → `writeFileAtomic` (flush, fsync, close check, rename, cleanup). Also `readFile`.
- [x] D2 `lower`/`trim`/`containsNoCase` ×20 → `text.hpp`.
- [x] D3 dB↔gain ×25 with floors −60/−80/−96/−100/−120, two `dbToGain` → `levels.hpp` with named floors.
- [x] D4 Plug-in cache load/scan/save + lookup-by-name (different match rules) → libaudio `plugins::loadCache/saveCache/findInstrument`.
- [x] D5 Rig instrument → `Rack::Spec` + pair fallback (CLI vs GUI).
- [x] D6 Device-name matching ×4 → `matchDevice`; `inputNames` re-implements devices.cpp.
- [x] D7 Roland checksum/RQ1/DT1 in integra vs sysex; name-trim loops ×5; GM drum names ×2; note-name table; Cubase folder discovery ×2; two XML readers.
- [x] D8 mock vs system backend (splitInputParam, link mirroring, scenes, addParam) → `SoftModel`.
- [x] D9 Byte helpers ucnet vs scarlett2; `makeParamValue` vs `putPath`.
- [x] D10 Backend thread patterns → `jthread` + `stop_token` everywhere.
- [x] D11 UI: strip chrome ×5, fader block ×4, meters ×3, text fit ×3 (UTF-8 unsafe), Seg corners ×4, alpha helpers, `linkedFloat`/`floatControl`, session lookups ×5, strip partner ×6, char-buffer copy ×15, `find(selected_)` ×12, INST browse ×3, `panText`/`curveText` copies, `pairItems`/`pairCombo`, GL texture upload ×2, port slug ×2, sysex_tool type lookup ×5.
- [x] D12 `saveWav`/`writeHeader` vs `encode.cpp` writer; steady-clock seconds ×3; `safeName` vs `safeFileName`; note pairing ×2; visible-span subtraction ×2; meter fall ×3; time text ×2; local date stamp ×2; `.syx` read ×2; Port Setup export ×2; CLI `hex`. (Port Setup ×2: the CLI previews, the app writes; both already go through `exportCubaseNames`, nothing left to share.)
- [x] D13 `rack.cpp` waitBlocks loop ×3.

## 8. Style

- [x] Y1 Error convention: `expected<…, string>` vs `expected<…, Error>` vs bool/optional; `saveWav` bool; ~100 `(void)session().set(...)`. Write it down, apply. — *Written in docs/CODING_STYLE.md; `saveWav` returns expected; the app's 37 ignored `set` calls go through `App::setParam` (failures in the status line); the remaining `(void)`s say why.*
- [x] Y2 JSON: `ordered_json` everywhere, one indent.
- [x] Y3 Namespaces for cubase/controllers/screen. — *screen.hpp in `midi::screen` (generic names: Bitmap, pack7, Tile); cubase and controllers keep `tormix::midi`, their names already carry the prefix like the rest of libmidi.*
- [x] Y4 Comment fixes: xtouch.hpp 236/257/313/188; engine.hpp 90; AudioSettings range; soft_mixer.cpp 81/128; recorder stale comments; duplicated comments (soft_synths.hpp 88, recorder_view.hpp 282/403, app.hpp 192).
- [x] Y5 Small: `midi_view.hpp` public/private mix and public `supportedSearch_`; dead `hp`; indentation 3439; empty namespace sysex_tool 317; `(void)engine`; `latencyText` namespace; `kPi`; shadowing `row`/`note`; `const_cast` in `exportTarget`; `atoi`; `std::get` vs `get_if`; view strings → enum; `Inset` RAII; `EndGroup` vs `tb.endGroup`; `markLayoutDirty` on mix change; include order in CLI and soft_synths; `hasEditor()` unused.

## 9. Build and tests

- [x] B1 Warning-clean build + `TORMIX_WERROR` option (rig.cpp:140, devices.cpp:267, test_midi_rig.cpp).
- [x] B2 `BUILD_TESTING OFF` before ogg; C archive flags; `URL_HASH` for doctest/SDL3/imgui/zlib; `TORMIX_VST3_DIR` from source dir.
- [x] B3 CLI links scarlett2/mixer explicitly; duplicate library link warnings.
- [x] B4 `doctest_discover_tests`; unique temp dirs.
- [x] B5 Flaky real-time tests (ARMED, Scarlett 2 s save): inject clocks.
- [x] B6 Tests for: QuantumBackend, Engine, Rack add/remove while rendering, Instrument::process, system backend `set`, malformed JSON (rig, controllers, reel), SysEx with realtime bytes, router repeated Note On, PadBanker, LayoutStore save failure, reel round trip of ARMED first note.
- [x] B7 tools/*.py: `with open`, CLI path lookup.
