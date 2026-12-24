#pragma once
// Finding VST3 plug-ins (docs/PLUGINS.md, "Finding plug-ins").
//
// A .vst3 file holds one or more plug-ins (classes). To know what's in it Tormix has to load
// it (few files ship a moduleinfo.json), and loading runs the plug-in's own code, which can
// crash or hang. So every file is probed in a child process (`probeCommand` + the file; the
// child prints what probe() found as JSON), with a time limit. Results are cached by file
// and modification time; only new or changed files are probed again.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio::plugins {

struct Plugin {
  std::string id;          // the class ID: 32 hex digits
  std::string name;        // "The Grand 3"
  std::string vendor;      // "Steinberg Media Technologies"
  std::string version;
  std::string categories;  // "Instrument|Piano" (VST3 sub-categories)
  std::filesystem::path file;
  bool windows = false;  // Linux: the Windows version, through yabridge (Wine); see windowsBridge()
  [[nodiscard]] bool instrument() const;  // an instrument (not an effect)
  bool operator==(const Plugin&) const = default;
};

// One .vst3 file as scanned: its plug-ins, or why it couldn't be read.
struct ScannedFile {
  std::filesystem::path file;
  std::int64_t modified = 0;  // seconds; probed again when it changes
  std::vector<Plugin> plugins;
  std::string error;
  bool operator==(const ScannedFile&) const = default;
};
struct Cache {
  std::vector<ScannedFile> files;
  bool operator==(const Cache&) const = default;
};

std::string toJson(const Cache& cache);
std::expected<Cache, std::string> cacheFromJson(std::string_view text);
// What a probe prints (the plug-ins, or why not) marked off from what the plug-in itself printed
// while it loaded, and that part of all it printed (all of it when nothing is marked).
std::string probeOutput(std::string_view answer);
std::string probeAnswer(std::string_view printed);
// A probe's plug-ins.
std::string toJson(const std::vector<Plugin>& plugins);
std::expected<std::vector<Plugin>, std::string> pluginsFromJson(std::string_view text);

// The picture of its window a plug-in ships (VST3 "snapshots": Contents/Resources/Snapshots/
// <class id>_snapshot[_2.0x].png); the sharpest one, or "" when there is none.
std::filesystem::path snapshot(const std::filesystem::path& file, std::string_view classId);

// A bundle yabridge made for a Windows plug-in (Linux, yabridgectl sync: ~/.vst3/yabridge):
// a Linux stub that runs the Windows plug-in in Wine, which Contents/x86_64-win points to. Its
// class ID is the Windows plug-in's, the same as a native Linux version's where there is one.
bool windowsBridge(const std::filesystem::path& file);

// Every plug-in in the cache, sorted by vendor, then name.
std::vector<Plugin> all(const Cache& cache);

// The scan's cache file (plugins.json in the settings folder), read (empty when missing or
// unreadable) and written (crash-safe).
std::filesystem::path cacheFile();
Cache loadCache(const std::filesystem::path& file = cacheFile());
std::expected<void, std::string> saveCache(const Cache& cache, const std::filesystem::path& file = cacheFile());

// The instrument called `name` (case ignored), else the first whose name contains it.
std::optional<Plugin> findInstrument(const Cache& cache, std::string_view name);

// ---- Needs the VST3 SDK and the system ---------------------------------------------------
// The .vst3 files in the usual folders (macOS: ~/Library/Audio/Plug-Ins/VST3,
// /Library/Audio/Plug-Ins/VST3 and their subfolders).
std::vector<std::filesystem::path> files();
// Loads `file` in THIS process and lists its plug-ins. Only for the child process.
std::expected<std::vector<Plugin>, std::string> probe(const std::filesystem::path& file);
// The files' plug-ins: from `cache` when unchanged, else by running `probeCommand` + file.
// `progress` is told each file before it is probed.
Cache scan(const Cache& cache, const std::vector<std::string>& probeCommand,
           const std::function<void(const std::filesystem::path&)>& progress = {}, int timeoutSeconds = 60);
// This program's own file (for probeCommand).
std::filesystem::path currentExecutable();

}  // namespace tormix::audio::plugins
