#pragma once
// Where the apps keep their settings (layout.json, rig.json, instruments/).

#include <filesystem>

namespace oqm::platform {

// The same folder SDL_GetPrefPath("OpenQuantumMixer", "oqm") gives the desktop app:
//   macOS:   ~/Library/Application Support/OpenQuantumMixer/oqm
//   Windows: %APPDATA%\OpenQuantumMixer\oqm
//   Linux:   $XDG_DATA_HOME (or ~/.local/share)/OpenQuantumMixer/oqm
// Not created here; savers create it when they write.
[[nodiscard]] std::filesystem::path prefDir();

}  // namespace oqm::platform
