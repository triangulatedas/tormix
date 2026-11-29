#pragma once
// macOS integration (no-ops are not provided: call only under __APPLE__).
//   - The app menu's "About Tormix" opens Tormix's own About window, not the standard panel.
//   - The window has no visible title bar: Tormix's toolbar is the top of the window, with
//     the native close / minimise / zoom buttons inside it (like Spotify).

#include <functional>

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

}  // namespace tormix::desktop
