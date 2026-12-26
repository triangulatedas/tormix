# Windows and Linux

Tormix started on macOS. This page is the state of the Windows 11 and Linux versions: what was
decided, how each part that was Mac-only is done there, what has been checked, and what is left.
How it got here is in git history.

## Decided

- **Targets:** macOS, **Windows 11** (not 10), and Linux: **TriOS** (the user's own Arch-based
  distribution: KDE Plasma on Wayland, PipeWire, GCC 16) and **Ubuntu 26.04+** (GNOME on
  Wayland). Other distributions are welcome, not a goal. APIs that exist only on these systems
  are fine.
- **The user's own rig comes first:** Quantum HD 8, Scarlett 18i20 2nd gen, X-Touch, KeyLab mkII
  88, MPC Studio, the MIDISPORTs and the MIDI modules, VST3 instruments.
- **Shortcuts:** Cmd is Ctrl, Opt is Alt. Key bindings keep their stored names ("Cmd+S"), so the
  files are the same everywhere; a binding with the Mac's own Ctrl key doesn't fire off the Mac.
  Full screen is F11 (Cmd+Ctrl+F on the Mac).
- **MIDI on Windows: WinMM.** Windows 11's MIDI service makes it multi-client, and Cubase's
  "Windows MIDI" ports have the same names. Windows MIDI Services' own API would need the App SDK
  runtime on every PC; worth it only for virtual ports or better names, which Tormix doesn't need.
- **Audio on Linux: PipeWire's JACK side** (`pipewire-jack`), each interface in PipeWire's Pro
  Audio profile; ALSA through RtAudio when no PipeWire runs.
- **Packages:** an installer for Windows (Inno Setup, per user, not signed yet), a PKGBUILD for
  TriOS, a .deb for Ubuntu (repo.trisec.no). Releases come from main.
- **Where the work happens:** Windows on the user's Windows 11 PC (paused since 2026-12-06,
  merged into main); Linux on the Ubuntu 26.04 laptop, with the rig plugged in.

## Status

| Part | macOS | Windows 11 | Linux |
|---|---|---|---|
| Build, tests | yes | MSVC 14.52 / VS 2026, all pass | GCC 15/16, all pass; also under ASan and UBSan |
| Shell (tray, dialogs, login, notifications, window bar) | `mac_app.mm` | `shell_win.cpp`, done | `shell_linux.cpp` and friends, done (KDE and GNOME) |
| MIDI | Core MIDI | WinMM, done; rig not tried | ALSA sequencer, done; X-Touch and KeyLab tried |
| Audio | Core Audio | ASIO + WASAPI, done | PipeWire's JACK side, done |
| VST3 | yes | done | done (native and yabridge) |
| Quantum HD 8 | `ucdaemon` | PreSonus' Windows service, reads | its own USB protocol, reads and writes |
| Scarlett 18i20 2nd gen | USB | Focusrite's driver, reads and writes | the kernel driver's ALSA controls, reads and writes |
| DAW watch | libproc | Toolhelp32 | `/proc` |
| Package | app bundle | installer | PKGBUILD, .deb |

## The shell (`platform_shell.hpp`)

### Windows (`shell_win.cpp`)
- **Window bar:** a borderless window (SDL keeps the caption styles, so snapping and Win+arrows
  work), Tormix's own minimise, maximise and close buttons at the right of the toolbar
  (`App::drawWindowButtons`), and a hit test for dragging the toolbar's empty parts and resizing
  from the edges (`main.cpp`). The snap layouts flyout on maximise: SDL's hit test can't answer
  `HTMAXBUTTON`, so a subclass of SDL's window answers it first (`systemMaximizeButton`) and
  tells the app how to draw the button.
- Start at login (the Run key, with `--at-login`), the save and folder dialogs (IFileDialog,
  modal), Explorer for "Show in", the system's words in texts.
- **Notifications:** toasts, under an app id Tormix registers for the user
  (`HKCU\Software\Classes\AppUserModelId\Tormix`, its name and icon; C++/WinRT).
- **Installer:** `cmake --build build-win --target installer` stages the app, the C++ runtime
  and the licences (`cmake --install --component tormix`); Inno Setup 6 makes
  `Tormix-<version>-Setup.exe` (`installer/tormix.iss`). Per user, no administrator prompt
  (`%LOCALAPPDATA%\Programs\Tormix`); a Start menu entry with the notifications' app id; the
  uninstaller removes the login entry and the app id, and leaves the settings. Not signed:
  postponed until people download it (Trusted Signing, a CA certificate, or SignPath).

