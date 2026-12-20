// platform_shell.hpp on Linux (TriOS: KDE Plasma on Wayland; Ubuntu: GNOME), its entry points
// (shell_linux.hpp lists the other parts):
//   - one Tormix at a time: the bus name kAppId; a second start calls the first one's
//     org.freedesktop.Application.Activate and exits;
//   - notifications (org.freedesktop.Notifications); a click opens the window;
//   - the file manager (org.freedesktop.FileManager1: Dolphin selects the file);
//   - the title bar Tormix draws itself;
//   - the autostart folder (the installed Tormix takes over an entry a build in the source
//     folder made), the freedesktop Trash (libplatform).
#include "platform_shell.hpp"

#include <SDL3/SDL.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

#include "logo.hpp"
#include "screenshot.hpp"
#include "shell_linux.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/freedesktop.hpp"
#include "tormix/platform/paths.hpp"

namespace tormix::desktop {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kAtLogin = "--at-login";

// The icon notifications show: written once next to the settings.
std::string notificationIcon() {
  static const std::string path = [] {
    const auto file = platform::prefDir() / "Tormix.png";
    std::error_code ec;
    if (fs::exists(file, ec)) return file.string();
    fs::create_directories(file.parent_path(), ec);
    constexpr int kPx = 256;
    return writePng(file, kPx, kPx, logoPixels(kPx, true)) ? file.string() : std::string();
  }();
  return path;
}

// The desktop's or the second Tormix's go-ahead to bring the window forward, from the platform
// data (a{sv}, next in `m`): for raiseWindow().
void keepActivationToken(Service* s, sd_bus_message* m) {
  if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char* key = nullptr;
    const char* token = nullptr;
    if (sd_bus_message_read(m, "s", &key) < 0) return;
    if (std::string_view(key) == "activation-token" && sd_bus_message_read(m, "v", "s", &token) > 0) {
      std::lock_guard lock(s->mutex);
      s->activationToken = token;
    } else if (sd_bus_message_skip(m, "v") < 0) {
      return;
    }
    if (sd_bus_message_exit_container(m) < 0) return;
  }
}

int appActivate(sd_bus_message* m, void* self, sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  keepActivationToken(s, m);
  s->runOnMain(&Service::reopen);
  return sd_bus_reply_method_return(m, "");
}

int appOpen(sd_bus_message* m, void* self, sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  if (sd_bus_message_skip(m, "as") >= 0) keepActivationToken(s, m);
  s->runOnMain(&Service::reopen);
  return sd_bus_reply_method_return(m, "");
}

// org.freedesktop.Application: what a second Tormix (or the desktop) calls to show this one.
const sd_bus_vtable kAppVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Activate", "a{sv}", "", appActivate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Open", "asa{sv}", "", appOpen, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ActivateAction", "sava{sv}", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

}  // namespace

// ---------- platform_shell.hpp ----------

void routeAboutMenu(std::function<void()>) {}  // no app menu on Linux

void useCustomTitleBar(SDL_Window* window) {
  // No frame: the toolbar is the top of the window and Tormix draws its own buttons; moving and
  // resizing go through SDL's hit test (the compositor does the move itself on Wayland).
  SDL_SetWindowBordered(window, false);
}

void systemMaximizeButton(SDL_Window*, std::function<bool(float, float)>, std::function<void(int)>, std::function<void()>) {}

float placeWindowButtons(SDL_Window*, float) { return 0.0f; }

