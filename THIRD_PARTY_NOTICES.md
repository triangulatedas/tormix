# Third-party notices

Tormix is built with these components:

| Component | Use | License |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) | desktop UI | MIT |
| [SDL3](https://github.com/libsdl-org/SDL) | window, input, OpenGL context | zlib |
| [libremidi](https://github.com/celtera/libremidi) | MIDI input and output | BSD-2-Clause (parts from RtMidi: MIT) |
| [RtAudio](https://github.com/thestk/rtaudio) | audio out for software instruments | MIT |
| [ASIO SDK](https://www.steinberg.net/developers/) by Steinberg Media Technologies GmbH (the files that come with RtAudio; Windows only) | audio through ASIO drivers | GPLv3 (Steinberg's dual license: proprietary or GPLv3; Tormix uses it under GPLv3) |
| [VST 3 SDK](https://github.com/steinbergmedia/vst3sdk) by Steinberg Media Technologies GmbH (base, pluginterfaces, public.sdk hosting parts) | hosting VST 3 instruments | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) | JSON | MIT |
| [zlib](https://zlib.net) | UCNET compression, PNG screenshots | zlib |
| [libFLAC](https://github.com/xiph/flac) | exporting FLAC | BSD-3-Clause |
| [libvorbis](https://github.com/xiph/vorbis) and [libogg](https://github.com/xiph/ogg) | exporting OGG Vorbis | BSD-3-Clause |
| [LAME](https://lame.sourceforge.io) (libmp3lame) | exporting MP3 | LGPL 2 (compatible with Tormix's GPL-3) |
| [doctest](https://github.com/doctest/doctest) | unit tests (not shipped) | MIT |
| **Roboto Medium** font by Christian Robertson (shipped with Dear ImGui), embedded in `tormix` | UI text | Apache License 2.0, https://www.apache.org/licenses/LICENSE-2.0 |

The app shows each shipped component's full license text under **? > About Tormix**. The texts come from the fetched sources and `third_party/licenses/`.

VST is a registered trademark of Steinberg Media Technologies GmbH. ASIO is a trademark of Steinberg Media Technologies GmbH.