### Linux
All of it over the session's D-Bus through sd-bus (libsystemd), on a thread of its own
(`bus_service_linux.cpp`); what the bus hears for the app runs on the main thread. No GTK, no
appindicator.
- **One Tormix at a time** (`shell_linux.cpp`): the bus name `io.github.triangulatedas.Tormix`
  (`kAppId`, also the Wayland app id and the desktop file's name). A second start calls the
  first one's `org.freedesktop.Application.Activate`, passing on its `XDG_ACTIVATION_TOKEN`, and
  exits.
- **Tray** (`tray_linux.cpp`): SDL's needs GTK3 and libayatana-appindicator, so Tormix is its own
  StatusNotifierItem with a `com.canonical.dbusmenu` menu (Open Tormix, Quit Tormix), on a bus
  connection of its own (closing it takes the icon away; registered again when the tray host
  restarts). On GNOME it shows through the AppIndicator extension.
- **Bringing the window forward** (`activation_linux.cpp`): GNOME on Wayland gives focus only with
  an xdg-activation token for the click that asked. Tormix takes it from the tray
  (`ProvideXdgActivationToken`), a notification (`ActivationToken`) and a second start
  (`Activate`'s `activation-token`), and activates the window with it; that also brings a
  minimized window back, which Wayland has no other request for.
- **Where the window comes back:** Wayland lets no program place its window. On KDE a KWin script
  puts it where it was and reports where it moves (`window_place_linux.cpp`, in
  `$XDG_RUNTIME_DIR`). Elsewhere (GNOME centers a window that is shown again), closing to the
  tray minimizes the window instead of hiding it, so it keeps its place and size.
- **Notifications:** `org.freedesktop.Notifications`; the same tag replaces the last one; a click
  opens the window.
- **Dialogs** (`portal_dialog_linux.cpp`): the portal's FileChooser called directly, with the
  suggested name, folder, filter and the window as parent; SDL's where there is no portal.
- **File manager:** `FileManager1.ShowItems` (selects the file) / `ShowFolders`; `xdg-open`
  without it. **Trash:** the freedesktop Trash in libplatform (`freedesktop.cpp`).
- **Start at login:** `~/.config/autostart`, with `--at-login` (starts as the tray icon only).
  The installed Tormix takes over an entry a build in the source folder made.
- **Window bar:** borderless, Tormix's own buttons, double-click on the toolbar.

Checked on KDE (TriOS): all of the above. On GNOME 50 (Ubuntu): the tray and its menu,
minimize and "Open Tormix", closing to the tray, notifications, the save and open dialogs. Not
yet on GNOME: a second start and a notification's click bringing the window forward (their
tokens).

## MIDI

- **Windows:** WinMM through libremidi; Windows 11's MIDI service (midisrv) sits behind it, so
  ports are multi-client. WinMM numbers a device's ports ("MIDIIN2 (X-Touch)"), so USB MIDI ports
  take their names from the pins of Windows' USB MIDI driver, as the Mac shows them ("X-Touch
  INT", "KeyLab mkII 88 DAW"; `winmm_names.cpp`), and rigs, controllers and surfaces match across
  systems; Cubase still matches by WinMM's name (`PortInfo::systemName`, which Cubase keys its
  ports by there). SysEx input works once libremidi's ignore_sysex/timing/sensing defaults are
  off (16 buffers of 8 KB). Every port counts as hardware except the GS synth.
- **Linux:** the ALSA sequencer through libremidi, as **one client "Tormix"** for every input,
  output and the port watch (`AlsaClient` in `libmidi/src/ports.cpp`, one thread handing each
  event to its port): programs share about 64 sequencer clients, so a client per port would run
  out. Kernel pools of 2000 events each way. ALSA lists a program's own ports, so Tormix's are
  never listed or opened (each opened one would make another). Ports are named as macOS names
  them (the kernel's "X-Touch X-TOUCH_INT" becomes "X-Touch INT"); Tormix's own are named for
  what they connect to ("from X-Touch INT"). libremidi is patched (`patch_libremidi.cmake`): a
  failed client is reported, an input on an outside client opens, the observer's port is private
  and goes away when it was port 0.
- **Rig transfer** (docs/RIG_TRANSFER.md) carries the MIDI setup between systems, ports matched by
  name, similar name or place on the device.

## Audio

### Windows
- **ASIO next to WASAPI** (RtAudio, `rt_devices.cpp`). ASIO devices list first, so an interface
  opens as one device with all its channels ("Quantum HD ASIO", 30/30; "Focusrite USB ASIO",
  18/20). A setting without "ASIO" in the name finds the driver; when a driver won't open (another
  program holds it) the next match opens. ASIO has no default device: the system output stays
  WASAPI's.
