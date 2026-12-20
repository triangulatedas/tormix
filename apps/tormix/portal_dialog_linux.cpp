// The save and folder dialogs (shell_linux.hpp): the desktop portal's FileChooser, called
// directly (SDL 3.2 doesn't pass it the suggested file name); SDL's dialogs when there is no
// portal.

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <format>
#include <optional>
#include <string_view>

#include "platform_shell.hpp"
#include "shell_linux.hpp"
#include "tormix/platform/freedesktop.hpp"

namespace tormix::desktop {

namespace {

namespace fs = std::filesystem;

// The window a dialog belongs to, as the portal names it ("wayland:<handle>", "x11:<hex>").
std::string portalParent(SDL_Window* window) {
  if (!window) return {};
  const SDL_PropertiesID props = SDL_GetWindowProperties(window);
  if (const char* h = SDL_GetStringProperty(props, SDL_PROP_WINDOW_WAYLAND_XDG_TOPLEVEL_EXPORT_HANDLE_STRING, nullptr))
    return std::string("wayland:") + h;
  if (const auto xid = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0); xid != 0)
    return std::format("x11:{:x}", static_cast<std::uint64_t>(xid));
  return {};
}

SDL_Window* focusedWindow() { return SDL_GetKeyboardFocus() ? SDL_GetKeyboardFocus() : SDL_GetMouseFocus(); }

// What the mouse did while a dialog was up was for the dialog, not for Tormix's window.
void forgetMouse() { SDL_FlushEvents(SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_WHEEL); }

struct PortalAnswer {
  bool done = false;
  std::string chosen;  // "" when cancelled
};

int portalResponse(sd_bus_message* m, void* data, sd_bus_error*) {
  auto* answer = static_cast<PortalAnswer*>(data);
  answer->done = true;
  std::uint32_t code = 2;
  if (sd_bus_message_read(m, "u", &code) < 0 || code != 0) return 0;  // 1: cancelled, 2: failed
  if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char* key = nullptr;
    if (sd_bus_message_read(m, "s", &key) < 0) return 0;
    if (std::string_view(key) == "uris") {
      if (sd_bus_message_enter_container(m, 'v', "as") < 0 || sd_bus_message_enter_container(m, 'a', "s") < 0) return 0;
      const char* uri = nullptr;
      if (sd_bus_message_read(m, "s", &uri) > 0 && uri) answer->chosen = platform::uriToPath(uri);
      return 0;
    }
    if (sd_bus_message_skip(m, "v") < 0 || sd_bus_message_exit_container(m) < 0) return 0;
  }
  return 0;
}

// The portal leaving the bus (it crashed or was restarted): its answer won't come.
int portalGone(sd_bus_message* m, void* data, sd_bus_error*) {
  const char* name = nullptr;
  const char* before = nullptr;
  const char* after = nullptr;
  if (sd_bus_message_read(m, "sss", &name, &before, &after) >= 0 && after && !*after)
    static_cast<PortalAnswer*>(data)->done = true;
  return 0;
}

