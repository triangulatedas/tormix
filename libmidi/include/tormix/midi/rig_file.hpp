#pragma once
// rig.json: the MIDI rig on disk. Written whole on every save (atomic replace), read
// tolerantly: missing fields take their defaults, out-of-range numbers are clamped.

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "tormix/midi/rig.hpp"

namespace tormix::midi {

inline constexpr int kRigFileVersion = 1;

std::string rigToJson(const Rig& rig);
std::expected<Rig, std::string> rigFromJson(std::string_view text);

std::expected<void, std::string> saveRig(const Rig& rig, const std::filesystem::path& file);
std::expected<Rig, std::string> loadRig(const std::filesystem::path& file);

}  // namespace tormix::midi
