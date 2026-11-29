# Rename: Open Quantum Mixer → Tormix

**Done 2026-11-29** (steps 1–3, including the code prefix: `oqm` → `tormix` everywhere). Step 4, the repository folder, is the user's.

Decided 2026-11-29. **Tormix** (quietly: *The Open Rig Mixer*; *Tor* is Norwegian for Thor). The app is no longer only a Quantum mixer, and "Quantum" is Fender/PreSonus's brand. Availability: no audio or music product of that name; the only `tormix` on GitHub is a 5-day bash project from 2019, archived.

Spelling: **Tormix** in anything people read (window title, docs, MIDI client name); **tormix** in file names, commands and identifiers.

The **Quantum backend keeps its name**: it talks to the Quantum, that is the device's name. Same for `PROTOCOL.md`.

## Step 1: what people see (small, one commit)

| Where | Now | After |
|---|---|---|
| Window title | Open Quantum Mixer - *device* | Tormix - *device* |
| Desktop program | `oqm-desktop` | `tormix` |
| Command-line program | `oqm-cli` | `tormix-cli` |
| CMake project | `open_quantum_mixer` | `tormix` |
| CoreMIDI client name (shown in Audio MIDI Setup, MIDI monitors) | Open Quantum Mixer | Tormix |
| Client name the Quantum's control service sees (UCNet `clientName`, `clientDescription`, `clientIdentifier`) | Open Quantum Mixer / open-quantum-mixer | Tormix / tormix |
| Docs, notices, tool help texts | Open Quantum Mixer | Tormix |

The UCNet client identifier changing means the Quantum's service sees a "new" client once. Harmless; to confirm on the real Quantum (read-only connect).

## Step 2: settings folder, moved for you

| | Now | After |
|---|---|---|
| macOS | `~/Library/Application Support/OpenQuantumMixer/oqm/` | `~/Library/Application Support/Tormix/` |
| Windows | `%APPDATA%\OpenQuantumMixer\oqm\` | `%APPDATA%\Tormix\` |
| Linux | `~/.local/share/OpenQuantumMixer/oqm/` | `~/.local/share/Tormix/` |

On the first start, when `Tormix/` doesn't exist yet and the old folder does, the app **copies** `layout.json`, `rig.json`, `midi_view.txt` and `imgui.ini` across and says so in the status bar. The old folder stays as a backup (delete it by hand later). Both the desktop app and the CLI use the same folder (`oqm::platform` paths), so they move together. Tested with a copy before it touches the real folder.

## Step 3 (optional): the code's own prefix

Inside the code everything is prefixed `oqm`: namespaces (`oqm::midi`), include paths (`oqm/midi/rig.hpp`), library targets (`oqm_midi`), tool scripts (`tools/oqm_profile.py`). About 480 places, all mechanical.

- **Keep `oqm`**: nobody sees it; zero risk. The prefix is then just a historic name.
- **Rename to `tormix`**: consistent; one large mechanical commit (scripted search-and-replace, folder moves, full rebuild and tests). Best done now, before the code grows further.

## Step 4 (you): the repository folder

`~/source/quantum-mixer` → `~/source/tormix` is a folder rename on your side (and a GitHub repo name, when there is one). Note for Claude Code: its memory for this project is stored by folder path, so after the move I copy the memory notes to the new project's memory folder, or they won't be found.

## The logo (chosen 2026-11-29)

**Solid T fader** (board B on https://claude.ai/artifact/Ls9QKRJss58MvZrer9e6fF): a solid blue T (`brand-electric`) whose stem is a fader with its slot lit orange (`brand-spark`), on the dark `brand-ground` tile. Wordmark: **tor** + **mix** in orange, Space Grotesk 600.

- Masters: `design/logo/tormix-icon.svg`, `tormix-mark.svg` (no tile), `tormix-wordmark.svg`; also in the Tormix design system (Logos).
- In the app the same shapes are code, `apps/tormix/logo.cpp`: the window/Dock icon at startup and the header of the Shortcuts window.
- macOS icon: `tormix --write-icons Tormix.iconset && iconutil -c icns Tormix.iconset` gives `design/logo/Tormix.icns` (checked in; the build puts it in Tormix.app). Windows: `tormix --write-ico design/logo/Tormix.ico`; the Windows build puts it in the .exe (`apps/tormix/tormix.rc.in`).
