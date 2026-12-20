#pragma once
// Where the apps keep their settings (layout.json, rig.json, instruments/).

#include <filesystem>
#include <string>

namespace tormix::platform {

// The settings folder, shared by the desktop app and tormix-cli:
//   macOS:   ~/Library/Application Support/Tormix
//   Windows: %APPDATA%\Tormix
//   Linux:   $XDG_DATA_HOME (or ~/.local/share)/Tormix
// Not created here; savers create it when they write.
[[nodiscard]] std::filesystem::path prefDir();

// The folder apps keep their settings in: ~/Library/Application Support, %APPDATA%, or
// $XDG_DATA_HOME (~/.local/share); empty when it can't be told.
[[nodiscard]] std::filesystem::path appDataDir();

// Linux (the XDG base directories): the user's configuration folder, $XDG_CONFIG_HOME or
// ~/.config, and the session's runtime folder, $XDG_RUNTIME_DIR (private to the user, gone at
// logout). A variable that isn't an absolute path counts as unset. Empty elsewhere, and when
// it can't be told.
[[nodiscard]] std::filesystem::path configHome();
[[nodiscard]] std::filesystem::path runtimeDir();
// The user's home folder ($HOME, %USERPROFILE%), or empty when it isn't set.
[[nodiscard]] std::filesystem::path homeDir();

// `path` shown with the home folder as "~" (for status lines and tooltips).
[[nodiscard]] std::string tildePath(const std::filesystem::path& path);

// Where settings lived before the rename to Tormix (".../OpenQuantumMixer/oqm").
[[nodiscard]] std::filesystem::path legacyPrefDir();

// Moves settings across the rename, once: when `to` doesn't exist yet and `from` does,
// copies everything in `from` into `to` (the old folder stays, as a backup). Returns the
// number of files copied (0: nothing to do, or it failed; `error` then says why).
int migratePrefs(const std::filesystem::path& from, const std::filesystem::path& to, std::string* error = nullptr);

}  // namespace tormix::platform
