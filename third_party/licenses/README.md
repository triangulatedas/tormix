# Licenses of what ships inside Tormix

The desktop app embeds these texts and shows them in About Tormix.

- **Dear ImGui, SDL3, libremidi, nlohmann/json, RtAudio, the VST 3 SDK, libFLAC, libvorbis, libogg, LAME:** embedded straight from their fetched sources (see `apps/tormix/CMakeLists.txt`).
- **Roboto Medium (the UI font, Apache 2.0):** `Roboto-Apache-2.0.txt`.
- **zlib:** `zlib.txt`. It's used for PNG files; on macOS it's the system's copy.

doctest is used only by the tests, so it isn't shipped and isn't listed.
