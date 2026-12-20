// The window brought forward on Linux (platform_shell.hpp). GNOME on Wayland gives focus only with
// an xdg-activation token, which the desktop hands out for the click that asked: the tray (its
// ProvideXdgActivationToken), a notification (ActivationToken), a second start (Activate's
// platform data). Service keeps the last one; raiseWindow() spends it on the window.

#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "platform_shell.hpp"
#include "shell_linux.hpp"
#include "xdg-activation-v1-client-protocol.h"

namespace tormix::desktop {

namespace {

// The compositor's xdg_activation_v1, bound once on a queue of Tormix's own (SDL dispatches the
// display's default queue). Main thread only; null when the compositor has none.
xdg_activation_v1* activationManager(wl_display* display) {
  static wl_display* boundTo = nullptr;
  static xdg_activation_v1* manager = nullptr;
  if (boundTo == display) return manager;
  boundTo = display;
  wl_event_queue* queue = wl_display_create_queue(display);  // kept: the manager lives on it
  auto* wrapped = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
  wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapped), queue);
  wl_registry* registry = wl_display_get_registry(wrapped);
  wl_proxy_wrapper_destroy(wrapped);
  static const wl_registry_listener listener{
      .global =
          [](void* found, wl_registry* r, std::uint32_t name, const char* interface, std::uint32_t) {
            if (std::strcmp(interface, xdg_activation_v1_interface.name) == 0)
              *static_cast<xdg_activation_v1**>(found) =
                  static_cast<xdg_activation_v1*>(wl_registry_bind(r, name, &xdg_activation_v1_interface, 1));
          },
      .global_remove = [](void*, wl_registry*, std::uint32_t) {},
  };
  wl_registry_add_listener(registry, &listener, &manager);
  (void)wl_display_roundtrip_queue(display, queue);  // a failed one leaves `manager` null: no activation
  wl_registry_destroy(registry);
  return manager;
}

// Activates the window with the desktop's token; false off Wayland or without the protocol.
bool activate(SDL_Window* window, const std::string& token) {
  if (std::string_view(SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "") != "wayland") return false;
  auto* display = static_cast<wl_display*>(
      SDL_GetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, nullptr));
  auto* surface = static_cast<wl_surface*>(
      SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
  if (!display || !surface) return false;
  xdg_activation_v1* manager = activationManager(display);
  if (!manager) return false;
  xdg_activation_v1_activate(manager, token.c_str(), surface);
  return wl_display_flush(display) >= 0;
}

}  // namespace

void raiseWindow(SDL_Window* window) {
  std::string token;
  {
    auto& s = Service::get();
    std::lock_guard lock(s.mutex);
    token = std::exchange(s.activationToken, {});
  }
  SDL_ShowWindow(window);
  // The token also takes the window back from the taskbar: Wayland has no other way to.
  if (!token.empty() && activate(window, token)) return;
  if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window);
  SDL_RaiseWindow(window);
}

}  // namespace tormix::desktop