bool isDoubleClick() {
  // Neither KWin nor X11 tells a double-click on a part of the window SDL hands to it for
  // moving, so Tormix tells it: two presses on the title bar, close in time and place.
  // The hit test is asked on every pointer move too (for the cursor), and SDL notes a move's
  // position (in fractions of a pixel) before asking; a press comes where the pointer already
  // is. So an ask at exactly the last ask's position is a press. (The button state can't tell:
  // once KWin has taken a press for a move, SDL never hears the button come up.)
  float x = 0, y = 0;
  SDL_GetMouseState(&x, &y);
  static float lastAskX = -1e9f, lastAskY = -1e9f;
  const bool press = x == lastAskX && y == lastAskY;
  lastAskX = x;
  lastAskY = y;
  if (!press) return false;
  static Uint64 lastPress = 0;
  static float pressX = 0, pressY = 0;
  const Uint64 now = SDL_GetTicks();
  constexpr Uint64 kDoubleClickMs = 400;
  constexpr float kDoubleClickPx = 6;
  const bool twice = lastPress != 0 && now - lastPress <= kDoubleClickMs && std::abs(x - pressX) <= kDoubleClickPx &&
                     std::abs(y - pressY) <= kDoubleClickPx;
  lastPress = twice ? 0 : now;
  pressX = x;
  pressY = y;
  return twice;
}

void titleBarDoubleClick(SDL_Window* window) {
  if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window);
  else SDL_MaximizeWindow(window);
}

void showInFinder(const std::string& path, bool select) {
  const std::string uri = platform::fileUri(path);
  Service::get().post([uri, path, select] {
    auto& s = Service::get();
    if (s.bus) {
      sd_bus_error error = SD_BUS_ERROR_NULL;
      const int r = sd_bus_call_method(s.bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                       "org.freedesktop.FileManager1", select ? "ShowItems" : "ShowFolders", &error,
                                       nullptr, "ass", 1, uri.c_str(), "");
      sd_bus_error_free(&error);
      if (r >= 0) return;
    }
    // No file manager on the bus: the folder, opened the desktop's way.
    fs::path p(path);
    std::error_code ec;
    if (select || !fs::is_directory(p, ec)) p = p.parent_path();
    launch({"xdg-open", p.string()});
  });
}

std::string moveToTrash(const std::string& path) { return platform::moveToTrash(path); }

void notify(const std::string& title, const std::string& text, const std::string& tag) {
  const std::string icon = notificationIcon();
  Service::get().post([title, text, tag, icon] {
    auto& s = Service::get();
    if (!s.bus) return;
    sd_bus_message* m = nullptr;
    sd_bus_message* reply = nullptr;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    const auto last = tag.empty() ? s.notificationByTag.end() : s.notificationByTag.find(tag);
    const std::uint32_t replaces = last != s.notificationByTag.end() ? last->second : 0;
    int r = sd_bus_message_new_method_call(s.bus, &m, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                           "org.freedesktop.Notifications", "Notify");
    if (r >= 0) r = sd_bus_message_append(m, "susss", "Tormix", replaces, icon.c_str(), title.c_str(), text.c_str());
    if (r >= 0) r = sd_bus_message_append(m, "as", 2, "default", "Open Tormix");  // a click on it
    if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 2, "desktop-entry", "s", kAppId, "suppress-sound", "b", 1);
    if (r >= 0) r = sd_bus_message_append(m, "i", -1);
    if (r >= 0) r = sd_bus_call(s.bus, m, 2'000'000, &error, &reply);
    std::uint32_t id = 0;
    if (r >= 0 && sd_bus_message_read(reply, "u", &id) >= 0 && id != 0) {
      s.notifications.insert(id);
      if (!tag.empty()) s.notificationByTag[tag] = id;
    }
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
  });
}

void showInDock(bool) {}  // the taskbar follows the window

namespace {
void adoptLoginEntry();
}

