#pragma once
// Whole-file reads and crash-safe writes, for every settings and project file.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace tormix::platform {

// Writes `text` to `file` so that a crash, power loss or full disk never leaves a truncated
// file: it writes `file`.tmp, flushes it to the disk, checks every step, then renames it over
// `file`. Creates the parent folders. On failure the old file is untouched and the temporary
// one removed; the error names the file and the reason.
std::expected<void, std::string> writeFileAtomic(const std::filesystem::path& file, std::string_view text);

// Puts `written`, a finished file next to `file`, in its place: flushed to the disk, then
// renamed over it. For files other code writes (a sound, a zip). On failure `file` is untouched
// and `written` removed.
std::expected<void, std::string> replaceFile(const std::filesystem::path& written, const std::filesystem::path& file);

// The whole file, or why it couldn't be read.
std::expected<std::string, std::string> readFile(const std::filesystem::path& file);

// Bytes as text (for writeFileAtomic) and text as bytes (for parsers of binary files).
inline std::string_view asText(std::span<const std::uint8_t> bytes) {
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
inline std::span<const std::uint8_t> asBytes(std::string_view text) {
  return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

// Moves a file that couldn't be read aside (to `file`.bad, replacing an older one), so the
// next save doesn't overwrite what the user may still want to rescue. Returns the new path,
// or empty when it couldn't be moved.
std::filesystem::path keepAside(const std::filesystem::path& file);

}  // namespace tormix::platform