- A process holds one ASIO driver at a time, and asking means loading every installed one (0.4 s
  with PreSonus' dozen), so ASIO devices are looked at at most every 30 s and not while Tormix
  plays through one. Drivers that only wrap the system's devices (Generic Low Latency, Steinberg
  built-in, ASIO4ALL, FlexASIO, Realtek) are never loaded: the Generic one opened a Windows
  Installer window each time.
- RtAudio is patched (`patch_rtaudio.cmake`): the driver's current rate is reported (Tormix
  doesn't switch it), a reset request counts as the device lost, each side's latency is given.
- Driver volume and mute through the WASAPI endpoint of that name (`IAudioEndpointVolume`); ASIO
  devices have none. A device switched off is told by its endpoints (`systemDevicePresent`,
  IMMDeviceEnumerator).
- Checked: test tones through both interfaces at 128 frames, 2.9 ms (Quantum) and 8.2 ms
  (Scarlett), no late blocks; every endpoint's level read within its range. Not checked: a device
  pulled while it plays (WASAPI or ASIO); Cubase taking the driver while Tormix holds it; setting a
  level from Tormix.

### Linux
- **Devices** (`rt_devices.cpp`, `pipewire_graph.cpp`): PipeWire shows a device as several JACK
  clients; Tormix lists physical ports only, groups their clients by PipeWire device, names it
  for the device's description, plays to the client with the most playback ports and records
  from the one with the most capture ports. Twin devices are numbered "#2" in every list.
  Settings that named a device as ALSA did are chosen again (`audio::matchDevice`).
- **The stream** is Tormix's own (`jack_stream.cpp`), not RtAudio's, which stops at the first
  change of the graph's block. Any block up to PipeWire's limit; xruns count as late blocks. The
  buffer setting is asked for through `PIPEWIRE_LATENCY` (set only around opening a client:
  `openJackClient`). The latency shown is the block plus PipeWire's headroom on each side (4 ms
  key to sound at 128 frames).
- **Other programs through Tormix** (`computer_sound.cpp`): while Tormix mixes for an interface it
  makes an output named "Tormix" (a null sink) the default; browsers and players play into it and
  come in on the interface's Play 1/2, whose fader is that output's volume both ways. When Tormix
  lets go the default goes back. The output it replaced is kept in PipeWire's default metadata
  (`tormix.replaced.audio.sink`) so tormix-cli and the tests open the real default. The Monitor
  strip's last meter is everything the interface plays (PipeWire's monitor ports). The
  interface's own volume isn't offered (a third stage for the same sound): Tormix warns when it
  isn't at 100 % or is muted.
- **Ubuntu:** `pipewire-jack` puts PipeWire's libjack in `/usr/lib/<arch>/pipewire-0.3/jack/`,
  beside JACK's own, which is the one that loads. Tormix's programs carry that folder as their
  RUNPATH (as `pw-jack` does), so PipeWire's loads without changing the system. Arch needs
  nothing.
- **The rig's interfaces in PipeWire:** the package's WirePlumber rules put the Quantums and
  Scarletts in the Pro Audio profile (`70-tormix-quantum.conf`, `70-tormix-scarlett.conf`); PipeWire
  offered the Quantum only "Off" and Pro Audio and chose Off, and Ubuntu's UCM gives the 18i20 2nd
  gen the 3rd gen's layout (wrong channels and format), so UCM is off for it. Both play and
  record at 2.7 ms with 128 frames. For the Quantum, `tormix-quantum-pairs@.service` (started by
  udev, stopped with the device) makes a stereo node per channel pair, named from the device's
  channel names.
  The HD 2 has its 24 channels at 44.1 and 48 kHz only, so the rules keep it at those rates and
  PipeWire converts the others (2026-12-23): a program at 96 kHz made it silent until
  its profile was set again.
- **Channel names:** PipeWire's Pro Audio names channels AUX0..; the Quantum's backend reads the
  real ones from its USB descriptors and gives them to libaudio (`setCardChannelNames`), so the
  recorder finds "ADAT In 1". The Scarlett's kernel driver gives none: its In 1-8 are found by
  place.
- Checked at the rig: test tones and recording through both interfaces, recording and export with
  the computer's own audio, a track of another interface's input says so instead of recording the
  wrong one.

## VST3

