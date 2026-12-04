#pragma once
// macOS integration (no-ops are not provided: call only under __APPLE__).
//   - The app menu's "About Tormix" opens Tormix's own About window, not the standard panel.
//   - The window has no visible title bar: Tormix's toolbar is the top of the window, with
//     the native close / minimise / zoom buttons inside it (like Spotify).

#include <functional>
#include <cstdint>
#include <string>
#include <vector>

struct SDL_Window;

namespace tormix::desktop {

// Call after the window exists (SDL has built the menu by then).
void routeAboutMenu(std::function<void()> openAbout);

// Hides the title bar and lets the content run under it.
void useCustomTitleBar(SDL_Window* window);
// Places the window buttons vertically centred in a toolbar `toolbarHeight` points tall;
// returns where the toolbar's own content may start (points from the left), 0 in full screen
// (no window buttons there). Call every frame: macOS puts them back after a resize.
float placeWindowButtons(SDL_Window* window, float toolbarHeight);
// The current mouse-down is a double-click (for "double-click the title bar").
bool isDoubleClick();
// What double-clicking a title bar does in System Settings (zoom, minimise, or nothing).
void titleBarDoubleClick(SDL_Window* window);

// Finder: a folder opened, or (select) the folder holding a file with the file selected.
// The path goes to Finder as it is: no shell in between.
void showInFinder(const std::string& path, bool select);

// Running in the menu bar: without a window Tormix has no Dock icon and no app menu.
void showInDock(bool shown);
// Called when the user opens Tormix again while it runs (Finder, Spotlight, the Dock).
void onReopen(std::function<void()> reopen);
// "Start at login" (a login item, System Settings > General > Login Items).
bool startsAtLogin();
// "" when done, else why not (e.g. it waits for approval in System Settings).
std::string setStartAtLogin(bool on);
// Tormix was started by the login (a login item opens apps within the first minute or two).
bool startedAtLogin();

// The save panel: where to write a file (`extension` without the dot; "" for a folder, e.g.
// stems), starting in `folder` with `name`. "" when the user cancelled. Asks itself before
// replacing something there.
std::string chooseSaveLocation(const std::string& title, const std::string& folder, const std::string& name,
                               const std::string& extension);

// The open panel for a folder (one can be made in it), starting in `folder`. "" when cancelled.
std::string chooseFolder(const std::string& title, const std::string& folder);

// A window for a plug-in's own editor: a plain macOS window whose content view the plug-in
// draws into. `onClose` when the user closes it (the window is gone after); `onResize`
// when the user resizes it (content size in points).
struct PluginWindow;
PluginWindow* openPluginWindow(const std::string& title, int width, int height, bool resizable,
                               std::function<void()> onClose, std::function<void(int, int)> onResize);
void* pluginWindowView(PluginWindow* w);  // the NSView* for the plug-in
void resizePluginWindow(PluginWindow* w, int width, int height);
void raisePluginWindow(PluginWindow* w);
void closePluginWindow(PluginWindow* w);  // closes it without calling onClose
void freePluginWindow(PluginWindow* w);   // after the user closed it (onClose was called)
// A picture of what the plug-in drew in its window (RGBA, top row first, in pixels), for the
// rack. Drawn from the view itself, so no screen-recording permission is needed; empty when
// the view gave nothing (plug-ins that draw with Metal or OpenGL may come out blank).
std::vector<std::uint8_t> capturePluginWindow(PluginWindow* w, int& width, int& height);
// The window as macOS shows it on screen (also what the plug-in draws with the graphics
// card): ScreenCaptureKit, for this app's own windows, which needs no permission (macOS
// 14.4+). Answers later, on another thread: `done(rgba, width, height)`, empty on failure.
void captureWindowAsShown(PluginWindow* w, std::function<void(std::vector<std::uint8_t>, int, int)> done);

}  // namespace tormix::desktop
