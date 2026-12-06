# Windows / Linux port: plan (draft 1)

Status: **agreed 2026-12-05; Windows step 1 and 2 done** (everything, the desktop app too, builds
with MSVC 14.52 / Visual Studio 2026; all 336 tests pass; `tormix --backend mock` runs and draws
the mixer). Step 3 (the shell) done for Windows: `platform_shell.hpp` (Mac: `mac_app.mm`,
Windows: `shell_win.cpp`) with start at login (Run key + `--at-login`), the system's save and
folder dialogs (IFileDialog, modal like the Mac's panels), Explorer for "Show in", Ctrl/Alt
shortcuts, the system's words in texts, and Tormix's own window bar: a borderless window
(SDL keeps the caption styles, so snapping and Win+arrows work), its own minimise / maximise /
close buttons at the right end of the toolbar (`App::drawWindowButtons`), and the hit test
for dragging the toolbar's empty parts and resizing from the edges (`main.cpp`). Not yet:
the Windows 11 snap layouts flyout on the maximise button (needs `HTMAXBUTTON`, which SDL's
hit test can't answer).
Step 4 (MIDI) started for Windows: WinMM through libremidi. Windows 11's own MIDI service
(midisrv, in the box since 25H2) sits behind WinMM, so ports are multi-client (checked: two
processes open every input at once). Every rig device plugged into the PC lists. WinMM
numbers a device's ports ("X-Touch", "MIDIIN2 (X-Touch)"), so USB MIDI ports take their
device's own names from the pins of Windows' USB MIDI driver, as the Mac shows them ("X-Touch
INT", "KeyLab mkII 88 DAW", "MPC Studio MPC Public"; `winmm_names.cpp`), and the controllers,
surfaces and rig files match on both systems; Cubase still matches by WinMM's name
(`PortInfo::systemName`). Vendors' drivers keep their names. WinMM ports count as hardware except
the GS synth, SysEx input has 16 buffers of 8 KB, and the DAW watch finds Cubase (and the
others) with Toolhelp32 ("Cubase14.exe" shows as "Cubase 14"). Cubase port names work on
Windows too: Cubase keys its ports there by the system name (`I|Windows MIDI|INTEGRA-7`, often
with nothing else in the item), so import and "write into Cubase" match by name, and never
between twins (two ports with one name). Still to do: try the rig (X-Touch displays, KeyLab,
the MIDISPORTs, unplug/replug); rename a port in Cubase 14 on Windows once and check that it
writes `UserName` the way Tormix does (assumed the same as on the Mac: no Windows file with a
name to copy from yet).
The Quantum connects on Windows (2026-12-06; read-only `list` checked): Universal Control for
Windows (now under Fender) has no ucdaemon; its "PreSonus Hardware Access Service" plays that
part, found through the discovery announcements. The Scarlett doesn't: Focusrite's Windows
driver owns the device, and the direct USB transport is Mac only (`usb_none.cpp`).
Plug-in windows are in `plugin_window.hpp`, Mac only until step 6. Linux has no shell file
yet (`shell_linux.cpp`), so its desktop build doesn't link until then. The macOS version was declared feature complete on
2026-12-04; this is the last big item in docs/TODO.md.

Decided (2026-12-05):
- Targets: **Ubuntu 26.04.1 LTS and newer**, and **Windows 11** (not 10). APIs that only
  exist on these systems are fine, such as Windows MIDI Services and per-process loopback.
- **Windows first** (changed 2026-12-05, was Linux first), then Linux. Windows work happens on
  the user's Windows 11 PC; Linux work on a Linux dev machine. The steps below are written for
  Linux; Windows follows the same order (see "Then Windows 11").
- **MIDI on Windows: WinMM** (changed 2026-12-06, was Windows MIDI Services). Windows 11's
  MIDI service makes WinMM multi-client, and Cubase's "Windows MIDI" ports have the same
  names. libremidi's Windows MIDI Services back end would need the App SDK runtime installed
  on every PC; worth it later only for better names or USB locations (twin devices) or
  virtual ports, which Tormix doesn't make today.
- **Shortcuts on Windows/Linux:** Cmd is Ctrl, Opt is Alt. Key bindings keep their stored names
  ("Cmd+S"), so the files are the same on every system. A binding with the Mac's own Ctrl key
  is not mapped to anything: it doesn't fire off the Mac. Full screen is F11 there (Cmd+Ctrl+F
  on the Mac).
- The goal is **the user's own rig on Linux**: Quantum HD 8, Scarlett 18i20 2nd gen,
  X-Touch, KeyLab mkII, MPC, the MIDI modules, VST3 instruments. Running well for other
  people is welcome, but the rig comes first.

## What is already portable

- Interface: SDL3 + ImGui + OpenGL. MIDI: libremidi. Audio: RtAudio. Plug-ins: the VST3 SDK
  (its `module_linux.cpp`/`module_win32.cpp` are already in `libaudio/CMakeLists.txt`).
  Export: FLAC, Ogg/Vorbis, LAME, zlib. Everything comes from FetchContent.
- `libplatform` (paths, files, processes, text) and `libmixer/src/net.cpp` already have
  Windows and Linux branches. `plugin_scan.cpp` already knows the Linux VST3 folders.
- What is Mac-only today: about 60 `#ifdef __APPLE__` blocks and two Objective-C files,
  `apps/tormix/mac_app.mm` (370 lines) and `backends/scarlett2/src/usb_mac.mm` (206 lines).
  The core libraries and `tormix-cli` should need little.

## Mac-only parts and what replaces them

| Area | macOS today | Linux | Windows 11 |
|---|---|---|---|
| Menu-bar mode, dock | `mac_app.mm` | SDL3 tray (`SDL_CreateTray`) | SDL3 tray |
| Start at login | ServiceManagement | `~/.config/autostart/*.desktop` | registry `Run` key |
| Save / folder dialogs | `mac_app.mm` | SDL3 dialogs (portal) | SDL3 dialogs |
| Show in Finder | `showInFinder` | `xdg-open` (or the FileManager1 D-Bus call to select a file) | `explorer /select,` |
| Window bar | native buttons in the toolbar | borderless + SDL hit test, own buttons | done |
| Shortcuts | Cmd | Ctrl (`key_bindings.cpp`) | Ctrl |
| Plug-in windows | NSWindow/NSView | X11 window + VST3 `IRunLoop` (Wayland only via XWayland) | HWND |
| Rack pictures | ScreenCaptureKit | XGetImage / skip at first | PrintWindow |
| `runLoop` (`instrument.cpp`) | CFRunLoop | drive the `IRunLoop` fds/timers | message pump |
| DAW watch (`daw_watch.cpp`) | libproc | `/proc` | Toolhelp32 (done) |
| Device list, "device lost", driver volume/mute (`libaudio/src/devices.cpp`, `output.cpp`) | Core Audio | ALSA (+ PipeWire) | WASAPI, `IAudioEndpointVolume` |
| USB vendor requests (Notepad source chooser) | IOKit | libusb | WinUSB/libusb (if the driver allows) |
| Audio streams | RtAudio Core Audio | RtAudio ALSA; turn on PipeWire/JACK (switched off in `Dependencies.cmake` today) | RtAudio ASIO + WASAPI |
| MIDI | libremidi Core MIDI | libremidi ALSA seq (virtual ports OK) | libremidi WinMM, multi-client through Windows 11's MIDI service |
| GL context | 3.2 core, `#version 150` | default branch already exists | same |
| Signing / install | Apple Development cert, `~/Applications` | AppImage or .deb, `~/.local` | installer, signing optional |

## The rig devices on Linux (the real risks)

1. **Quantum HD 8.** Tormix talks to PreSonus's `ucdaemon` (Universal Control), and
   Universal Control does not exist for Linux. Its audio may work class-compliant (to
   check). Mixer control would need the Quantum's own protocol without ucdaemon:
   reverse-engineering is OK when the user asks for it; **ask before any write**
   (see memory "Undocumented protocols OK"). First check: `lsusb -v`, `aplay -l`, what
   ALSA offers.
2. **Scarlett 18i20 2nd gen.** The Linux kernel driver `snd-usb-audio` has Scarlett 2
   mixer support (ALSA controls; `alsa-scarlett-gui` uses it). Two ways: (a) a
   `usb_linux.cpp` transport with libusb, which needs the kernel to release the control
   interface; (b) drive the ALSA controls instead. Decide after a look on the box; (b) is
   the likely winner.
3. **USB-MIDI devices** (X-Touch, KeyLab, MPC, MIDISPORT, INTEGRA-7, GR-55, GX-700,
   TD-25): mostly class-compliant on Linux; Roland devices may need their vendor mode
   switched to "generic". Check each with `amidi -l` / `aconnect -l`. The GR-55 freeze
   (memory) may behave differently.
4. **X-Touch / KeyLab / MPC SysEx:** must pass through ALSA seq unchanged; test the
   displays.

## Steps (Linux)

1. **Build on the box:** install the toolchain (GCC 15 or Clang, CMake, Ninja, ALSA,
   libusb, X11/Wayland dev packages for SDL3), configure, fix compile errors. First the
   libraries + `tormix-cli` + tests (`TORMIX_BUILD_DESKTOP=OFF`), then the desktop app.
   Write the package list into README.
2. **Tests green** on Linux (`ctest`).
3. **App shell:** split `mac_app.hpp` into a platform interface (`platform_shell.hpp`)
   with a Mac and a Linux implementation: tray, start at login, dialogs, show in folder,
   Ctrl shortcuts, own window bar.
4. **MIDI:** port list, rig routing, virtual ports, SysEx on the real devices.
5. **Audio:** RtAudio on ALSA/PipeWire, the system backend (`backends/system`), device
   lost/driver volume, latency limit, recording and export.
6. **VST3:** load `.so` plug-ins from `~/.vst3`, `/usr/lib/vst3`, `/usr/local/lib/vst3`;
   X11 plug-in windows and the run loop; rack pictures later.
7. **Scarlett** (see above).
8. **Quantum** (see above; investigation first, with the user).
9. **Package:** AppImage or .deb + a `.desktop` file and icon; "installed = latest build"
   like on the Mac.

Then Windows 11, same order (build, shell, MIDI via Windows MIDI Services, ASIO/WASAPI,
HWND plug-in windows, Quantum via Universal Control for Windows, Scarlett via the
Focusrite driver: direct USB is doubtful there).

## Open questions

- Which desktop session on the Linux box: Wayland (Ubuntu default) or X11? Plug-in
  windows need X11/XWayland.
- PipeWire as the audio path (Ubuntu default) or plain ALSA / JACK for low latency?
- Package format: AppImage, .deb or just "build and run" for now?
- How the repo gets to the Linux box and back (a private remote, or git bundles).
