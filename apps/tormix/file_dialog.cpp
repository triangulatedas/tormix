#include "file_dialog.hpp"

#include <filesystem>
#include <format>
#include <utility>

#include "tormix/platform/text.hpp"

namespace tormix::desktop {

std::expected<std::string, std::string> saveName(std::string path, std::string_view extension) {
  if (platform::lower(path).ends_with(extension)) return path;
  path += extension;
  std::error_code ec;
  const std::filesystem::path file(path);
  if (std::filesystem::exists(file, ec))
    return std::unexpected(std::format("Not saved: {} is there already. Choose it in the list to replace it", file.filename().string()));
  return path;
}

void FileDialog::answered(void* box, const char* const* files, int) {
  // SDL calls this once per dialog, also when it is cancelled: the box's extra owner goes here.
  std::unique_ptr<std::shared_ptr<Box>> owner(static_cast<std::shared_ptr<Box>*>(box));
  if (!files || !files[0]) return;
  std::lock_guard lock((*owner)->mutex);
  (*owner)->path = files[0];
}

void FileDialog::open(std::span<const SDL_DialogFileFilter> filters) {
  SDL_ShowOpenFileDialog(answered, new std::shared_ptr<Box>(box_), nullptr, filters.data(), static_cast<int>(filters.size()),
                         nullptr, false);
}

void FileDialog::save(std::span<const SDL_DialogFileFilter> filters) {
  SDL_ShowSaveFileDialog(answered, new std::shared_ptr<Box>(box_), nullptr, filters.data(), static_cast<int>(filters.size()),
                         nullptr);
}

std::optional<std::string> FileDialog::take() {
  std::lock_guard lock(box_->mutex);
  return std::exchange(box_->path, std::nullopt);
}

}  // namespace tormix::desktop
