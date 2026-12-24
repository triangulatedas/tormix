#pragma once
// SDL's file dialogs answer later, on another thread. The answer goes into a box the dialog
// shares with its owner, so it may come after the owner has gone (quitting with one open).

#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <SDL3/SDL_dialog.h>

namespace tormix::desktop {

// The file a save dialog gave, with `extension` (".json") added when it was left out. The dialog
// asked before replacing only the name as typed: an error when the longer one is there already.
[[nodiscard]] std::expected<std::string, std::string> saveName(std::string path, std::string_view extension);

class FileDialog {
 public:
  void open(std::span<const SDL_DialogFileFilter> filters);
  void save(std::span<const SDL_DialogFileFilter> filters);
  // The file chosen since the last call, once (nothing while open or when cancelled).
  [[nodiscard]] std::optional<std::string> take();

 private:
  struct Box {
    std::mutex mutex;
    std::optional<std::string> path;
  };
  static void answered(void* box, const char* const* files, int filter);

  std::shared_ptr<Box> box_ = std::make_shared<Box>();
};

}  // namespace tormix::desktop
