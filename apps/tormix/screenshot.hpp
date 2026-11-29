#pragma once
// PNG files: the current OpenGL framebuffer (for docs, CI and visual checks), or any RGBA
// pixels (the app icon).

#include <expected>
#include <filesystem>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace tormix::desktop {

// `rgba`: width*height*4 bytes, top row first.
std::expected<std::vector<std::uint8_t>, std::string> encodePng(int width, int height, std::span<const std::uint8_t> rgba);
std::expected<void, std::string> writePng(const std::filesystem::path& file, int width, int height,
                                          std::span<const std::uint8_t> rgba);
std::expected<void, std::string> writeFramebufferPng(const std::filesystem::path& file, int width, int height);

}  // namespace tormix::desktop
