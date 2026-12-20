// The tray icon on macOS (the menu bar) and Windows (the notification area): SDL's tray
// (platform_shell.hpp). Linux has its own (tray_linux.cpp): SDL's needs GTK and appindicator there.

#include <SDL3/SDL.h>

#include <utility>

#include "platform_shell.hpp"

namespace tormix::desktop {

namespace {

SDL_Tray* tray = nullptr;  // main thread only
std::function<void()> onOpen, onQuit;

}  // namespace

bool showTrayIcon(const std::vector<std::uint8_t>& rgba, int size, std::function<void()> open, std::function<void()> quit) {
  if (tray) return true;
  SDL_Surface* icon = SDL_CreateSurfaceFrom(size, size, SDL_PIXELFORMAT_RGBA32, const_cast<std::uint8_t*>(rgba.data()), size * 4);
  tray = SDL_CreateTray(icon, "Tormix");
  if (icon) SDL_DestroySurface(icon);
  if (!tray) return false;
  onOpen = std::move(open);
  onQuit = std::move(quit);
  SDL_TrayMenu* menu = SDL_CreateTrayMenu(tray);
  auto entry = [&](int at, const char* label, SDL_TrayCallback cb) {
    SDL_TrayEntry* e = SDL_InsertTrayEntryAt(menu, at, label, SDL_TRAYENTRY_BUTTON);
    if (e && cb) SDL_SetTrayEntryCallback(e, cb, nullptr);
  };
  entry(0, "Open Tormix", [](void*, SDL_TrayEntry*) { if (onOpen) onOpen(); });
  entry(1, nullptr, nullptr);
  entry(2, "Quit Tormix", [](void*, SDL_TrayEntry*) { if (onQuit) onQuit(); });
  return true;
}

void hideTrayIcon() {
  if (!tray) return;
  SDL_DestroyTray(tray);
  tray = nullptr;
}

}  // namespace tormix::desktop
