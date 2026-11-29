#pragma once
// Write the current OpenGL framebuffer to a PNG (for docs, CI and visual checks).

#include <expected>
#include <filesystem>
#include <string>

namespace tormix::desktop {

std::expected<void, std::string> writeFramebufferPng(const std::filesystem::path& file, int width, int height);

}  // namespace tormix::desktop
