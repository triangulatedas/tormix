// platform_shell.hpp on Linux (TriOS: KDE Plasma on Wayland, docs/PORT_PLAN.md): the autostart
// folder, the file manager, the desktop portal's file dialogs (through SDL).
//
// Step 1 of the port: what is simple works; notifications, the Trash, one Tormix at a time and
// selecting a file in the file manager come with step 3 (the shell), marked "Step 3" below.
#include "platform_shell.hpp"

#include <SDL3/SDL.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"

extern char** environ;

namespace tormix::desktop {

namespace {

constexpr std::string_view kAtLogin = "--at-login";

// $XDG_CONFIG_HOME/autostart (~/.config/autostart): the desktop starts what is in there at login.
std::filesystem::path autostartFile() {
  std::filesystem::path base;
  if (const char* c = std::getenv("XDG_CONFIG_HOME"); c && *c == '/') base = c;
  else if (const auto home = platform::homeDir(); !home.empty()) base = home / ".config";
  if (base.empty()) return {};
  return base / "autostart" / "tormix.desktop";
}

std::string exePath() {
  std::error_code ec;
  return std::filesystem::read_symlink("/proc/self/exe", ec).string();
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

// Starts a program with these arguments and doesn't wait for it (no shell in between). It
// runs as a grandchild, so it never stays behind as a zombie of Tormix's.
void launch(const std::vector<std::string>& args) {
  if (args.empty()) return;
  std::vector<char*> argv;
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  const pid_t child = fork();
  if (child == 0) {
    pid_t grandchild = 0;
    const int rc = posix_spawnp(&grandchild, argv[0], nullptr, nullptr, argv.data(), environ);
    _exit(rc == 0 ? 0 : 1);
  }
  if (child > 0) waitpid(child, nullptr, 0);
}

// The portal's dialog (SDL), waited for: modal like the other systems' dialogs. The window's
// events meanwhile stay queued for the app's loop.
struct DialogWait {
  std::atomic<bool> done = false;
  std::string chosen;
};

void SDLCALL dialogAnswered(void* data, const char* const* files, int) {
  auto* wait = static_cast<DialogWait*>(data);
  if (files && files[0]) wait->chosen = files[0];
  wait->done.store(true, std::memory_order_release);
}

std::string waitForDialog(DialogWait& wait) {
  while (!wait.done.load(std::memory_order_acquire)) {
    SDL_PumpEvents();
    SDL_Delay(10);
  }
  // What the mouse did meanwhile was for the dialog, not for Tormix's window behind it.
  SDL_FlushEvents(SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_WHEEL);
  return wait.chosen;
}

SDL_Window* focusedWindow() {
  return SDL_GetKeyboardFocus() ? SDL_GetKeyboardFocus() : SDL_GetMouseFocus();
}

}  // namespace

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
  // moving, so Tormix tells it: two mouse-downs on the title bar within the usual time.
  // The hit test asks on each mouse-down there.
  static Uint64 last = 0;
  const Uint64 now = SDL_GetTicks();
  const bool twice = last != 0 && now - last <= 400;
  last = twice ? 0 : now;
  return twice;
}

void titleBarDoubleClick(SDL_Window* window) {
  if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window);
  else SDL_MaximizeWindow(window);
}

void showInFinder(const std::string& path, bool select) {
  // Step 3: with `select`, the FileManager1 D-Bus call (Dolphin selects the file). Until then
  // the folder holding it.
  std::filesystem::path p(path);
  std::error_code ec;
  if (select || !std::filesystem::is_directory(p, ec)) p = p.parent_path();
  launch({"xdg-open", p.string()});
}

std::string moveToTrash(const std::string&) {
  return "Moving to the Trash doesn't work on Linux yet";  // Step 3: the freedesktop Trash
}

void notify(const std::string&, const std::string&, const std::string&) {}  // Step 3: org.freedesktop.Notifications

void showInDock(bool) {}  // the taskbar follows the window

void onReopen(std::function<void()>) {}  // Step 3, with one Tormix at a time

bool startsAtLogin() {
  std::error_code ec;
  const auto file = autostartFile();
  return !file.empty() && std::filesystem::exists(file, ec);
}

std::string setStartAtLogin(bool on) {
  const auto file = autostartFile();
  if (file.empty()) return "Could not find the autostart folder";
  std::error_code ec;
  if (!on) {
    std::filesystem::remove(file, ec);
    return ec ? "Could not remove Tormix from autostart: " + ec.message() : "";
  }
  const auto exe = exePath();
  if (exe.empty()) return "Could not find Tormix's own program file";
  std::filesystem::create_directories(file.parent_path(), ec);
  const std::string entry = "[Desktop Entry]\n"
                            "Type=Application\n"
                            "Name=Tormix\n"
                            "Comment=Mix, route and play your studio hardware\n"
                            "Exec=" + execQuoted(exe) + " " + std::string(kAtLogin) + "\n"
                            "Icon=tormix\n"
                            "Terminal=false\n"
                            "X-GNOME-Autostart-enabled=true\n";
  if (auto written = platform::writeFileAtomic(file, entry); !written)
    return "Could not add Tormix to autostart: " + written.error();
  return "";
}

bool startedAtLogin() {
  std::ifstream in("/proc/self/cmdline", std::ios::binary);
  const std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  // NUL-separated arguments; the first is the program.
  std::size_t at = all.find('\0');
  while (at != std::string::npos && at + 1 < all.size()) {
    const std::size_t end = all.find('\0', at + 1);
    if (std::string_view(all).substr(at + 1, end - at - 1) == kAtLogin) return true;
    at = end;
  }
  return false;
}

std::string chooseSaveLocation(const std::string& title, const std::string& folder, const std::string& name,
                               const std::string& extension) {
  // Step 3: the portal takes a suggested name too (`current_name`), which SDL 3.2 doesn't pass,
  // so `name` is lost for now; the user types it.
  (void)name;
  DialogWait wait;
  const SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
  if (!folder.empty()) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, folder.c_str());
  if (SDL_Window* w = focusedWindow()) SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, w);
  std::string label;
  SDL_DialogFileFilter filter{};
  if (!extension.empty()) {
    for (const char c : extension) label += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    label += " file";  // "FLAC file"
    filter = {label.c_str(), extension.c_str()};
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, &filter);
    SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
  }
  // A folder (stems): the folder dialog, with "Choose".
  if (extension.empty()) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_ACCEPT_STRING, "Choose");
  SDL_ShowFileDialogWithProperties(extension.empty() ? SDL_FILEDIALOG_OPENFOLDER : SDL_FILEDIALOG_SAVEFILE,
                                   &dialogAnswered, &wait, props);
  SDL_DestroyProperties(props);
  // Step 3: check that KDE's portal adds the extension itself. Adding it here would replace a
  // file of that name without the portal having asked.
  return waitForDialog(wait);
}

std::string chooseFolder(const std::string& title, const std::string& folder) {
  DialogWait wait;
  const SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_ACCEPT_STRING, "Choose");
  if (!folder.empty()) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, folder.c_str());
  if (SDL_Window* w = focusedWindow()) SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, w);
  SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFOLDER, &dialogAnswered, &wait, props);
  SDL_DestroyProperties(props);
  return waitForDialog(wait);
}

}  // namespace tormix::desktop
