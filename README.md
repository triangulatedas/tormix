<p align="center">
  <img src="design/logo/tormix-icon-1024.png" alt="Tormix logo" width="120">
</p>

<h1 align="center">Tormix</h1>

<p align="center"><b>One app for the whole home studio: mix, route and play your hardware without starting a DAW.</b></p>

<p align="center">macOS · Linux (Ubuntu, Arch) · PreSonus Quantum HD 8 and HD 2, on Linux directly over USB</p>

---

> **A PreSonus Quantum on Linux?** Universal Control only runs on macOS and Windows, so on Linux the
> built-in mixers of the Quantum HD 8 and HD 2 had no app at all. Tormix talks to them directly over USB: gain or
> trim, 48V, pad, pan, stereo links, aux sends, mutes, solos and meters, with every channel in PipeWire.
> No Universal Control, no Wine. (An HD 2 with firmware older than 3.03 must first be updated once with Universal
> Control, on a Mac or Windows PC.) [Install it on Linux](#linux)

You have a keyboard, a few synths and sound modules, an audio interface with a built-in mixer, maybe a fader controller. Each device comes with its own app, its own menus and its own idea of what a "patch" is. To simply *play*, you end up opening a full DAW project just to get MIDI from the keyboard to the right synth with the right sound.

**Tormix puts all of that in one window.** Turn it on, and:

- your audio interface's mixer is right there, with faders, mutes, meters and sends;
- your keyboard plays whichever synths you choose, split or layered, with each one's **real sound names** to pick from;
- a hardware fader controller moves along with everything, motorized faders included.

No DAW, no project files, no hunting through tiny displays.

![The Tormix mixer](docs/images/mixer.png)

## What it does

### A mixer for your audio interface
Control the mixer inside your interface from the screen instead of the vendor's app: input gain, 48V, pad, pan, stereo links, sends, mutes and solos, with live meters. **Scenes** keep the interface's mix together with the channels you want to see, so "Tracking" shows the inputs and "Mixing" the returns; recall one from the screen or the controller. No mixer in your interface? Tormix brings its own **software mixer** for any audio interface the computer sees. More in [docs/INTERFACES.md](docs/INTERFACES.md) and [docs/SCENES.md](docs/SCENES.md).

### Play your hardware without a DAW
Tormix is a MIDI router built for live playing. Every **track** takes a keyboard (or all of them) and sends it to a synth or module:

- **pick sounds by name**: "Full Grand 1" instead of "bank 89, program 0";
- **split and layer**: piano on the left hand, strings on the right, pads underneath;
- **transpose, velocity curves, key ranges**, and filters for what gets through;
- **performances**: save the whole setup as a "song" and recall it with one click, from the controller, or with a foot switch.

### Real sound lists for real gear
Tormix knows the sounds of many instruments out of the box, and for most of them it can **read your own edited sounds straight from the device**:

| Device | Built in | Reads your own sounds |
|---|---|---|
| Roland INTEGRA-7 | all 6,000+ presets; knows which expansions are loaded | Studio Sets |
| Roland D-05 | all 896 patches | user banks (bulk dump) |
| Roland U-110 | | all 64 patches |
| Roland GR-55 | 360 presets | all 297 user patch names |
| Roland TD-25 | 36 kits, pad names | |
| Roland MC-101, SE-02 | clips, patches, knob names | |
| Boss GX-700 | | all 200 patches + its program change map |
| Alesis MidiVerb 4 | 128 presets | all 128 user programs |
| General MIDI, GS, XG | the standard sound sets | |

**Back up your gear**: Tormix saves what a device sends (its sounds, its settings) as dated backups, one folder per device, and sends them back when you want them restored. It can also **update firmware** that comes as a SysEx file (the Behringer X-Touch, for one), with the steps shown and a safe, steady pace.

**Gear Tormix doesn't know?** Add it from a sound list file: a simple CSV (`program,name,bank msb,bank lsb,group`), a Cubase patch name script, a Cakewalk/REAPER `.ins` file or a MIDNAM file (Pro Tools, Digital Performer, Ardour). If Cubase is installed, Tormix also offers the lists that come with it (about 150 synths and modules).

### Software instruments too (VST3)
Your plug-in synths and pianos play from the keyboard just like the hardware, still without a DAW. Add one under **Tools > Instruments** (Tormix finds the VST3 instruments on your computer: HALion Sonic, The Grand, Retrologue, Arturia, …), then pick it as a track's output. Splits, layers, transpose, velocity and performances all work the same. More in [docs/PLUGINS.md](docs/PLUGINS.md).

- **Its sound plays through your interface's mixer**: each instrument goes to a pair of the interface's USB channels, so it gets a fader, sends and meters in the mixer view, like any other strip.
- **Choose its sound**: from its presets, or by name when the plug-in tells Tormix its sound list; or open the plug-in's own window and dial in anything. Tormix remembers each instrument's sound with your setup.
- **Quick to play**: choose the buffer (64 to 512 samples); Tormix shows the delay in milliseconds and how busy the computer is, and warns when it can't keep up.
- **Cubase comes first**: when a DAW starts, Tormix lets go of the audio interface; when it quits, your instruments play again. (On Linux the two share the interface through PipeWire, so only the controllers are handed over.)

### Record like a tape machine
Press Record and play: Tormix records your MIDI tracks and audio tracks to a **reel**, like a multitrack tape, with no project to set up first. Turn on **ARMED** and it keeps the last seconds of what you play, so the idea you had before pressing Record is not lost. Loop recording gives take lanes to choose the best parts from; a tempo map, a click and MIDI clock out are there when you want them. More in [docs/RECORDER.md](docs/RECORDER.md).

**Export** a reel as a MIDI file, a mix or stems (WAV, FLAC, MP3 or OGG, with an optional loudness target), a **master** that plays your hardware synths back and records them in real time, or a **DAWproject** that opens in Cubase. More in [docs/EXPORT.md](docs/EXPORT.md).

### Hands on: control surfaces
Use a Behringer X-Touch (or any Mackie Control unit) as a real control surface: motorized faders, mute/solo/select, scribble strips with names and colors, encoders for pan and sends, and the transport for the recorder. An Arturia KeyLab mkII works in its Cubase mode, with its display and sound slots on the select buttons. Not sure what a button does? Press it in the controller help and Tormix tells you. When a DAW starts, Tormix politely steps aside and hands the controller over. More in [docs/CONTROLLERS.md](docs/CONTROLLERS.md).

### Everything else
- **Focusrite Scarlett 18i20 (2nd gen)**: routing matrix and its internal mixer, with no Focusrite app needed.
- **Behringer FLOW 8**: its mixer over USB MIDI, including gain, 48V, EQ, compressor, sends, bus EQ and limiters, and the effects, with no phone needed.
- **Name your ports once**: "MIDISPORT 1 B" becomes "MidiVerb 4". Tormix can take these names from Cubase's MIDI Port Setup, and write them back.
- **Take the rig along**: one file holds the whole setup, the audio interfaces' settings too; another computer imports it, its ports matched to that computer's ([docs/RIG_TRANSFER.md](docs/RIG_TRANSFER.md)).
- **A command-line tool** (`tormix-cli`) for scripting and testing: watch MIDI, list sounds, set mixer values.

## Supported hardware

| | Tested with |
|---|---|
| Audio interface mixer | Fender/PreSonus **Quantum HD 8** and **HD 2** (on macOS and Windows through Universal Control's background service, so Universal Control must be installed; on Linux directly over USB, the HD 2 with firmware 3.03), Focusrite **Scarlett 18i20 2nd gen**, Behringer **FLOW 8** (over USB MIDI; Tormix can set it but not read it) ([docs/INTERFACES.md](docs/INTERFACES.md)) |
| Audio interface (any) | any interface the computer sees, with Tormix's software mixer |
| Control surface | Behringer **X-Touch** (built-in driver: Mackie Control with its scribble-strip colours), any Mackie Control unit, Arturia **KeyLab mkII** (DAW port, Cubase mode) |
| Controllers | Akai **MPC Studio Mk2** (built-in profile: named controls, button and pad lights, suggested commands); any other controller's buttons, pads and pedals by MIDI learn, named with Tormix's assistant |
| MIDI | anything that shows up as a MIDI port: USB instruments, MIDI interfaces (M-Audio MIDISPORT, iRig MIDI 2, …) |

Other gear may well work; device-specific features need someone to add them.

## Status

Tormix is a personal project, built for one real studio and growing one device at a time. It's **early (0.9)**: it works every day on **macOS** and on **Linux** (TriOS and Ubuntu), where it runs the whole rig, interface mixers included; the **Windows** port compiles and seems to work but isn't finished. Where each system stands: [docs/PORT_PLAN.md](docs/PORT_PLAN.md). Things will change, and saved files may change with them until 1.0.

## Getting it

**Download:** the Linux packages (.deb for Ubuntu 26.04 and newer, and one for Arch, both 64-bit Intel/AMD) are on the [Releases page](https://github.com/triangulatedas/tormix/releases/latest). The Mac app (macOS 13.3 or newer, Apple Silicon) is coming to repo.trisec.no; until then, build it yourself as below. On Ubuntu, the package repository below keeps Tormix up to date ([Linux](#linux)).

**Build it yourself:** you need **CMake 3.28+** and a **C++23** compiler (Xcode's clang on macOS). All libraries are fetched automatically.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
open build/apps/tormix/Tormix.app        # macOS
```

To keep a copy in your Applications folder that updates with every build, add `-DTORMIX_INSTALL_APP_DIR=$HOME/Applications` to the first command.

Try it without any hardware: `tormix --backend mock` shows a pretend mixer.

**Windows 11 (not finished):** the Windows version compiles and seems to work, but the port isn't considered finished. Roland's INTEGRA-7 driver isn't supported on the latest Windows 11 update (26H2) and crashed the computer ([docs/PORT_PLAN.md](docs/PORT_PLAN.md)). You need Visual Studio 2026 (Community is fine) with *Desktop development with C++*, which includes the Windows 11 SDK, CMake and Ninja. In a *Developer PowerShell for VS*:

```powershell
cmake -B build-win -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-win
ctest --test-dir build-win -j 8
build-win\apps\tormix\tormix.exe --backend mock
```

<a id="linux"></a>**Linux (TriOS, Arch and Ubuntu 26.04+):** Tormix runs the whole rig: the Quantum HD 8's and the Scarlett
18i20's mixers, MIDI and the control surfaces, audio through PipeWire, VST3 plug-ins (Windows ones through yabridge),
on KDE Plasma and GNOME ([docs/PORT_PLAN.md](docs/PORT_PLAN.md)).
You need GCC 15+ (or Clang), CMake and Ninja, and the development files SDL3 and Tormix use.
Tormix's audio goes through PipeWire's JACK library (`pipewire-jack`); without it, it falls back to plain ALSA.
The package's udev rule lets the logged-in user reach the Quantum's control interface, and its WirePlumber rules give the
Quantum and the Scarlett all their channels in PipeWire; without the package, install those from `installer/linux`.

TriOS and Arch:

```sh
sudo pacman -S --needed base-devel cmake ninja git alsa-lib libx11 libxext libxrandr libxcursor \
  libxi libxss libxkbcommon wayland wayland-protocols libdecor mesa dbus systemd-libs pipewire pipewire-jack
```

Ubuntu (26.04 and newer):

```sh
sudo apt install build-essential cmake ninja-build git pkg-config libasound2-dev libx11-dev \
  libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev \
  libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libgl-dev libegl-dev \
  libdbus-1-dev libsystemd-dev libpipewire-0.3-dev libjack-jackd2-dev zlib1g-dev pipewire-jack
```

Ubuntu keeps PipeWire's JACK library apart from JACK's own; Tormix looks for it there first, so
nothing else needs changing. Then, on both:

```sh
cmake -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-linux
ctest --test-dir build-linux -j 8
build-linux/apps/tormix/tormix --backend mock
```

To install Tormix on TriOS, which has the `[triangulated]` repo built in: `sudo pacman -S tormix`
(each release; `pacman -Syu` keeps it up to date). On Arch, add the repo and trust its signing key
(the same key as the APT repo, fingerprint `3B2C009B9DBA51E328A01D2285D90224677B7EF2`):

```sh
curl -fsSL -o /tmp/triangulated.asc https://repo.trisec.no/arch/triangulated.asc
sudo pacman-key --add /tmp/triangulated.asc
sudo pacman-key --lsign-key 3B2C009B9DBA51E328A01D2285D90224677B7EF2
printf '\n[triangulated]\nServer = https://repo.trisec.no/arch/$arch\n' | sudo tee -a /etc/pacman.conf
sudo pacman -Syu tormix
```

Or build the package from the last commit yourself (`tormix-git`, in place of `tormix`):
`cd installer/linux && makepkg -si`. Run it again after new commits to update.

On Ubuntu, install it from the package repository at repo.trisec.no, which gets each release's .deb,
so `apt upgrade` keeps Tormix up to date:

```sh
curl -fsSL https://repo.trisec.no/ironkey-archive-keyring.gpg | sudo tee /usr/share/keyrings/ironkey.gpg >/dev/null
echo "deb [signed-by=/usr/share/keyrings/ironkey.gpg] https://repo.trisec.no stable main" \
  | sudo tee /etc/apt/sources.list.d/trisec.list
sudo apt update && sudo apt install tormix
```

Or make the .deb yourself and install it (it brings `pipewire-jack`, and only suggests yabridge):

```sh
cmake -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build-linux
(cd build-linux && cpack -G DEB)            # build-linux/packages/tormix_<version>-<build>_amd64.deb
sudo apt install ./build-linux/packages/tormix_*.deb
```

Windows VST3 plug-ins work through [yabridge](https://github.com/robbert-vdh/yabridge) and Wine,
which are optional: `sudo pacman -S yabridge` on TriOS, `sudo apt install yabridge` on Ubuntu
from the repository at repo.trisec.no ([installer/linux/yabridge](installer/linux/yabridge/README.md)),
then `yabridgectl add` the plug-ins' folder and `yabridgectl sync`.

## The name

**Tor** is Norwegian for Thor: the god of thunder, and a fair description of a loud rehearsal room. Quietly, it also stands for **T**he **O**pen **R**ig **Mix**er.

## Credits

Built with [Dear ImGui](https://github.com/ocornut/imgui), [SDL3](https://github.com/libsdl-org/SDL), [libremidi](https://github.com/celtera/libremidi), [RtAudio](https://github.com/thestk/rtaudio), Steinberg's [VST3 SDK](https://github.com/steinbergmedia/vst3sdk), [nlohmann/json](https://github.com/nlohmann/json), [zlib](https://zlib.net), [FLAC](https://xiph.org/flac/), [Ogg Vorbis](https://xiph.org/vorbis/) and [LAME](https://lame.sourceforge.io); see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Some sound names come from the open-source [GR FloorBoard](https://sourceforge.net/projects/grfloorboard/) editor and from the manufacturers' own sound lists.

Tormix is not affiliated with Fender, PreSonus, Focusrite, Behringer, Mackie, Arturia, Akai, Steinberg, Roland, Boss or Alesis. Their product names are trademarks of their owners; VST is a trademark of Steinberg Media Technologies GmbH.

## License

Tormix is free software under the [GNU General Public License v3.0](LICENSE) or later: you may use, study, share and change it. If you share a changed version, share its source under the same license.