- **Windows:** the scan runs each plug-in in its own process (killed after the time limit; a crash
  told by its exit code). Editors in a plain top-level window (`plugin_window_win.cpp`) that SDL's
  event pump serves; sizes in pixels, the window's DPI as content scale (followed on
  WM_DPICHANGED). Rack pictures with PrintWindow. Presets in `Documents\VST3 Presets` and
  `ProgramData\VST3 Presets`. Checked with ML Drums, Groove Agent 5 and HALion 7
  (`tormix --capture-plugin`). Not checked: two monitors; playing them with the rig.
- **Linux:** `.so` plug-ins from `~/.vst3`, `/usr/lib/vst3`, `/usr/local/lib/vst3` (each bundle
  once: `/usr/lib64` links to `/usr/lib` on Arch). Editors in an X11 window (XWayland) the editor
  embeds into (`plugin_window_linux.cpp`), pumped from the main loop; plug-ins' `IRunLoop` fds and
  timers run every frame (`audio::runLoop`). The desktop's scale for X11 programs (`Xft.dpi` / 96)
  is the content scale. Rack pictures with XGetImage. Checked with Surge XT, Dexed and Odin 2.
- **Windows plug-ins on Linux through yabridge** (optional: the PKGBUILD's optdepends, the .deb's
  Suggests, so apt doesn't pull in Wine). Bridges in `~/.vst3/yabridge` list with the rest,
  marked "(Windows)" (`plugins::windowsBridge`). yabridge 5.1.1 takes no clicks with Wine 9.22+;
  TriOS ships its main branch, and `installer/linux/yabridge/build-deb.sh` builds it for Ubuntu
  (on repo.trisec.no). Surge XT 1.2.3 works in its window. JUCE 8 plug-ins don't draw in Wine at
  all (DXGI's WaitForVBlank is a stub). Steinberg's licensing installs and signs in under Wine 10
  by hand (the Activation Manager's MSI, and a `net-steinberg-activation-manager://` handler in
  `~/.local/share/applications`), but The Grand 3 quits at start: it needs DirectComposition,
  which stock Wine lacks.

## The Quantum HD 8

- **macOS and Windows:** through Universal Control's service, as before (PROTOCOL.md). On Windows
  that is the "PreSonus Hardware Access Service", found by its announcements. Its meter datagrams
  come in batches (nothing for 85-170 ms, then about 30), so meters lag the sound by 90-250 ms, as
  Universal Control's own do; the backend publishes only when datagrams came, or silence after
  300 ms without.
- **Linux:** Universal Control doesn't exist there, so Tormix speaks the Quantum's own USB control
  protocol, worked out from captures of Universal Control in a Windows VM
  (QUANTUM_USB_PROTOCOL.md; the captures, not in git, in `captures/quantum-usb/`; decoder
  `tools/quantum_usb_pcap.py`). Interface 5's bulk pair through usbfs (`/dev/bus/usb`, a few
  ioctls), claimed beside snd-usb-audio; access through the package's udev rule
  (`70-tormix.rules`, uaccess for vendors 1ed8 and 194f).
  - `backends/quantum`: `usb_protocol` (messages, status block, descriptors; pure and tested),
    `usb_client` (exchanges; a write only with writes on for that message), `usb_linux` (finding
    and claiming the device, its ALSA card), `usb_backend` (the registry's "quantum" on Linux).
  - From the device: its control interface, product and serial, the channel names, the clock
    sources, the settings and preamps (the status, read about 30 times a second), meters; the
    clock and rate from its ALSA card. Per model only what it can't tell (`usb::findLayout`).
  - It can't tell the input names or the mix, so Tormix keeps them
    (`<stateDir>/quantum-<serial>.json`) and writes them at every connect once it holds them, as
    Universal Control does. The mixer mode is read from the output meters. The mode last chosen in
    Tormix is kept too: an interface that comes up with its mixer off (seen after boots) is turned
    on again at connect, unless it was turned off in Tormix.
  - Writes tried on the HD 8, each read back: LED brightness, every global setting and the
    preamps (48V included), the mixer mode, input names, the mix (a change sends the gains it
    changed; a connect sends all 1080). Not tried on the device: auto gain, the input link.
  - Rules between settings (greyed out with the reason): speaker switching and the main encoder,
    ADAT 9-16 above 96 kHz, ADAT mixes in Analog Out mode.
  - `tormix-cli quantum probe [--meters]`, `list`, `meters`, `set`, export and import work on it.

## The Scarlett 18i20 2nd gen

- **macOS:** its vendor USB interface, directly (SCARLETT_PROTOCOL.md).
- **Windows:** Focusrite's driver owns the whole device, so Tormix goes through the driver's own
  user-mode channel (`usb_win.cpp`; SCARLETT_PROTOCOL.md, "Windows"). Reads and writes tried
  (dim, a mix gain, a route); Focusrite Control 2 running alongside doesn't block it.
- **Linux:** the kernel driver's ALSA controls (on for the 18i20 2nd gen in Ubuntu's kernel 7.0:
  278 controls). The backend works through a `Connection`: Tormix's USB protocol on macOS and
  Windows, the controls on Linux (`alsa_connection.cpp`, tested with simulated controls; the
  card's controls through libmixer's `alsa_card.hpp`). Routing by the driver's names, mixes on its
  dB scale, line outs, monitor mute, dim and knob, standalone, clock source, firmware; serial
  from sysfs. The driver's meters come in destination order and are put back into the device's.
  The driver saves settings itself. Tried on the 18i20, each read back with `amixer`: dim, a mix
  gain, a line output's volume, a route, mute, standalone, the knob switch. The knob switch sets a
  pair's own level to the knob's on the way, so Tormix notes the pair's level and mute and puts
  them back when it comes off the knob.

## The DAW watch

- **Windows:** Toolhelp32 ("Cubase14.exe" shows as "Cubase 14").
- **Linux:** Ardour (and Mixbus), Bitwig Studio, REAPER, Qtractor, Rosegarden, MusE, LMMS, Zrythm,
  Renoise, Tracktion Waveform, from `/proc` (`comm`, the executable, or Bitwig's Java command
  line). Through PipeWire a DAW and Tormix share the interface, so only the surfaces and
  controllers clash. Tried with Ardour 9: its ALSA backend makes PipeWire hand the device over and
  make it again with new ports, which Tormix's streams follow (`rt::Relinker`); its JACK backend
  works beside Tormix but connects itself to every device it finds (connect it to the interface
  only).

## Packages

- **TriOS / Arch:** `installer/linux/PKGBUILD` (`tormix-git`), built from the last commit of the
  repository it sits in, so `makepkg -si` installs the latest build; the tests run in `check()`.
- **Ubuntu:** CPack (`cmake/PackageDeb.cmake`), `cpack -G DEB` in a build installing into /usr.
  Depends: what dpkg-shlibdeps finds, `pipewire-jack`, and what SDL loads itself; Suggests:
  yabridge. `.github/workflows/linux-packages.yml` builds it in ubuntu:26.04 and attaches it to a
  release tagged on main; repo.trisec.no's updater adds it. Between releases,
  `installer/linux/publish-deb.sh` publishes a build over SSH.
- Both hold `tormix`, `tormix-cli`, the desktop file and icon, the udev and WirePlumber rules,
  the Quantum pairs service, and the licences (`cmake --install --component tormix`).

## Known problems on Windows

- **Roland's INTEGRA-7 driver (`RDWM1136.SYS`, 2021) hangs Windows 11 26H2:** bug check 0x9F
  (`DRIVER_POWER_STATE_FAILURE`) in `UsbHub3.sys` while Windows handled a device removal; the MIDI
  service then made no ports and Device Manager froze. Likely 26H2's new USB stack. Not confirmed
  by booting with the INTEGRA-7 unplugged. Ways around it: its MIDI through a MIDISPORT and its
  audio into the Quantum (no code); or WinUSB bound to it and Tormix driving its MIDI endpoints in
  user mode (a few days; Cubase would reach it through a virtual port). An unsigned kernel driver
  is out.
- **The Notepad-8FX** played but didn't record, and Soundcraft's package left it with no driver.
  Seen while the INTEGRA-7's driver was likely hanging device handling: test again without it.
  Its USB source chooser (a vendor request) needs WinUSB on one of its interfaces (the
  driverless DFU one would do); binding it is the user's call.
- The rig not saving while Tormix ran, seen once (`rig.json` unchanged though an instrument was
  added); not investigated.

## Left

**Windows:** the rig (X-Touch displays, KeyLab, the MIDISPORTs, unplug and replug); renaming a
port in Cubase 14 on Windows once, to check `UserName` is written as on the Mac; the problems
above; signing.

**Linux:**
- The Quantum: auto gain and the input link on the device; the HD 2 when it comes (mapped like
  the HD 8, from the device).
- A device lost while it plays.
- Seen once, not understood: seven empty audio takes after the first recording.
- The Scarlett's inputs other than In 1-8 can't be recorded by name (its routing could name them).
- Parked by the user: which module sits on which ESI/MIDISPORT port; Steinberg's plug-ins in
  Wine; the Mac rig's export and import.
