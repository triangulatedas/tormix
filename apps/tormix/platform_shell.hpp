#pragma once
// What the app needs from the system around it: the window's title bar, start at login, the
// file dialogs, showing a file in the file manager. Every function exists on every system;
// where a system has nothing like it, it does nothing (and says so here).
//   macOS: mac_app.mm. The window has no visible title bar: Tormix's toolbar is the top of
//          the window, with the native close / minimise / zoom buttons inside it.
//   Windows: shell_win.cpp. The window has no system frame either: the toolbar is the top
//          of the window, and Tormix draws its own minimise / maximise / close buttons at its
//          right end (kOwnWindowButtons); dragging and resizing go through SDL's hit test.
//   Linux: shell_linux.cpp. Like Windows: no frame, Tormix's own buttons, SDL's hit test.
//          The rest goes over the session's D-Bus (sd-bus): the tray, notifications, the file
//          manager, the desktop portal's file dialogs, one Tormix at a time.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct SDL_Window;

namespace tormix::desktop {

// The system's own words, for texts: where the tray icon sits, the file manager, the computer.
#if defined(__APPLE__)
inline constexpr const char* kTrayPlace = "menu bar";
inline constexpr const char* kFileManager = "Finder";
inline constexpr const char* kTrashName = "Trash";
inline constexpr const char* kComputers = "the Mac's";  // possessive: "the Mac's sound output"
#elif defined(_WIN32)
inline constexpr const char* kTrayPlace = "notification area";
inline constexpr const char* kFileManager = "Explorer";
inline constexpr const char* kTrashName = "Recycle Bin";
inline constexpr const char* kComputers = "Windows'";
#else
inline constexpr const char* kTrayPlace = "system tray";
inline constexpr const char* kFileManager = "the file manager";
inline constexpr const char* kTrashName = "Trash";
inline constexpr const char* kComputers = "the system's";
#endif

// Tormix draws the window's buttons itself (at the right end of the toolbar), and resizes the
// window from its edges through the hit test: off the Mac, where the system's are gone.
#if defined(__APPLE__)
inline constexpr bool kOwnWindowButtons = false;
#else
inline constexpr bool kOwnWindowButtons = true;
#endif

#if defined(_WIN32)
// Tormix is a windowed program on Windows (no console of its own). Started from a terminal,
// its output (--version, errors) goes to that terminal; with stdout already redirected (a pipe,
// a file) nothing changes. Call first thing in main().
void attachParentConsole();
#endif

// macOS: the app menu's "About Tormix" opens Tormix's own About window, not the standard
// panel. Call after the window exists (SDL has built the menu by then). Elsewhere: nothing.
void routeAboutMenu(std::function<void()> openAbout);

// Hides the system's title bar: macOS lets the content run under it (its buttons stay);
// Windows takes the frame away (Tormix draws its own buttons, kOwnWindowButtons).
void useCustomTitleBar(SDL_Window* window);
// macOS: places the window buttons vertically centred in a toolbar `toolbarHeight` points
// tall; returns where the toolbar's own content may start (points from the left), 0 in full
// screen (no window buttons there). Call every frame: macOS puts them back after a resize.
// Elsewhere: 0.
float placeWindowButtons(SDL_Window* window, float toolbarHeight);
// The current mouse-down is a double-click (for "double-click the title bar").
bool isDoubleClick();
// What double-clicking a title bar does (macOS: as System Settings says; Windows: maximise
// or restore).
void titleBarDoubleClick(SDL_Window* window);
// Windows 11: Tormix's maximise button answers the system as its own (HTMAXBUTTON), so
// resting the mouse on it shows the snap layouts. `at(x, y)`: is that point (points, window
// coordinates) on the button? `state(0 none, 1 hover, 2 pressed)` for drawing it (the mouse
// is then the system's, not the app's); `click()` when it's clicked. Without them the button is
// SDL's again (before what they use goes away). Elsewhere: nothing.
void systemMaximizeButton(SDL_Window* window, std::function<bool(float, float)> at, std::function<void(int)> state,
                          std::function<void()> click);

// The file manager (Finder, Explorer): a folder opened, or (select) the folder holding a file
// with the file selected. The path goes to it as it is: no shell in between.
void showInFinder(const std::string& path, bool select);

// Moves a file or folder to the Trash (Windows: the Recycle Bin), where the user can put it
// back. "" when done, else why not (it stays where it was).
std::string moveToTrash(const std::string& path);

// A notification from the system (Windows: a toast in the corner and the notification
// centre), seen with the window closed too. `tag`: one of a kind; a newer one with the same
// tag replaces the last ("" for none). macOS: the Notification Center, once the user allows it
// (run from Tormix.app only).
void notify(const std::string& title, const std::string& text, const std::string& tag);

// macOS, running in the menu bar: without a window Tormix has no Dock icon and no app menu.
// Elsewhere: nothing (the taskbar follows the window).
void showInDock(bool shown);
// Called when the user opens Tormix again while it runs (macOS: Finder, Spotlight, the Dock;
// Windows: a second start, see claimSingleInstance()). On the main thread.
void onReopen(std::function<void()> reopen);

// One Tormix at a time: two would both drive the controllers and write the same settings.
// True when this is the only one; false when one runs already, which has been asked to show its
// window (this one should exit). macOS starts an app once by itself: always true there.
// Linux: the session bus name kAppId.
#if defined(_WIN32) || defined(__linux__)
bool claimSingleInstance();
#else
inline bool claimSingleInstance() { return true; }
#endif
// The tray icon (macOS: in the menu bar). `rgba` is size x size; its menu has "Open Tormix" and
// "Quit Tormix", which call these on the main thread. False when the desktop has no tray (then
// try again later). Linux: Tormix's own StatusNotifierItem (tray_linux.cpp); elsewhere SDL's
// (tray_sdl.cpp), which on Linux would need GTK and appindicator.
bool showTrayIcon(const std::vector<std::uint8_t>& rgba, int size, std::function<void()> open, std::function<void()> quit);
void hideTrayIcon();

#if defined(__linux__)
// Tormix's name on the session bus and its Wayland app id (the desktop file's name, so the
// desktop shows Tormix's icon and name for its window).
inline constexpr const char* kAppId = "io.github.triangulatedas.Tormix";


// KDE on Wayland: the window where it was. Wayland lets no program place its own window, so
// KWin put Tormix's in the middle each time it was shown (from the tray, at a start). A KWin
// script puts it at `at` whenever it appears, and tells `moved` (on the main thread) where it
// is whenever it moves. False without KWin (other desktops place it themselves).
bool keepWindowPlace(std::optional<std::pair<int, int>> at, std::function<void(int x, int y)> moved);
// At the end: the script taken away.
void forgetWindowPlace();

// The window shown, brought back from the taskbar and to the front. GNOME on Wayland allows that
// only with the token the desktop gave for the click (the tray, a notification, a second start);
// without one, as far as SDL can.
void raiseWindow(SDL_Window* window);
#endif

// "Start at login" (macOS: a login item; Windows: the user's Run key, Linux: an autostart
// entry; those two start it with --at-login, which main.cpp reads).
bool startsAtLogin();
// "" when done, else why not (e.g. it waits for approval in System Settings).
std::string setStartAtLogin(bool on);
#ifdef __APPLE__
// Tormix was started by the login: within the first two minutes of it (a login item is started
// without arguments).
bool startedAtLogin();
#endif

// The save dialog: where to write a file (`extension` without the dot; "" for a folder, e.g.
// stems), starting in `folder` with `name`. "" when the user cancelled. Asks itself before
// replacing something there. Modal: returns when the user has chosen.
std::string chooseSaveLocation(const std::string& title, const std::string& folder, const std::string& name,
                               const std::string& extension);

// The open dialog for a folder (one can be made in it), starting in `folder`. "" when cancelled.
std::string chooseFolder(const std::string& title, const std::string& folder);

}  // namespace tormix::desktop
