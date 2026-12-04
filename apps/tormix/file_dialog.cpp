#include "file_dialog.hpp"

#include <utility>

namespace tormix::desktop {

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
