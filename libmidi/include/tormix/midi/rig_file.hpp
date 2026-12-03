#pragma once
// rig.json: the MIDI rig on disk. Written whole on every save (atomic replace), read
// tolerantly: missing fields take their defaults, out-of-range numbers are clamped.

#include <expected>
#include <optional>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "tormix/midi/rig.hpp"

namespace tormix::midi {

inline constexpr int kRigFileVersion = 1;

std::string rigToJson(const Rig& rig);
std::expected<Rig, std::string> rigFromJson(std::string_view text);

std::expected<void, std::string> saveRig(const Rig& rig, const std::filesystem::path& file);
std::expected<Rig, std::string> loadRig(const std::filesystem::path& file);

// What a reel was recorded with (docs/SCENES_PLAN.md: links), in the reel's folder as
// recorded.json, written when recording starts: the performance loaded (by name) and the
// mixer scene, and a copy of what was used: the rig's tracks (sounds, levels, routing), the
// mixer's values, and each software instrument's sound (a .vstpreset in the reel's folder).
struct RecordedWith {
  std::string performance;                    // "" = none was loaded
  std::string scene;                          // the mixer scene recalled last ("" = none)
  std::vector<Track> tracks;
  std::string mixDevice;                      // the mixer it was read from (its id)
  std::map<std::string, float> mix;           // its "mix.*" values (levels, pans, mutes, sends)
  std::map<std::string, std::string> sounds;  // software instrument id -> file, reel-relative
  bool operator==(const RecordedWith&) const = default;
};
inline constexpr std::string_view kRecordedFile = "recorded.json";
inline constexpr std::string_view kRecordedSounds = "Sounds";  // the instruments' sounds, in the reel's folder
std::expected<void, std::string> saveRecordedWith(const RecordedWith& r, const std::filesystem::path& reelDir);
// nullopt when the reel has none (recorded before, or nothing recorded yet).
std::optional<RecordedWith> loadRecordedWith(const std::filesystem::path& reelDir);

}  // namespace tormix::midi
