#pragma once
// The Linux desktop's shared rules (freedesktop.org): file URIs as D-Bus services and desktop
// files pass them, and the Trash as file managers (Dolphin, Nautilus) keep it. Linux only.

#if defined(__linux__)

#include <filesystem>
#include <string>
#include <string_view>

namespace tormix::platform {

// A path as a URI's path: '/' and the unreserved characters stay, every other byte is %XX.
std::string percentEncodePath(std::string_view path);
// "file:///home/a%20b" for /home/a b (made absolute first).
std::string fileUri(const std::filesystem::path& path);
// "file:///a%20b" -> "/a b"; "" for anything but a local file.
std::string uriToPath(std::string_view uri);

// Moves a file or folder to the Trash, where the file manager can put it back. The home Trash
// ($XDG_DATA_HOME/Trash) for what is on the home's file system; otherwise $topdir/.Trash-$uid
// on the item's own file system (a move across would copy it all). "" when done, else why not
// (it stays where it was).
std::string moveToTrash(const std::filesystem::path& path);

}  // namespace tormix::platform

#endif