bool claimSingleInstance() {
  const bool only = Service::get().call([] {
    auto& s = Service::get();
    if (!s.bus) return true;  // no session bus: nothing to tell by
    const int r = sd_bus_request_name(s.bus, kAppId, 0);
    if (r >= 0) {
      sd_bus_add_object_vtable(s.bus, nullptr, kAppPath, "org.freedesktop.Application", kAppVtable, &s);
      return true;
    }
    if (r != -EEXIST) return true;
    // One runs already: it shows its window, this one goes. The token the desktop started this
    // one with goes along: with it the other may come to the front (GNOME on Wayland).
    const char* token = std::getenv("XDG_ACTIVATION_TOKEN");
    sd_bus_error error = SD_BUS_ERROR_NULL;
    if (token && *token)
      sd_bus_call_method(s.bus, kAppId, kAppPath, "org.freedesktop.Application", "Activate", &error, nullptr, "a{sv}",
                         1, "activation-token", "s", token);
    else
      sd_bus_call_method(s.bus, kAppId, kAppPath, "org.freedesktop.Application", "Activate", &error, nullptr, "a{sv}", 0);
    sd_bus_error_free(&error);
    return false;
  });
  if (only) adoptLoginEntry();
  return only;
}

void onReopen(std::function<void()> reopen) {
  auto& s = Service::get();
  std::lock_guard lock(s.mutex);
  s.reopen = std::move(reopen);
}

namespace {

// $XDG_CONFIG_HOME/autostart (~/.config/autostart): the desktop starts what is in there at login.
fs::path autostartFile() {
  const auto base = platform::configHome();
  return base.empty() ? fs::path{} : base / "autostart" / "tormix.desktop";
}

// A desktop entry's Exec value: the program quoted the way the spec reads it back.
std::string execQuoted(const std::string& path) {
  std::string out = "\"";
  for (const char c : path) {
    if (c == '"' || c == '`' || c == '$' || c == '\\') out += '\\';
    out += c;
  }
  return out + '"';
}

}  // namespace

bool startsAtLogin() {
  std::error_code ec;
  const auto file = autostartFile();
  return !file.empty() && fs::exists(file, ec);
}

namespace {

// The login entry that starts `exe`.
std::string loginEntry(const fs::path& exe) {
  return "[Desktop Entry]\n"
         "Type=Application\n"
         "Name=Tormix\n"
         "Comment=Mix, route and play your studio hardware\n"
         "Exec=" + execQuoted(exe.string()) + " " + std::string(kAtLogin) + "\n"
         "Icon=" + std::string(kAppId) + "\n"
         "Terminal=false\n"
         "X-GNOME-Autostart-enabled=true\n";
}

// The installed Tormix (the package's, TORMIX_INSTALLED_EXE) takes over the login entry when
// it starts: one made by a build in the source folder would otherwise go on starting that.
void adoptLoginEntry() {
  std::error_code ec;
  const auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (ec || exe != fs::path(TORMIX_INSTALLED_EXE) || !startsAtLogin()) return;
  const auto file = autostartFile();
  const auto now = platform::readFile(file).value_or(std::string{});
  // Best effort: an entry not taken over keeps starting the build it names, as before.
  if (const std::string entry = loginEntry(exe); now != entry) (void)platform::writeFileAtomic(file, entry);
}

}  // namespace

std::string setStartAtLogin(bool on) {
  const auto file = autostartFile();
  if (file.empty()) return "Could not find the autostart folder";
  std::error_code ec;
  if (!on) {
    fs::remove(file, ec);
    return ec ? "Could not remove Tormix from autostart: " + ec.message() : "";
  }
  ec.clear();
  const auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (ec || exe.empty()) return "Could not find Tormix's own program file";
  fs::create_directories(file.parent_path(), ec);
  if (auto written = platform::writeFileAtomic(file, loginEntry(exe)); !written)
    return "Could not add Tormix to autostart: " + written.error();
  return "";
}

bool startedAtLogin() {
  const auto all = platform::readFile("/proc/self/cmdline").value_or(std::string{});
  // NUL-separated arguments; the first is the program.
  std::size_t at = all.find('\0');
  while (at != std::string::npos && at + 1 < all.size()) {
    const std::size_t end = all.find('\0', at + 1);
    if (std::string_view(all).substr(at + 1, end - at - 1) == kAtLogin) return true;
    at = end;
  }
  return false;
}

}  // namespace tormix::desktop
