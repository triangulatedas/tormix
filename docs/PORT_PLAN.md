# Windows / Linux port: plan (draft 1)

Status: **agreed 2026-12-05; Windows step 1 and 2 done** (everything, the desktop app too, builds
with MSVC 14.52 / Visual Studio 2026; all 336 tests pass; `tormix --backend mock` runs and draws
the mixer). Step 3 (the shell) done for Windows: `platform_shell.hpp` (Mac: `mac_app.mm`,
Windows: `shell_win.cpp`) with start at login (Run key + `--at-login`), the system's save and
folder dialogs (IFileDialog, modal like the Mac's panels), Explorer for "Show in", Ctrl/Alt
shortcuts, the system's words in texts, and Tormix's own window bar: a borderless window
(SDL keeps the caption styles, so snapping and Win+arrows work), its own minimise / maximise /
close buttons at the right end of the toolbar (`App::drawWindowButtons`), and the hit test
for dragging the toolbar's empty parts and resizing from the edges (`main.cpp`). The Windows 11
snap layouts flyout on the maximise button: SDL's hit test can't answer `HTMAXBUTTON`, so a
subclass of SDL's window answers it ahead of SDL (`systemMaximizeButton` in `shell_win.cpp`),
clicks it itself and tells the app how to draw the button (the mouse is the system's there).
Checked: the button answers HTMAXBUTTON, its neighbours don't, and the snap layouts come up.
Installer (2026-12-06): `cmake --build build-win --target installer` stages tormix.exe, the
C++ runtime beside it and the licences (`cmake --install --component tormix`), and Inno
Setup 6 makes `Tormix-<version>-Setup.exe` (`installer/tormix.iss`). It installs for the
user without an administrator prompt (`%LOCALAPPDATA%\Programs\Tormix`), with a Start menu
entry carrying the notifications' app id. The uninstaller removes the login entry and the
app id; settings stay. Not signed: postponed until people actually download it (then: Trusted
Signing, a CA certificate on a token or in the cloud, or SignPath for open source, through a
build setting that stays empty in the repository). Checked: a silent install, tormix --version from it, a silent
uninstall that leaves nothing.
Step 4 (MIDI) started for Windows: WinMM through libremidi. Windows 11's own MIDI service
(midisrv, in the box since 25H2) sits behind WinMM, so ports are multi-client (checked: two
processes open every input at once). Every rig device plugged into the PC lists. WinMM
numbers a device's ports ("X-Touch", "MIDIIN2 (X-Touch)"), so USB MIDI ports take their
device's own names from the pins of Windows' USB MIDI driver, as the Mac shows them ("X-Touch
INT", "KeyLab mkII 88 DAW", "MPC Studio MPC Public"; `winmm_names.cpp`), and the controllers,
surfaces and rig files match on both systems; Cubase still matches by WinMM's name
(`PortInfo::systemName`). Vendors' drivers keep their names. SysEx input works (checked: the INTEGRA-7's and the KeyLab's
identity replies, the INTEGRA-7's expansions); libremidi dropped it on WinMM until Tormix turned
off its ignore_sysex/timing/sensing defaults. WinMM ports count as hardware except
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
part, found through the discovery announcements. A Quantum that is switched off is told by
its audio endpoints: `systemDevicePresent` asks Windows for the active ones (IMMDeviceEnumerator,
"Main L/R (2- Quantum HD 8)"; 6–9 ms a call). Checked by switching it off and on: absent
within a second, present again when it came back. The Scarlett connects on Windows too
(2026-12-06, read-only): not over USB, but through Focusrite's own driver, which passes
Scarlett 2 commands on (`usb_win.cpp`; see "The Scarlett on Windows" below).
Step 5 (audio) started for Windows (2026-12-06): RtAudio's ASIO back end next to WASAPI
(`rt_devices.cpp`). ASIO's devices list first, so an interface opens as one device with all
its channels ("Quantum HD ASIO", 30 in / 30 out; "Focusrite USB ASIO", 18 / 20) rather than
WASAPI's stereo endpoints. A driver is named for a family, so a setting holding its name
without "ASIO" finds it ("Quantum HD 8"); Focusrite's driver serves the Scarlett. When an
ASIO driver won't open (another program holds it), the next match opens (WASAPI). ASIO has
no default device: the system output stays WASAPI's. A process holds one ASIO driver at a
time and asking means loading every installed one (0.4 s with PreSonus' dozen), so ASIO
devices are looked at no more than every 30 s and not at all while Tormix plays through one.
Drivers that only wrap the system's own devices (Generic Low Latency, Steinberg built-in,
ASIO4ALL, FlexASIO, Realtek) are never loaded: loading the Generic one brought up a Windows
Installer window each time Tormix looked.
RtAudio is patched (`patch_rtaudio.cmake`) to report the driver's current rate (so Tormix
doesn't switch it) and to only count a driver's reset request, which Output treats as the
device lost. Checked: test tones through both, 128 frames, 2.9 ms (Quantum) and 8.2 ms
(Scarlett), no late blocks. Not yet checked: switching the Quantum off while it plays
through ASIO; Cubase taking the driver while Tormix holds it.
Also done (2026-12-06): a WASAPI device lost (RtAudio stops the stream when the device fails,
which Output takes as lost); the latency figures from the open stream (RtAudio patched to give
each side's latency); driver volume and mute through the WASAPI endpoint of that name
(`IAudioEndpointVolume`: the whole side with mute, each channel volume only; ASIO devices have
none). Checked: every endpoint here reads a level within its range. Not yet checked: pulling
a WASAPI device while it plays; setting a level from Tormix.
A running DAW (found as before) now shows as a filled "Paused for Cubase 14" badge in the
toolbar on every system, and on Windows as a toast when Tormix lets go and when the DAW
quits (`notify()` in `platform_shell.hpp`: Tormix registers an app id for the user,
`HKCU\Software\Classes\AppUserModelId\Tormix`, with its name and icon; C++/WinRT from the
headers libremidi generates). On the Mac through UNUserNotificationCenter (2026-12-06; macOS
asks once; silent; shown while Tormix is in front too; a click opens the window). Not built
or tried on a Mac yet. Linux: not yet.
Step 6 (VST3) done for Windows (2026-12-06): the scan runs each plug-in file in its own
process (CreateProcess with only a pipe and NUL handed over, killed after the time limit,
a crash told by its exit code), and finds `C:\Program Files\Common Files\VST3` (ML Drums,
Groove Agent 5, HALion 7). Editors open in a plain top-level window (`plugin_window_win.cpp`):
SDL's event pump already dispatches every message of the UI thread, so they need no run loop
of their own (`runLoop` pumps messages for the developer checks). Sizes are pixels; the editor
gets the window's DPI as its content scale. Rack pictures: PrintWindow with
PW_RENDERFULLCONTENT, which sees what the graphics card drew too. Presets: `Documents\VST3
Presets` and `ProgramData\VST3 Presets`. Checked with `tormix --capture-plugin`: all three draw
and come out whole. Moved to a monitor of another scale (WM_DPICHANGED), the window keeps its
size in pixels and the plug-in gets its new content scale (it may ask for another size). Not
yet: checking that with two monitors,
playing them through the app with the rig.
Plug-in windows are in `plugin_window.hpp` (Mac and Windows; Linux at step 6). Linux has no shell file
yet (`shell_linux.cpp`), so its desktop build doesn't link until then. The macOS version was declared feature complete on
2026-12-04; this is the last big item in docs/TODO.md.

Linux step 1 done (2026-12-18, on the dev machine: TriOS, GCC 16.2, KDE Plasma on Wayland, no
rig): everything builds without a warning (`-DTORMIX_WERROR=ON`), all 350 tests pass, and
`tormix --backend mock` runs natively on Wayland with Tormix's own window buttons. Found on the
way: GCC warns about designated initializers that leave members out (off for GCC, as Tormix
means them); `listReels` threw on a folder it may not read (in /tmp: systemd's private ones);
the GL context asked for 3.0 core, which doesn't exist (now 3.2 core, `#version 150`,
everywhere: Windows too). **ALSA lists a program's own MIDI ports**, unlike CoreMIDI and WinMM:
every port Tormix opened made a "Tormix" port it then opened too, until the kernel's 64
sequencer clients for programs were used up (63 here), and libremidi crashed on the client it
couldn't make. Now Tormix's clients are named "Tormix", their ports are never listed, and
libremidi is patched to report the failed client (`patch_libremidi.cmake`). For step 4: each
libremidi input and output is still a client of its own (4 here; a rig of 20 ports needs 20 of
the 64): one shared client (libremidi's `context`) is better. `shell_linux.cpp` is in, with what
is simple working (no frame, double-click on the toolbar, autostart, the portal's dialogs
through SDL, the folder in the file manager) and the rest marked "Step 3": notifications, the
Trash, one Tormix at a time, selecting a file in Dolphin, the save dialog's suggested name
(SDL 3.2 doesn't pass it to the portal).

Linux step 2 done (2026-12-18): all tests pass ten times in a row in parallel, and again
under AddressSanitizer and UndefinedBehaviorSanitizer (a build of its own: `-fsanitize=
address,undefined`, Debug, `TORMIX_BUILD_DESKTOP=OFF`). They found three tests reading past
their own data (a made-up MIDI file 4 bytes shorter than the test said, which had hidden that
a reel's MIDI file cut short loaded as if fine; two X-Touch tests reading every SysEx as if 15
bytes long), a read past a track's end in `readSmf` (a meta event at its last byte), and a
signed overflow in 32-bit integer export. Fixed: a track longer than its file is now an error
(the reel lists it as a problem), a meta event with no room ends its track. Left alone: LAME
and Vorbis report undefined shifts and one index out of bounds inside their own code (old,
known upstream). Two tests are opt-in by environment and were run by hand:
`TORMIX_TEST_SYSTEM_DEVICE="Default ALSA Device"` passes; the VST3 ones need a Linux VST3
instrument (step 6). Seen on the way, for step 5: ALSA's devices list with 0 Hz and no latency
figures, and the two NVidia cards' outputs come out with the same names.

Linux step 3 written (2026-12-18), the shell (`shell_linux.cpp`): all of it over the session's
D-Bus through sd-bus (libsystemd), on a thread of its own; what the bus hears for the app runs
on the main thread through `SDL_RunOnMainThread`. No GTK, no appindicator.
- **One Tormix at a time:** the bus name `io.github.triangulatedas.Tormix` (`kAppId`, also the
  Wayland app id: the desktop file's name in step 9). A second start calls the first one's
  `org.freedesktop.Application.Activate` and exits. Checked: the second start exits at once.
- **Tray:** SDL's tray needs GTK3 and libayatana-appindicator (not on TriOS), so Tormix is its
  own StatusNotifierItem with a `com.canonical.dbusmenu` menu (Open Tormix, Quit Tormix), on a
  bus connection of its own: closing it takes the icon away. Registered again when plasmashell
  restarts. Checked: KDE's watcher lists it, the icon and menu answer, Quit from the menu ends
  Tormix and the item goes.
- **Notifications:** `org.freedesktop.Notifications`, the same tag replaces the last one, a
  click opens the window. Checked with a stand-in `reaper`: "Paused for REAPER", then "Tormix
  took over again" replacing it.
- **Dialogs:** the portal's FileChooser called directly, with the suggested name, the folder,
  a filter and the window as parent; SDL's dialogs where there is no portal.
- **File manager:** `FileManager1.ShowItems` (Dolphin selects the file) / `ShowFolders`;
  `xdg-open` without it.
- **Trash:** the freedesktop Trash in libplatform (`freedesktop.cpp`, tested): the home Trash,
  or `$topdir/.Trash-$uid` on another file system.
- **DAW watch:** Ardour, Mixbus, Bitwig Studio, REAPER, Qtractor, Rosegarden, MusE, LMMS,
  Zrythm, Renoise, Waveform, Tracktion, from `/proc` (tested).
To try at the screen: moving, resizing and snapping the frameless window on KWin and
double-clicking the toolbar; the tray (left click, the menu); a click on a notification; the
save dialog (export) and the folder dialog (reels folder); Show in file manager; deleting a
reel (back from Dolphin's Trash); start at login. Possible snag: a second start's Activate may
only make the taskbar entry flash, not raise the window (KWin's focus-stealing prevention
wants an activation token; then pass `XDG_ACTIVATION_TOKEN` in Activate's platform data).
Checked at the screen (2026-12-18/19): all of the above works. A second start brings the
window to the front (no activation token needed). After logging in again, Tormix started with
`--at-login` from `~/.config/autostart`, as a tray icon only, with no window.
Until step 9 installs a desktop file, KDE shows a generic icon for the window.

Linux step 5 begun (2026-12-18), audio through PipeWire's JACK side (`pipewire-jack`), so
Tormix shares every device with other programs (ALSA directly made a device Tormix played
through its own: no sound from a browser). ALSA through RtAudio when no PipeWire runs.
- **Devices:** PipeWire shows a device as several JACK clients (the UR22mkII: "… Stereo Output"
  for its outputs, "… 0" for its inputs, "… Input 1/2" for split channels). `rt_devices.cpp`
  lists physical JACK ports only, groups their clients by PipeWire device (`pipewire_graph.cpp`:
  node, device and default output from the registry), names the device for PipeWire's device
  description ("Steinberg UR22mkII"), and plays to the client with the most physical playback
  ports, records from the one with the most capture ports.
- **Stream:** Tormix's own (`jack_stream.cpp`), not RtAudio's: RtAudio's stops processing at
  the first change of the graph's block, and PipeWire changes it whenever a program asks for
  another (Tormix opened while Firefox held a large block, then fell silent). Any block up to
  PipeWire's limit; its xruns count as late blocks. The buffer setting is asked for through
  `PIPEWIRE_LATENCY`; PipeWire keeps the block while a JACK client runs (lock-quantum), so a
  JACK program started first at 256 holds Tormix at 256.
- **Latency, live:** the block now plus PipeWire's headroom on each side (4 ms key to sound,
  8 ms input to output at 128 frames).
- **All playing:** the Monitor strip of a system device ends in a meter of everything the
  interface plays, other programs too (`PlayingMeter`: PipeWire's monitor ports of the output).
  Linux only: elsewhere other programs' sound joins Tormix's in the driver.
- **Other programs through Tormix:** while Tormix mixes for an interface it makes an output named
  "Tormix" in PipeWire (a null sink, `computer_sound`) the default; a browser, a player play
  into it and come in on the interface's Play 1/2 (its fader sets their level), in the same
  cycle (no added latency). When Tormix lets go, the default goes back to what it was. Tormix's
  own stream is the JACK client "Tormix audio", so the two don't share a name.
- **The default output for other Tormix programs:** while Tormix's output is the system's
  default, Tormix puts the one it replaced in PipeWire's default metadata
  (`tormix.replaced.audio.sink`, gone when it lets go), so tormix-cli and the tests (the rack
  test found "no audio output" while Tormix ran) open the real default, as Tormix does.
- **One volume per source:** the "Tormix" output's volume in the system (the volume keys, the
  desktop's slider) is the Play 1/2 fader, both ways; the output itself applies none. The
  interface's own volume isn't offered as a control on Linux (it would be a third stage for
  the same sound): Tormix only warns when it isn't at 100 % or is muted.
- Twin devices (two NVidia cards) are numbered "#2" in every list, on every system.
- Settings that named a device as ALSA did ("Steinberg UR22mkII (USB Audio)") are chosen again.

Decided (2026-12-05):
- Targets: **TriOS** (changed 2026-12-18, was Ubuntu 26.04.1 LTS): the user's own Linux
  distribution, based on Arch and tuned for audio and gaming (KDE Plasma on Wayland,
  PipeWire, zen kernel, GCC 16). And **Windows 11** (not 10). APIs that only exist on these
  systems are fine, such as Windows MIDI Services and per-process loopback. Other
  distributions are welcome, not a goal.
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
| Menu-bar mode, dock | `mac_app.mm` | own StatusNotifierItem over D-Bus (SDL's needs GTK + appindicator) | SDL3 tray |
| Start at login | ServiceManagement | `~/.config/autostart/*.desktop` | registry `Run` key |
| Save / folder dialogs | `mac_app.mm` | the portal's FileChooser over D-Bus (SDL's as fallback) | IFileDialog (done) |
| Show in Finder | `showInFinder` | `xdg-open` (or the FileManager1 D-Bus call to select a file) | `explorer /select,` |
| Window bar | native buttons in the toolbar | borderless + SDL hit test, own buttons | done |
| Shortcuts | Cmd | Ctrl (`key_bindings.cpp`) | Ctrl |
| Plug-in windows | NSWindow/NSView | X11 window + VST3 `IRunLoop` (Wayland only via XWayland) | HWND (done) |
| Rack pictures | ScreenCaptureKit | XGetImage / skip at first | PrintWindow (done) |
| `runLoop` (`instrument.cpp`) | CFRunLoop | drive the `IRunLoop` fds/timers | message pump (done) |
| DAW watch (`daw_watch.cpp`) | libproc | `/proc`, Linux DAWs (below) | Toolhelp32 (done) |
| Device list, "device lost", driver volume/mute (`libaudio/src/devices.cpp`, `output.cpp`) | Core Audio | ALSA (+ PipeWire) | WASAPI, `IAudioEndpointVolume` (done) |
| USB vendor requests (Notepad source chooser) | IOKit | libusb | WinUSB, on an interface that has it (below) |
| Audio streams | RtAudio Core Audio | RtAudio ALSA; turn on PipeWire/JACK (switched off in `Dependencies.cmake` today) | RtAudio ASIO + WASAPI (done) |
| MIDI | libremidi Core MIDI | libremidi ALSA seq (virtual ports OK) | libremidi WinMM, multi-client through Windows 11's MIDI service |
| GL context | 3.2 core, `#version 150` | default branch already exists | same |
| Signing / install | Apple Development cert, `~/Applications` | AppImage or .deb, `~/.local` | Inno Setup, per user (done); not signed |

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

## The Quantum HD 8 on Linux: the plan (agreed 2026-12-19)

Universal Control (and its `ucdaemon`, which Tormix talks to on the Mac and Windows) doesn't
exist for Linux, so Tormix needs the Quantum's own USB control protocol. Where: the Ubuntu
26.04 dev machine (the laptop; KVM works, qemu and virt-manager are installed, 61 GB, 32
cores). The result is a USB transport, the same on TriOS and Ubuntu; the rig box takes it
over afterwards.

The method: Universal Control in a **Windows 11 virtual machine** on that machine, with the
Quantum handed to it over USB (virt-manager's USB redirection); Linux's `usbmon` sees every
packet between Universal Control and the Quantum, without a USB analyser. What the packets
mean comes from what Tormix already knows through `ucdaemon` (the same parameters by name:
backends/quantum, PROTOCOL.md), not from nothing.

Rules: reverse-engineering is OK when the user asks for it (as above: memory "Undocumented
protocols OK"); this plan is that ask. Recording is passive. Tormix
sends the Quantum only reads; **ask the user before any write**.

Needed first (not there on 2026-12-19):
1. The Quantum HD 8 plugged into the laptop (`lsusb` showed no PreSonus, vendor 0x194f). Done: it is Fender's 0x1ed8, USB-C, high speed.
   Believed USB-C, which is what lets it be handed to the VM; a Thunderbolt-only device
   couldn't be. The first look confirms it.
2. Capture tools, which need the user's password (the user runs them with `!`):
   `sudo modprobe usbmon && sudo apt install wireshark tshark` (and the user in the
   `wireshark` group, or captures through sudo).
3. A Windows 11 VM with Universal Control, and the Windows install image and licence for it.

Steps:
1. **First look, without Windows:** with the Quantum plugged in, its USB descriptors
   (`lsusb -v -d 1ed8:0210`: interfaces, endpoints, which are audio class and which vendor), what
   ALSA makes of it (`aplay -l`, `arecord -l`, `amidi -l`, `/proc/asound/cards`), whether it
   plays class-compliant (and through PipeWire: `tormix-cli audio devices`), and what the
   kernel log says on plugging in (`journalctl -k`). Read only.
2. **Captures:** Universal Control in the VM, `usbmon` on the bus the Quantum is on (tshark),
   one labelled capture per action: start-up and connect, meters at rest and with sound, then
   one control at a time (a fader, mute, phantom power, a monitor/mix level, a routing
   change, a scene), each moved from a known value to a known value. Keep the captures out
   of git (they may hold personal data, like `captures/` and `*.pcapng` already).
3. **Decoding:** packets matched to the `ucdaemon` parameters; the findings written up like
   SCARLETT_PROTOCOL.md (a QUANTUM_USB_PROTOCOL.md).
4. **A Linux transport** for backends/quantum (libusb, or whatever step 1 shows), reads
   first; writes only after the user says so, one kind at a time, read back each time.

**Step 1, first look (done 2026-12-19, read only):** the Quantum on the laptop's USB 2 port
(bus 1, `usb 1-9`), high speed. It is **Fender's now: vendor 0x1ed8, product 0x0210**
("Fender", "Quantum HD 8"; bcdDevice 3.03 = firmware v3.03), not PreSonus' 0x194f. Seven
interfaces:

| if | class | endpoints | driver | what |
|---|---|---|---|---|
| 0 | audio control (UAC2) | 0x84 interrupt IN, 6 bytes | snd-usb-audio | clocks (internal 7, external 8–10, selector 11), a volume feature unit on 8 channels, an extension unit 0xae01 |
| 1 | audio streaming | 0x83 iso IN | snd-usb-audio | capture: 30 / 22 / 14 channels (altsets 1–3), S32_LE, 44.1–192 kHz |
| 2 | audio streaming | 0x03 iso OUT, 0x85 feedback | snd-usb-audio | playback: 30 / 22 / 14 channels |
| 3, 4 | MIDI (USB MIDI 1.0) | 0x02 / 0x82 bulk | snd-usb-audio | two ports: `hw:2,0,0` **"Quantum HD 8 Control"** (an embedded jack, no socket) and `hw:2,0,1` "Quantum HD 8 MIDI" (the DIN pair) |
| 5 | **vendor (0xff), "Quantum HD 8 Control"** | altset 1: **0x01 bulk OUT, 0x81 bulk IN**, 512 | **none** | the likely control channel |
| 6 | DFU, "Quantum HD 8 DFU" | – | none | firmware updates: never touched |

- **Class compliant on Linux:** ALSA makes card 2 "Q8" with all channels, no driver needed.
  The kernel logs `1:3: usb_set_interface failed (-32)` ten times at plug-in (capture altset
  3, the 14-channel one, refuses) and `clock source 8 is not valid` (no external clock); both
  harmless so far.
- **Two candidates for control**: the vendor bulk pair on interface 5, which no kernel driver
  claims (so a libusb transport can claim it beside snd-usb-audio, the audio untouched), and
  the "Control" MIDI port (SysEx?). The Control port sends nothing at rest (6 s listened,
  input only). The captures show which one Universal Control uses.
- The device node is `root:root 0664`: reading descriptors works as the user, claiming an
  interface will need a udev rule (`1ed8:0210`, group `audio` or uaccess); the .deb can ship it.
- For the captures: usbmon on bus 1, filtered to the Quantum's device address (6 now; it
  changes when replugged). Bus 1 also carries the X-Touch, KeyLab and MIDISPORT.

**Steps 2 and 3, captures and decoding (done 2026-12-19):** the VM "Win11 UC" (qemu:///system,
TPM + Secure Boot; a local account through `start ms-cxh:localonly` at Shift+F10), the Quantum
handed over with `virsh attach-device` (`captures/quantum-usb/quantum-hostdev.xml`), ten captures in
`captures/quantum-usb/` (not in git). Written up in **QUANTUM_USB_PROTOCOL.md**; decoder
`tools/quantum_usb_pcap.py`. In short: the control channel is interface 5's bulk pair (WinUSB on
Windows), messages `GetP`/`SetP` with a status read (`QUSt`: meters and all settings) and settings
in real units; the mixer is a write-only matrix of 1080 gains (`mprm`), and mute, solo, pan and
master faders are worked out by the host. So on Linux Tormix keeps the mix itself and writes it at
connect, as PreSonus' service does. The user's calibrated matrix, as the service sent it at the
reconnect, is in `captures/quantum-usb/mix-matrix-2026-12-19.json`. Still to capture: 48V, auto
gain, polarity, the menu labels of the choice settings.

**Step 4, the Linux transport, reads (started 2026-12-19):** not libusb but usbfs directly
(`/dev/bus/usb`, a few ioctls; nothing to link or package). `backends/quantum`: `usb_protocol`
(the messages, the status block, the USB descriptors; pure, unit-tested in
`tests/test_quantum_usb.cpp` with messages from the captures), `usb_client` (the opening requests,
`exchange`, the status read; refuses any `SetP` unless writes are allowed), `usb_linux` (finds a
Fender or PreSonus device with a vendor interface that has a bulk pair, claims it, selects its
altsetting; snd-usb-audio keeps the rest). Access through `installer/linux/70-tormix.rules`
(uaccess for vendors 1ed8 and 194f), installed with the package.

What comes from the device itself: the control interface and its endpoints, the product and
serial, the **channel names** (UAC2 `iChannelNames`: 30 each way, "Mic / Line 3", "ADAT Out 16",
"Loopback 1 Left"), the **clock sources' names** and their selector values. Per model (product id)
only what the device can't tell: the status block's offsets and the order of the mixes, given as
channel pairs so their names are the device's too (`usb::findLayout`).

`tormix-cli quantum probe [--meters]` reads it all (tested on the HD 8: names, settings and the
eight preamps as Universal Control last left them, meters live, the audio card untouched).
The backend on it (`usb_backend`, the registry's "quantum" on Linux; elsewhere it stays UCNET):
the same parameter ids as the UCNET backend (`device.mainOutVolume`, `input.N.gain`, …), the 36
inputs and 15 mixes named from the device, the settings and preamps from the status, read about 30
times a second (front-panel changes come as ValueChangedEvent), meters as `input.N` (section 1's
order, confirmed by the mic on ADAT 1 at `input.11`; the 32 output meters as `mix.<id>.l/r` and `output.spdif.l/r`, order found in the captures 2026-12-19). Everything read-only: set()
refuses. `tormix-cli list` / `meters` work with it on the HD 8.

Can't be read (QUANTUM_USB_PROTOCOL.md, "What can't be read"): the mixer mode, the input names and
the mix. Tormix keeps them (in `stateDir`) and writes them at connect, which comes with the writes.
Sample rate and clock (done 2026-12-19, read-only): from the ALSA card (QUANTUM_USB_PROTOCOL.md,
"Sample rate and clock"): `device.clockSource`, `device.clock.locked` (the app warns when it's
off), `device.sampleRate` (the last rate seen while audio ran), and `input.N.blocked` for ADAT
In 9–16 above 96 kHz. Checked live: 48 kHz, Internal, locked. PipeWire offers the Quantum only
"Off" and "Pro Audio" (its stereo profiles fail: the device takes 30, 22 or 14 channels, nothing
else); it picked Off, so the HD 8 was missing from Linux's outputs until the user chose Pro Audio.
In the package now (2026-12-19):
- `installer/linux/70-tormix-quantum.conf` (WirePlumber 0.5, `device.profile.priority.rules`): Pro
  Audio preferred for Fender/PreSonus cards whose product name starts with "Quantum". A profile the
  user picked is stored and still wins.
- Stereo pairs like the Scarlett's UCM split: `tormix-cli quantum pairs` writes a PipeWire config
  with a loopback per pair, named from the device's channel names ("Quantum HD 8 Main", "… Output
  3/4", "… ADAT In 1/2", "… Loopback 1"; 15 each way on the HD 8), aimed at the Pro Audio nodes
  (`alsa_output.<udev ID_ID>.pro-output-0`). The device side is passive. It runs in a PipeWire
  process of its own (`pipewire -c`, like filter-chain), so the main daemon needs no restart.
  `tormix-quantum-pairs@.service` (user unit) runs it; the udev rule starts it when a Quantum
  appears (`SYSTEMD_USER_WANTS`) and it stops with the device (`BindsTo`). Reads descriptors only,
  so a running Tormix keeps the control interface. Tried live: 30 nodes, 60 links, the default
  output untouched. Installed on the dev laptop and running from udev: 15 pairs each way.
Rules between settings (done 2026-12-19): a setting the device ignores right now has a read-only
`<id>.blocked` text, the reason or "" (as `input.N.blocked`); the settings page greys it out and
shows why. From the layout's `settingRules`: on the HD 8 `device.mainOutVolumeLink.blocked` while
speaker switching is on (checked live). ADAT 9–16 above 96 kHz: the inputs via `input.N.blocked`;
the ADAT Out 9/10..15/16 choices of the phones and S/PDIF sources (2026-12-20) via
`<id>.blockedChoices`, a read-only text the backend updates like any value (one reason per
choice); the session (`DeviceModel::refreshBlockedChoices`) turns it into the setting's
`enumBlocked`, so the settings page greys them out when the rate goes above 96 kHz and frees
them when it comes back down. Choosing one is refused, with the reason, by the session and by
the backend.
Writes, one kind at a time with the user's go-ahead, each read back on the device, the mix last
(it overwrites the calibrated matrix):
- LED brightness (done 2026-12-19): `device.ledBrightness` is writable; `SetP Appl` section 0
  `Pari` id 15, 0–100, as Universal Control sends it. set() queues it, the I/O thread sends it with
  writes on for that message alone, the device acks, the next status confirms. Tried on the HD 8:
  60 → 20 (confirmed by the status and a separate probe) → 60.
- The other settings in the status (done 2026-12-19): every global and the preamps
  (`usbWritable`, `usbWrite`). set() builds the messages from the model's current values and
  refuses what the device wouldn't take (greyed out, A off in "A - A + B", speakers with switching
  off, auto gain off). Tried on the HD 8, each changed and put back (QUANTUM_USB_PROTOCOL.md,
  "Writes from Tormix"); 48V tried 2026-12-20 (In 1, a jack; In 1/2 linked, both followed);
  auto gain and the link not tried on the device.
- Mixer mode (2026-12-19): `device.mixerMode` (Mixer Bypass / Analog + ADAT / Analog Out, global
  14). Not in the status, but the output meters show it (QUANTUM_USB_PROTOCOL.md, "Global
  settings"): read on every status read, followed once another mode has held for a second;
  where the meters fit two modes the value the model has stays. Nothing is kept between
  connects, nothing written at connect: the user drives the interface from more than one
  computer, so only the device knows its state.
  Turning the mixer on sends the mode alone; Universal Control also sends the whole gain matrix
  then, which waits for the mix writes.
  Switched live by the user in the app (2026-12-20): the HD 8 took each mode and Tormix kept it
  (the meters didn't pull it back). In Analog Out (Universal Control's "Sends") the ADAT Out
  mixes are silent: each mix has a read-only `mix.<id>.blocked` that follows the mode, and the
  mix picker greys those out ("not fed now", the reason on hover) and the aux master strip shows
  the warning mark. Not hidden: their sends are kept and play again in Analog + ADAT. The inputs
  (ADAT In, S/PDIF In) stay in the mixer in every mode.
  Gain or trim per input from status byte +8 (2026-12-20), which follows the cable: a jack (In
  1–6 here) takes the preamp out of the path and works through the trim, an XLR (In 7–8 here)
  through the gain, as Universal Control shows them; the strips follow it (`x.preampactive`, as
  on the network Quantum), and the trim strips keep 48V and PAD. Universal Control has no
  polarity and no scenes for the HD 8. Powered up without a computer it keeps its last mix.
- Input names (2026-12-19): `input.N.name` (all 36), `SetP Appl` section 1 `St32` id 0, cut to 31
  bytes on a character boundary; "" is Universal Control's name ("In  1", "ADAT  3": its spacing,
  in the layout). The HD 8 can't tell them, so the computer holds them, as Universal Control
  does: Tormix's copy is `<stateDir>/quantum-<serial>.json` ("inputNames"; the app's
  `Devices` folder, shared with tormix-cli), made by the first name set; once there is one it is
  written at every connect (the last computer to connect wins, as with Universal Control). Tried
  on the HD 8: ADAT 1 named, written again at the next connect, named back.
- The mix (2026-12-19): `mix.main.input.N.level/pan/mute/solo`, `mix.auxK.input.N.level`,
  `mix.<main|auxK>.level`, as the UCNET backend's ids. Tormix turns them into gains as Universal
  Control does (QUANTUM_USB_PROTOCOL.md "Mixer gains"): a change sends the gains it changed; the
  first change, turning the mixer on, and every connect once Tormix holds the mix send all 1080.
  None while bypassed. The copy is "mix" in the same file as the names (levels in dB); with none,
  the model shows Universal Control's default (the layout's `defaultSends`, checked against all
  1080 gains of capture 04). S/PDIF and USB are fixed pairs (read-only `input.N.link` on).
  ADAT links aren't in the status and stay off. Tried on the HD 8: the copy seeded with Main's
  master at +0.1168 dB (what it held), so the whole matrix written at connect was Universal
  Control's of capture 10, bit for bit; USB 1/2 in Main to −6 dB (USB 2 followed) and back to 0.
- Export and import of a device's settings (the user's idea, 2026-12-19), to carry the mix,
  names and settings between computers. For every device, from its model
  (`libmixer/device_settings.hpp`): each value it takes, by parameter id, in a JSON file (a
  choice by its name, a toggle as true/false, a level normalized). Read-only values are left
  out, and so is the moment's state (`ParamInfo::transient`: the volume knobs, mute, dim, auto
  gain). An import lists what would change and what it leaves out (no such setting, a choice the
  device hasn't got, one it won't take now); nothing is written until the user says so. It
  writes device settings first, then links (a link pans its pair), then the rest.
  `tormix-cli export FILE`, `tormix-cli import FILE [--filter text] [--write]`; in the app,
  Settings > the device: Export settings... / Import settings... (a list of the changes, then
  Write). On the HD 8 (2026-12-19): 758 values (11 device settings, the preamps, 36 names, 663 mix
  values); importing the file back changed nothing.

## The Notepad-8FX on Windows (looked at 2026-12-06; to test again)

**These findings may be wrong**: they were made while the INTEGRA-7's Roland driver was
probably hanging Windows' device handling (next section). A hung device-tree lock alone makes
a driver install fail, and can keep audio endpoints from being made. At 14:02:23, as the
Notepad was plugged in, Windows deleted a capture endpoint
(`SWD\MMDEVAPI\{0.0.1.00000000}.{F5B57834-…}`): possibly the Notepad's own, made and lost.
Test again with the INTEGRA-7 unplugged (or its driver gone) before deciding anything.

What was seen: Windows 11 gives it its own drivers: `usbccgp` for the device, `usbaudio2`
for the audio function (interface 0), and nothing for interface 3 ("Soundcraft DFU", the
firmware updater's, failed install).

- **It played but didn't record.** `usbaudio2` made a "Speakers (Notepad-8FX)" endpoint and
  no capture endpoint. Soundcraft's own package (`Notepad_Firmware-Driver-ControlPanel_
  Installer_V2.0.4_Windows.zip`) replaces the driver with Thesycon's TUSBAUDIO: it installed
  only its control panel (`SoundcraftUSBCpl.exe`, which talks to TUSBAUDIO through its own
  device interface `{22079E26-F787-44f9-AC63-04C59633EDA9}`), not the driver, and left the
  Notepad with no driver at all (failed install; Device Manager's "Uninstall device" and a
  rescan give it back to Windows' own driver). Both may have been the hung Roland driver,
  not the Notepad or Soundcraft's package.
- **The USB source** (vendor request 0x10 to the device, as on the Mac) needs a driver
  Tormix can talk through. `usbVendorOut` on Windows uses WinUSB on any of the device's
  interfaces that has it; today none has, so it says so. Binding WinUSB to the driverless
  DFU interface (Zadig, administrator) would give Tormix the way in, without touching the
  audio. Not done: it installs a driver, the user's call. The chooser is useless anyway
  until the Notepad records.

Both device names now match on both systems ("Speakers (Notepad-8FX)", "OUT (INTEGRA-7)").

## The INTEGRA-7 on Windows: its driver hangs the PC (2026-12-06)

After the Notepad's driver attempt and a reboot, Windows' MIDI service created none of its
ports (no program saw MIDI inputs), Device Manager froze, and re-plugging USB devices crashed
the PC: bug check 0x9F type 4 (`DRIVER_POWER_STATE_FAILURE`, a device operation waited 300 s
for the device-tree lock; minidump `120626-18937-01.dmp`). `!analyze -v` (WinDbg's `cdb`):
`FAILURE_BUCKET_ID 0x9F_4_RDWM1136_IMAGE_UsbHub3.sys`, so **Roland's `RDWM1136.SYS`**, the
INTEGRA-7's driver (`VID_0582&PID_015B`, services `RDID1136`/`RDWM1136`, dated 2021-02-19),
hung while Windows handled a device removal on `UsbHub3.sys`. A hung driver there also
stalls the MIDI service, which checks every MIDI device at start. Likely trigger: this week's
Windows 11 26H2 replaced the USB stack (`usbhub3`, `usbxhci`, `usbmidi2`, 10.0.26100.9974),
and Roland's 2021 driver doesn't cope; Soundcraft's installer restarting a device probably
set it off. It also makes the Notepad findings above doubtful. Not yet confirmed by booting with the INTEGRA-7 unplugged. Roland still sells the
INTEGRA-7 but hasn't updated its driver.

Ways forward, if Roland's driver stays broken:

- **5-pin MIDI and analog audio (no code).** The INTEGRA-7's MIDI through a MIDISPORT, its
  outputs into the Quantum. Roland's driver isn't needed; every program sees a plain port.
- **An unofficial replacement kernel driver: no.** Windows 11 loads only kernel drivers
  signed through Microsoft's attestation (an EV certificate); otherwise test-signing mode,
  which weakens the PC and can't be handed to others. And a kernel driver is what can crash
  the PC.
- **MIDI through WinUSB, driven by Tormix (possible, a few days).** WinUSB is Microsoft's
  signed generic driver: bound to the INTEGRA-7 once (Zadig, administrator), Tormix reads and
  writes its MIDI endpoints itself, in user mode; a failure ends Tormix, not Windows.
  Roland's vendor mode carries MIDI in packets close to class USB MIDI (Linux drives Roland
  devices this way without Roland's driver). Tormix's INTEGRA features (parts, Studio Sets,
  SysEx) keep working; other programs (Cubase) would reach it through a virtual MIDI port
  Tormix publishes (Windows MIDI Services' virtual transport, on in 26H2). No USB audio: that
  needs a real audio driver. First steps: read its USB descriptors, then MIDI only, with any
  write to the device asked first.

## Windows port: stopped here (2026-12-06)

Windows development pauses with this branch (`port/windows`), merged into main on 2026-12-06
after it built and passed its tests on macOS (four clang-only errors fixed). The Mac
notifications ("Paused for Cubase", "Tormix took over again") were checked by hand the same
day. Open on Windows: the rig checks
listed above, the INTEGRA-7, the Notepad (test again without the INTEGRA-7's driver), the rig not saving while Tormix runs (seen
2026-12-06, not investigated: `rig.json` unchanged since 01:46 though an instrument was
added), signing (postponed).

## The Scarlett on Windows (investigated 2026-12-06)

Route: **Focusrite's driver, through its own user-mode channel.** WinUSB/libusb: no. A raw
USB pass-through: no.

- `FocusriteUsb.sys` (driver 4.150.0.432) binds the whole device `USB\VID_1235&PID_8201`
  (service `FocusriteUsb`, class "Focusrite Audio"). Windows' composite driver isn't loaded,
  so no interface gets its own device node and WinUSB/libusb can't claim the vendor
  interface. The only way to free it would be replacing Focusrite's driver, which also
  takes away the audio.
- The driver runs the Scarlett 2 session itself: it sends the init step (class IN,
  bRequest 0, 24 bytes) and keeps a continuous reader on the vendor interface's interrupt
  endpoint, so it gets the ACK notifications. So a second host sending raw requests
  would clash with it even if it could.
- The driver does have a raw control-transfer IOCTL (0x2204B8 IN / 0x2204BC OUT, 8-byte setup
  packet), but only on `\\.\FocusriteDfu`, a device it creates for a DFU interface (class 0xFE),
  with wIndex forced to that interface. It's the firmware updater's path (`ScarlettDfu.exe`),
  and it doesn't exist while the 18i20 runs normally.
- The way in: the software root device `ROOT\FOCUSRITEUSBNEW\0000` (driver
  `FocusriteUsbSwRoot.sys`) has the interface `{ac4d0455-50d7-4498-b3cd-9a41d130b759}\PAL`,
  which any user can open. Focusrite's library `FocusritePal64.dll` (used by Focusrite Notifier
  and MixControl) talks to it: IOCTL 0x222000 gives the API version (0x7000), and 0x222008
  sends `{u64 device handle, u16 category, u16 op, u32 0}` + payload and gets back
  `{u32 status, u32 length}` + data. Category/op are the two halves of a Scarlett 2 command:
  Pal's "fetch peaks" sends category 1, op 1 with `{u16 0, u16 count, u32 1}`, which is
  GET_METER (0x1001) with its payload. The driver adds the packet header and the sequence
  number, waits for the ACK and reads the answer. Category 0x400 with handle 0 is the driver
  itself: op 4 is its state (0x58 bytes: the device handle, 48000 Hz, channel counts, …).
  0x22200C is the notification read (not used yet).
- Checked live, read-only: version 0x7000, the state with the device handle, and GET_METER
  for all 56 meters (status 0, 224 bytes, levels moving). `usb_win.cpp` implements the
  existing `Transport` on this channel (Init 1 stays local, as the driver owns the session),
  so `Client` and the backend work unchanged. `tormix-cli scarlett probe --meters` reads the
  18i20 on this PC through it: firmware 1653 (Init 2), clock locked, monitor and line-out
  settings (GET_DATA), the routing (GET_MUX), all ten mixes (GET_MIX) and moving levels.
- Writes pass through the driver (checked live 2026-12-06, with the user's go-ahead):
  `tormix-cli set device.dim on|off --backend scarlett2` (SET_DATA + DATA_CMD, then the save
  on quitting) was confirmed by the device and read back both ways; so were a mix gain
  (SET_MIX: input 1 in mix J to -40 dB and back) and a route (SET_MUX: USB capture 18 from
  ADAT 8 to ADAT 7 and back). The whole state afterwards matched a list taken before.
- Notifications: 0x22200C (from FocusritePal64.dll) is a read with no input that stays
  pending until the driver has news, then gives 16 bytes `{u32 kind, u32 bits, u64 device
  handle}`. Kind 0x20 is a device's notification word (Pal hands `bits` to the device with
  that handle); kinds 1, 2 and 8 are device-list changes. Not read: the backend doesn't use
  notifications on any system (it reads the whole state every 2 s, which catches front-panel
  changes), so the transport only makes up the ACKs.
- Focusrite Control 2 running alongside doesn't block this route (the driver serves several
  clients); the backend's process rule still warns about it.

## Quantum meters on Windows (measured 2026-12-06)

- PreSonusHardwareAccessService sends the meter datagrams at the Mac's rate (~350/s, all 66
  slots each), but in batches: nothing for ~85 ms (sometimes ~170 ms), then ~30 at once.
  The backend's loop wakes every 10 ms and never stalled. So a meter moves 90–250 ms after a
  note, while the sound itself is prompt; the Quantum's buffer size (512 or 128) makes no
  difference. Universal Control's meters look just as late (seen by eye), so it's PreSonus's
  Windows service, not Tormix.
- The backend published every 33 ms, so every other event fell between batches and showed
  all meters silent. Now it publishes only when datagrams came, or silence after 300 ms
  without any.
- MIDI isn't part of the lag: an identity request to the INTEGRA-7 and its reply take
  ~1.5 ms through WinMM (midisrv).

## The DAW watch on Linux (decided 2026-12-18)

Cubase, Nuendo, Logic, Studio One, Pro Tools, FL Studio, Ableton Live and Reason don't run on
Linux. The ones that do: **Ardour** (and Mixbus), **Bitwig Studio**, **REAPER**, **Qtractor**,
**Rosegarden**, **MusE**, **LMMS**, Zrythm, Renoise, Tracktion Waveform. Program names come
from `/proc/<pid>/comm` (15 characters) or the executable's name: `ardour8` /
`ardour-8.x`, `bitwig-studio` (its Java process: match on the command line), `reaper`,
`qtractor`. They show with their proper names ("Ardour 8", "Bitwig Studio").

What "stepping aside" means changes too. Through PipeWire, a DAW and Tormix share the audio
interface (both are clients of the same graph), so Tormix need not let go of the audio. What
still clashes: the control surfaces (the X-Touch in Mackie mode, the KeyLab's DAW port) and
MIDI devices both drive. So on Linux a running DAW pauses the surfaces and controllers, and
the audio stays unless the user says otherwise (to decide when trying it).

Tried with Ardour 9.11 (Flatpak), 2026-12-19: Tormix saw it ("Paused for Ardour").
- Ardour's **ALSA** backend can't open an interface PipeWire runs; asking, it makes PipeWire
  hand the device over and make it again afterwards, with new ports. Tormix's streams and the
  meter now connect again when ports come (`rt::Relinker`).
- Its **JACK** backend (PipeWire's) works next to Tormix. But it connects itself to the first
  devices it finds (the webcam's microphone, the Jabra): that joins them into one graph, and
  the webcam's clock drove it; the Notepad, following another clock, played choppy. Connect
  Ardour to the interface only (Window > Audio Connections).

## Steps (Linux)

1. **Build on the box:** install the toolchain (GCC 16, CMake, Ninja; ALSA, libusb,
   X11/Wayland, PipeWire/JACK and D-Bus development files are on TriOS already), configure,
   fix compile errors. First the libraries + `tormix-cli` + tests
   (`TORMIX_BUILD_DESKTOP=OFF`), then the desktop app (a stub `shell_linux.cpp` first so it
   links; the GL context asks for 3.0 core, which doesn't exist: 3.2 core, `#version 150`).
   Write the package list into README.
2. **Tests green** on Linux (`ctest`).
3. **App shell:** split `mac_app.hpp` into a platform interface (`platform_shell.hpp`)
   with a Mac and a Linux implementation: tray, start at login, dialogs, show in folder,
   Ctrl shortcuts, own window bar.
4. **MIDI:** port list, rig routing, virtual ports, SysEx on the real devices.
5. **Audio:** RtAudio's JACK back end, served by PipeWire (`pipewire-jack`), ALSA as fallback, the system backend (`backends/system`), device
   lost/driver volume, latency limit, recording and export.
   Checked at the screen on the dev machine (2026-12-19): recording and export work, with
   the computer's own audio.
   **The rig's interfaces (2026-12-20, Ubuntu laptop, PipeWire's JACK):** `tormix-cli audio tone`
   into the Quantum HD 8 Pro (30 outputs, Main: outputs 1/2) and the Scarlett 18i20 USB Pro (20
   outputs, Headphones 2: outputs 9/10), 48 kHz, 128 frames, 2.7 ms, 0 late blocks; the user heard
   both. Recording in the app (2026-12-20): the user's mic on the HD 8's ADAT In 1, 48 kHz mono
   float, 7 and 9 s takes with the voice in them, played back into Play 3/4 (USB 3/4 in the
   HD 8's mixer: Tormix's pair, by design). First it said "No input of Quantum HD 8 Pro matches
   ADAT In 1": PipeWire's Pro Audio names the channels AUX0.., where Core Audio gives the
   device's names. Now the mixer backend's names (the Quantum's, read from its USB descriptors:
   `DeviceInfo::audioInputs`) go to libaudio (`setCardChannelNames`, by udev's card id in
   PipeWire's node names), which gives them to the recorder. The Scarlett's backend can't read
   them (the kernel driver doesn't give them): its In 1-8 are found by place only.
   **Not understood yet:** after the first take, playing it back in the loop left seven empty
   takes (about 1 ms each, at 0:00, within 3 s); the user pressed Record once. Not seen again
   (a second take, played in the loop: one take).
   Recording from the Scarlett 18i20 USB Pro (2026-12-20): In 1, by place (its inputs have no
   names on Linux), 7 s with the voice in it; heard in Headphones 1 once Line 7/8 took Playback
   3/4 (Tormix's pair; the user's routing has 1/2 there, put back). Found on the way: with
   Tormix's audio on the HD 8, the Scarlett's In 1 track recorded the HD 8's In 1 (same label).
   Now a track of another interface's input says so instead (`RecorderAudio::Stream::mixer`,
   `audio::isInterface`: by name, or on Linux by the serial in PipeWire's node names). Nothing
   on screen says Tormix plays on 3/4, and the Scarlett 2nd gen meters destinations, so a pair
   no output takes shows no level.
   Still to come: a device lost while it plays.
   **Ubuntu (2026-12-19):** Ubuntu's `pipewire-jack` puts PipeWire's libjack in
   `/usr/lib/<arch>/pipewire-0.3/jack/`, beside the real JACK's libjack (`libjack-jackd2-0`),
   which is the one that loads; Tormix found no JACK server and fell back to bare ALSA (the
   cards, "default", "PulseAudio", at 0 Hz). Now Tormix's programs carry that folder as their
   RUNPATH (top `CMakeLists.txt`, as `pw-jack` does), so PipeWire's loads when `pipewire-jack`
   is installed, without changing the system. Checked in an ubuntu:26.04 container on the
   Ubuntu dev machine's PipeWire: "Built-in Audio Analog Stereo", 48000 Hz, 2.7 ms. Ubuntu's
   .deb depends on `pipewire-jack`. Arch needs nothing: its pipewire-jack is the
   system's libjack.
4b. **One ALSA client for Tormix's MIDI** (before or with step 4 on the rig box): libremidi
   makes a sequencer client per opened port (6 "Tormix" clients here); programs share about
   64, so a rig of 20 ports takes 20. libremidi's shared context: one client, its ports under it.
   **Done (2026-12-19):** `AlsaClient` in `libmidi/src/ports.cpp`, one client "Tormix" for all
   inputs, outputs and observers, one thread handing each event to its port's handler
   (libremidi's `context`/`manual_poll`/`stop_poll`; its own shared handler needs Boost and
   takes ports from one thread only). Kernel pools of 2000 events each way (a burst through
   Midi Through overran 200 in), sends one at a time. Two fixes to libremidi
   (`patch_libremidi.cmake`): an input on an outside client never opened ("not connected"),
   and the observer left its port behind when it was port 0. Tested through Midi Through
   (`test_midi_ports.cpp`): two inputs on one client, closing one while MIDI flows, the client
   coming back, four threads sending at once. Tormix here: client 128 with its 6 ports.
   Its ports are named for what they connect to ("from X-Touch INT", "to X-Touch INT"), and
   libremidi's observer port ("libremidi-observe", which DAWs listed as a MIDI port) is now
   "port watch", private to Tormix (`patch_libremidi.cmake`).
6. **VST3:** load `.so` plug-ins from `~/.vst3`, `/usr/lib/vst3`, `/usr/local/lib/vst3`;
   X11 plug-in windows (XWayland) and the run loop; rack pictures later. HALion, The Grand
   and Arturia have no Linux versions: try them through yabridge (Wine), and native ones
   (Surge XT).
   **Done on the dev machine (2026-12-19)** with Surge XT, Dexed and Odin 2 (Arch's
   `surge-xt-vst3 dexed-vst3 odin2-synthesizer-vst3`): they load, play, open their windows,
   keep their settings when closed and opened again, and give the rack its pictures.
   - Windows: `plugin_window_linux.cpp`, a plain X11 window (in XWayland) the editor embeds
     into, its events pumped from the main loop. Sizes in pixels.
   - The run loop: plug-ins ask their frame for `Linux::IRunLoop` and hand it their X
     connection and timers; Tormix's main loop runs them every frame (`audio::runLoop(0)`).
   - Each bundle once: `/usr/lib64` is a link to `/usr/lib` on Arch, and the SDK searches both.
   - A window takes other sizes when the editor can (`editorResizable()`); this was missing on
     macOS and Windows too (the Mac and Windows halves still to build there).
   **yabridge, begun (2026-12-19):** Arch's `yabridge yabridgectl` 5.1.1 with Wine Staging
   11.23, the prefix `~/.wine`, `yabridgectl add "~/.wine/drive_c/Program Files/Common
   Files/VST3"` and `sync`: bridges in `~/.vst3/yabridge`, which Tormix finds with the rest.
   Surge XT 1.3.4 for Windows: the probe reads it in 0.5 s, it loads and plays (the VST3 test
   with `TORMIX_TEST_VST3` on the bridge passes), its window opens in Tormix. A bridge has
   the class ID of its Windows plug-in, the same as a native Linux version's: the instrument
   list says "(Windows)" (`plugins::windowsBridge`: `Contents/x86_64-win` points to the
   Windows plug-in) and tells two rows with one ID apart (Dear ImGui reported their IDs as
   one).
   **Windows work (2026-12-19)** with yabridge from its main branch: 5.1.1 doesn't take
   clicks in plug-in windows with Wine 9.22 and newer (Wine 11 here; the fix is unreleased).
   TriOS ships that build as its `yabridge` and `yabridgectl` (`vendor/yabridge` in the TriOS
   repo: 64-bit only, no LTO, as Wine programs don't link with it). For Ubuntu (2026-12-19): `installer/linux/yabridge/build-deb.sh` builds
   master as `yabridge`/`yabridgectl` .debs in an ubuntu:26.04 container (5.1.1+git72.g7529c2d6-1, Ubuntu's Wine 10;
   installed and started in a clean container), `publish-deb.sh` adds them to the APT repo at repo.trisec.no. Surge XT 1.2.3's window in Tormix: draws, resizes,
   knobs and buttons answer wherever the window is. JUCE 8 plug-ins (Surge XT 1.3.4, Dexed
   1.1.1) don't work in Wine at all, Tormix or not: their windows don't redraw (JUCE 8 waits
   on DXGI's WaitForVBlank, a stub in Wine) or show nothing. Not helped by Wine 9.21, DXVK
   (black), `d2d1` or `dcomp` off; Wine's Wayland driver quits at start. For those: a JUCE 7
   build of the plug-in. Next: the user's own (HALion Sonic, The Grand: VSTGUI; Arturia).
   **The scale on a scaled screen, done (2026-12-19):** plug-ins are told the desktop's scale
   for X11 programs (`Xft.dpi` / 96, read from the root window when a window opens: 139 at
   KDE's 145 %) through VST3's content scale, before their size is asked (`pluginWindowScale`,
   `Instrument::openEditor`'s `scale`). Dexed 866x674 opens at 1254x976, sharp; Surge XT and
   Odin 2 the same. Not followed while open (X11 tells no change).
   Pianoteq taken off the plan (2026-12-19): not part of the user's setup.
   **Steinberg Licensing in Wine (2026-12-20, Ubuntu's Wine 10.0, `~/.wine`):** the Activation
   Manager's Setup.exe quits without a window; its parts install by hand
   (`vc_redist.x64.exe /install /quiet`, then `msiexec /i SteinbergActivationManager.msi`). Its
   sign-in opens the Linux browser, which hands back through `net-steinberg-activation-manager://`
   links: Linux needs a handler for them, a desktop file in `~/.local/share/applications`
   (`Exec=env WINEPREFIX=… wine ".../SteinbergActivationManager.exe" --redirect %u`,
   `MimeType=x-scheme-handler/net-steinberg-activation-manager;`, then `xdg-mime default`).
   With it, signing in works, and The Grand 3 activated on the laptop.
   **But The Grand 3 (3.10) doesn't start in Wine 10:** its standalone asks for DirectComposition
   (`DCompositionCreateDevice`), a stub in Wine (`fixme:dcomp`), gets E_NOTIMPL (0x80004001),
   shows "serious graphic driver related issue" and shuts itself down. Reporting Windows 7
   doesn't avoid it. Stock Wine has no DirectComposition yet; the community Cubase-under-Wine
   build (Wine 11.17 Staging + its own fixes, a Flatpak; Steinberg forum, 2026-11-30) carries
   it as an open change. To try next: the plug-in through yabridge (likely the same graphics
   code), then that Wine build, or Steinberg's instruments stay on the Mac for now.
7. **Scarlett** (see above). On Windows: through Focusrite's driver (`usb_win.cpp`, see
   "The Scarlett on Windows"); reads and writes work (settings, mixes, routing).
   **Linux, begun (2026-12-20), on the Ubuntu laptop:** way (b), the kernel driver's ALSA
   controls (Ubuntu's kernel 7.0 has them on for the 18i20 2nd gen: 278 controls, no option
   needed). The backend now works through a `Connection` (`connection.hpp`): Tormix's own USB
   protocol on macOS and Windows (the old code, moved), the driver's controls on Linux
   (`alsa_connection.cpp`, the mapping, tested with simulated controls; `alsa_linux.cpp`,
   alsa-lib). Routing by the driver's names for destinations and sources, mixes on its dB scale
   (-80 .. +12 in 0.5 dB, the same grid), line outs, monitor mute/dim/knob, standalone, sync,
   firmware ("Firmware Version", card control); the serial from sysfs. Its "Level Meter" comes
   in destination order, each source's level already at every destination it feeds: turned
   back into the device's meter order for the backend. The driver saves settings itself.
   Read on the 18i20 (2026-12-20): firmware 1653, serial 02002675; routing, outputs, knob and
   mix gains the same as `amixer` reads. The first write (2026-12-20, the user's go-ahead): dim
   on and off with `tormix-cli set device.dim`, each confirmed and read back by `amixer`.
   Levels with a signal (2026-12-20): the user's mic on In 1 (out over ADAT into the HD 8's
   ADAT 1) moves In 1's meter in the app; the driver's raw levels are on the same 0..4095 scale
   as the USB protocol's (a quiet room: up to 208, -26 dBFS). The app and the CLI read the
   driver's controls at the same time without trouble. The app's rig export read the 18i20's
   settings through them too (490 values). Mix gain written (2026-12-20): Mix J input 1 (no
   output takes a mix) from off to -3 dB and back, confirmed and read back by `amixer` (raw 154,
   then 0). Line output volume (2026-12-20): Line 3/4 (not on the knob) from -14 to -17 dB and
   back, both lines, confirmed and read back (raw 113, 110, 113). Routing (2026-12-20): To
   computer 18 from ADAT 8 to Off and back (raw 18, 0, 18), only that destination written, the
   other outputs' routing the same afterwards. Mute, standalone and the knob switch
   (2026-12-20, the user's go-ahead): standalone on/off/on, monitor mute off/on/off, Line 3/4's
   knob switch off/on/off, each confirmed and read back by `amixer`. The knob switch has a side
   effect on Linux: the driver sets the outputs' own level to the knob's when they go to the
   knob, and keeps it when they come back (Line 3/4 came back at -35 dB, not -14; set back by
   hand). Now the backend notes a pair's own level and mute when Tormix sends it to the knob and
   puts them back when it comes off (every system: the planner copies the knob's level as the
   driver does). Known only for switches made through Tormix while connected.
   Shown since (2026-12-20): Settings > Audio says which playback pair Tormix plays into ("Into:
   Playback 3/4"), and the playback strips of the interface Tormix plays through meter Tormix's
   own output (`Output::takeChannelPeaks`), which the Scarlett 2nd gen can't meter for a pair
   no output takes. Clock source (2026-12-20):
   the driver's USB clock selector ("Clock Source Clock Source", its choices as the device
   names them) is the parameter `device.clockSource`, as the Quantum's, a setting that goes
   into exports; read on the 18i20: ADAT, locked. Over direct USB (macOS, Windows) the system's
   audio driver sets the clock, so it isn't shown there. Not yet written on the device: it
   follows the HD 8 over ADAT, and switching would unlock it.
   **The Scarlett's audio in PipeWire (2026-12-20):** Ubuntu's alsa-ucm-conf (1.2.15) gives the
   18i20 2nd gen the 3rd gen's layout (20 capture channels, S24_3LE; the 2nd gen has 18, S32_LE):
   PipeWire logged the errors, named the card "Scarlett 18i20 USB [ALSA UCM error]" and split it
   into stereo devices joined by loopbacks, through which Tormix got 13.3 ms from key to sound at
   128 samples. `installer/linux/70-tormix-scarlett.conf` (in the package, beside the Quantum's):
   Pro Audio first for every Scarlett, and UCM off for the 18i20 2nd gen (1235:8201). Tried on
   the laptop (in `~/.config/wireplumber/wireplumber.conf.d`, WirePlumber restarted): "Scarlett
   18i20 USB Pro", 18 in, 20 out, 2.7 ms; no UCM errors; the kernel driver's controls (the
   backend) unaffected.
   **X-Touch on Linux (2026-12-20), at the rig:** found once ports were named as on the Mac
   ("X-Touch INT"); added in Settings > Controller, it drives the HD 8's mix: strip colours,
   button lights, motor faders following the mix, the encoders in all their modes, Select,
   Mute, Solo and Rec checked by the user. The KeyLab mkII 88's faders (its DAW port) move the
   same channels, and the X-Touch's faders follow them.
   **Rig export and import (2026-12-20):** the user's rig is set up on the Mac, so the whole
   rig moves in one file (docs/RIG_TRANSFER.md): MIDI setup, its files, the connected ports
   and every audio interface's settings. Ports are matched across systems (same name, similar
   name, same place on the device; the user corrects the rest or leaves them not mapped). On
   Linux, USB MIDI ports are named as macOS names them ("X-Touch INT"). Next: export on the
   Mac (needs this branch's build there) and import here.
8. **Quantum** (see above; investigation first, with the user). The plan, agreed 2026-12-19:
   "The Quantum HD 8 on Linux" above (USB captures of Universal Control in a Windows VM on the
   Ubuntu laptop).
9. **Package:** for TriOS (a PKGBUILD, or part of the distribution) + a `.desktop` file and icon; "installed = latest build"
   like on the Mac.
   **Written (2026-12-19):** `installer/linux/PKGBUILD`, package `tormix-git`, built from the
   last commit of the repository it is in (`git+file://`, its checked-out branch), so
   `makepkg -si` there installs the latest build. Its version is the tag and Tormix's build
   number (`0.7.2.r313.g2821a82` is "0.7.2 (build 313)"). It holds `/usr/bin/tormix` and
   `tormix-cli`, `io.github.triangulatedas.Tormix.desktop` (the app id, so KDE shows the icon
   for the window), the SVG icon in hicolor, the licences. `cmake --install --component tormix`
   leaves out what the dependencies would install. The installed Tormix takes over a login
   entry a build in `build-linux` made. Release build with makepkg's flags; the tests run in
   `check()`. makepkg writes the new version into the PKGBUILD each time (a changed file in git).
   Checked at the screen (2026-12-19): installed with `makepkg -si`, Tormix is in the app menu
   with its icon, the taskbar shows its icon, and the login entry now starts `/usr/bin/tormix`.
   **Ubuntu's .deb (2026-12-19):** CPack, `cmake/PackageDeb.cmake`: `cd <build> && cpack -G
   DEB` gives `packages/tormix_0.7.2-328_amd64.deb` from the same `tormix` component as the
   PKGBUILD. Version: the tag and the build number, read when cpack runs
   (`cmake/PackageDebVersion.cmake`), as ironkey numbers its .debs (version-commits). Depends:
   what dpkg-shlibdeps finds, `pipewire-jack`, and what SDL loads itself (Wayland, X11's
   extensions, libdecor, EGL); Suggests: yabridge. cpack stops unless the build installs into
   /usr (the app knows its installed path). Checked in a clean ubuntu:26.04: `apt install
   ./tormix_*.deb` brings pipewire-jack and no Wine, yabridge only suggested; Tormix loads
   PipeWire's libjack and sees the computer's PipeWire device.
   **On repo.trisec.no (2026-12-19):** `.github/workflows/linux-packages.yml` builds the .deb in
   ubuntu:26.04 (tests as a user: one checks a read-only folder, which root can write) and, on a
   tag vX.Y.Z, attaches it to that Release, beside the Mac app; the repo's updater now watches
   `triangulatedas/tormix` too (infra_config) and adds it. Tags are on main, so this starts with
   the first release after port/linux is merged. Between releases, `installer/linux/publish-deb.sh`
   adds a build over SSH (as yabridge's: one script for both). Published: 0.7.2-329 (e02611a);
   installed from the repo in a clean ubuntu:26.04 with apt.
   **yabridge stays optional (decided 2026-12-19):** not everyone goes the Windows plug-in way
   (Wine). Tormix runs without it: it only lists the bridges `yabridgectl sync` makes in
   `~/.vst3/yabridge`. The PKGBUILD names it in `optdepends`; Ubuntu's .deb names it
   in `Suggests`, not `Recommends`, which apt installs by default and would pull in Wine.

Ubuntu smoke test (2026-12-19), in an ubuntu:26.04 container on the Ubuntu 26.04 dev machine
(GNOME 50 on Wayland): builds with GCC 15.2, all 358 tests pass (ALSA and PipeWire reachable),
and the app's mixer and recorder draw on GNOME (screenshot mode, own window buttons, ~110 fps).
One warning only Ubuntu showed (its GCC turns on `_FORTIFY_SOURCE`: `(void)` doesn't silence
`write()`'s unused result; `(void)!` does). Works on Ubuntu's GNOME (2026-12-20): the tray
(the icon in the top bar, AppIndicator extension; its menu), the save dialog (Export rig: the
rig, 40 MIDI ports, the HD 8's 758 and the 18i20's 490 settings in one file), the open dialog
(Import rig), notifications and plug-in windows (checked by the user).

Where the work happens (2026-12-18): steps 1–3, and what can be tried without the rig in 5
and 6 (the computer's own audio, native plug-ins), on the Linux dev machine (TriOS, no rig).
The rig parts (4, the rig side of 5, 7, 8) on a second TriOS machine connected to the rig.
**Changed (2026-12-20):** the port goes on on the Ubuntu 26.04 laptop, rig parts included: the
Quantum HD 8, the Scarlett 18i20, the X-Touch, the KeyLab mkII 88 and the MIDISPORT 2x2 are
plugged in there.

Then Windows 11, same order (build, shell, MIDI via Windows MIDI Services, ASIO/WASAPI,
HWND plug-in windows, Quantum via Universal Control for Windows, Scarlett via the
Focusrite driver's own channel: direct USB is not possible there).

## Questions settled (2026-12-20)

- Desktop session: KDE Plasma on Wayland (TriOS) and GNOME on Wayland (Ubuntu 26.04) both work;
  plug-in windows run in XWayland beside Tormix's Wayland window (checked on both).
- Audio path: JACK through PipeWire (`pipewire-jack`), with each interface in PipeWire's Pro
  Audio profile (WirePlumber rules in the package for the Quantum and the Scarletts): all
  channels, 2.7 ms at 128 frames, shared with other programs.
- Packages: a PKGBUILD for TriOS and a .deb for Ubuntu (repo.trisec.no); releases from main.
- The rig machine: the Ubuntu laptop took the rig parts (2026-12-20), from the GitHub remote.

## Left on Linux (2026-12-20)

- Merging `port/linux` into main: when the user says so.
- Parked by the user: which module sits on which ESI/MIDISPORT port; Steinberg's plug-ins in
  Wine; the Mac rig's export and import (the user's).
- Seen once, not understood: seven empty audio takes after the first recording (step 5).
- The Quantum: auto gain and the input link not tried on the device; the HD 2 when it comes.
- The Scarlett's inputs other than In 1-8 can't be recorded by name on Linux (the kernel driver
  gives no channel names; its routing could name them).