// The portal's SaveFile (or OpenFile for a folder), waited for: modal like the other
// systems' dialogs, while the window's events stay queued for the app. nullopt when there is
// no portal to ask; "" when the user cancelled.
std::optional<std::string> portalDialog(bool save, const std::string& title, const std::string& folder,
                                        const std::string& name, const std::string& extension) {
  sd_bus* bus = nullptr;
  if (sd_bus_open_user(&bus) < 0) return std::nullopt;
  // The answer comes as a signal on a path made from this connection's name and a token of
  // ours: listened to before asking, so it can't come first.
  static int counter = 0;
  const std::string token = std::format("tormix{}", ++counter);
  const char* unique = nullptr;
  if (sd_bus_get_unique_name(bus, &unique) < 0 || !unique || !*unique) {
    sd_bus_flush_close_unref(bus);
    return std::nullopt;
  }
  std::string sender = unique + 1;
  std::ranges::replace(sender, '.', '_');
  const std::string path = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
  PortalAnswer answer;
  sd_bus_slot* slot = nullptr;
  sd_bus_slot* goneSlot = nullptr;
  if (sd_bus_match_signal(bus, &slot, "org.freedesktop.portal.Desktop", path.c_str(), "org.freedesktop.portal.Request",
                          "Response", portalResponse, &answer) < 0 ||
      sd_bus_add_match(bus, &goneSlot,
                       "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',"
                       "arg0='org.freedesktop.portal.Desktop'",
                       portalGone, &answer) < 0) {
    sd_bus_slot_unref(slot);
    sd_bus_slot_unref(goneSlot);
    sd_bus_flush_close_unref(bus);
    return std::nullopt;
  }

  sd_bus_message* m = nullptr;
  int r = sd_bus_message_new_method_call(bus, &m, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                         "org.freedesktop.portal.FileChooser", save ? "SaveFile" : "OpenFile");
  const std::string parent = portalParent(focusedWindow());
  if (r >= 0) r = sd_bus_message_append(m, "ss", parent.c_str(), title.c_str());
  if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
  if (r >= 0) r = sd_bus_message_append(m, "{sv}", "handle_token", "s", token.c_str());
  if (r >= 0) r = sd_bus_message_append(m, "{sv}", "modal", "b", 1);
  if (save && !name.empty()) {
    std::string suggested = name;
    if (!extension.empty() && fs::path(suggested).extension() != "." + extension) suggested += "." + extension;
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "current_name", "s", suggested.c_str());
  }
  if (!save) {
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "directory", "b", 1);
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "accept_label", "s", "Choose");
  }
  if (!folder.empty()) {  // a byte string with its NUL
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", "current_folder");
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "ay");
    if (r >= 0) r = sd_bus_message_append_array(m, 'y', folder.c_str(), folder.size() + 1);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
  }
  if (save && !extension.empty()) {  // one filter: "FLAC file", *.flac
    std::string label;
    for (const char c : extension) label += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    label += " file";
    const std::string pattern = "*." + extension;
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", "filters");
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "a(sa(us))");
    if (r >= 0) r = sd_bus_message_append(m, "a(sa(us))", 1, label.c_str(), 1, 0u, pattern.c_str());
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
  }
  if (r >= 0) r = sd_bus_message_close_container(m);
  sd_bus_error error = SD_BUS_ERROR_NULL;
  if (r >= 0) r = sd_bus_call(bus, m, 0, &error, nullptr);
  sd_bus_error_free(&error);
  sd_bus_message_unref(m);
  if (r < 0) {  // no portal (or no FileChooser in it)
    sd_bus_slot_unref(slot);
    sd_bus_slot_unref(goneSlot);
    sd_bus_flush_close_unref(bus);
    return std::nullopt;
  }
  // Until the answer, the portal leaves, or the connection breaks (the last two as a cancel:
  // the dialog may have been on screen, so no second one in its place).
  while (!answer.done) {
    while (!answer.done && (r = sd_bus_process(bus, nullptr)) > 0) {}
    if (answer.done || r < 0) break;
    if (sd_bus_wait(bus, 10'000) < 0) break;
    SDL_PumpEvents();
  }
  sd_bus_slot_unref(slot);
  sd_bus_slot_unref(goneSlot);
  sd_bus_flush_close_unref(bus);
  forgetMouse();
  return answer.chosen;
}

// SDL's dialogs (the portal through SDL, or zenity), for when there is no portal to ask.
struct SdlDialog {
  std::atomic<bool> done = false;
  std::string chosen;
};

void SDLCALL sdlDialogAnswered(void* data, const char* const* files, int) {
  auto* wait = static_cast<SdlDialog*>(data);
  if (files && files[0]) wait->chosen = files[0];
  wait->done.store(true, std::memory_order_release);
}

std::string sdlDialog(SDL_FileDialogType type, const std::string& title, const std::string& folder) {
  SdlDialog wait;
  const SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
  if (type == SDL_FILEDIALOG_OPENFOLDER) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_ACCEPT_STRING, "Choose");
  if (!folder.empty()) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, folder.c_str());
  if (SDL_Window* w = focusedWindow()) SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, w);
  SDL_ShowFileDialogWithProperties(type, &sdlDialogAnswered, &wait, props);
  SDL_DestroyProperties(props);
  while (!wait.done.load(std::memory_order_acquire)) {
    SDL_PumpEvents();
    SDL_Delay(10);
  }
  forgetMouse();
  return wait.chosen;
}

}  // namespace

std::string chooseSaveLocation(const std::string& title, const std::string& folder, const std::string& name,
                               const std::string& extension) {
  // A save dialog for a folder too (stems): the path to make, as on the other systems.
  if (auto chosen = portalDialog(true, title, folder, name, extension)) return *chosen;
  return sdlDialog(SDL_FILEDIALOG_SAVEFILE, title, folder);
}

std::string chooseFolder(const std::string& title, const std::string& folder) {
  if (auto chosen = portalDialog(false, title, folder, {}, {})) return *chosen;
  return sdlDialog(SDL_FILEDIALOG_OPENFOLDER, title, folder);
}

}  // namespace tormix::desktop
