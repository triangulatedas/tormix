#pragma once
// A window for a plug-in's own editor, and pictures of it for the rack.
// macOS: mac_app.mm (NSWindow/NSView). Windows: plugin_window_win.cpp (HWND, sizes in
// pixels). Linux: plugin_window_linux.cpp (an X11 window, in XWayland on a Wayland desktop;
// sizes in pixels).

#if defined(__APPLE__) || defined(_WIN32) || defined(__linux__)
#define TORMIX_HAS_PLUGIN_WINDOWS 1
#endif

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tormix::desktop {

// A plain window whose content view the plug-in draws into. `onClose` when the user closes it
// (the window is gone after); `onResize` when the user resizes it (content size in points).
struct PluginWindow;
PluginWindow* openPluginWindow(const std::string& title, int width, int height, bool resizable,
                               std::function<void()> onClose, std::function<void(int, int)> onResize);
void* pluginWindowView(PluginWindow* w);  // the NSView* for the plug-in
void resizePluginWindow(PluginWindow* w, int width, int height);
// Edges to drag or not: set once the editor is open and says whether it can take other sizes.
void setPluginWindowResizable(PluginWindow* w, bool resizable);
void raisePluginWindow(PluginWindow* w);
void closePluginWindow(PluginWindow* w);  // closes it without calling onClose
void freePluginWindow(PluginWindow* w);   // after the user closed it (onClose was called)
// `onScale(scale)` when the window moves to a screen of another scale (Windows: the content
// size in pixels stays, the plug-in is told its new scale; macOS: never, it scales by itself).
void onPluginWindowScale(PluginWindow* w, std::function<void(double)> onScale);
// A picture of what the plug-in drew in its window (RGBA, top row first, in pixels), for the
// rack. Drawn from the view itself, so no screen-recording permission is needed; empty when
// the view gave nothing (plug-ins that draw with Metal or OpenGL may come out blank).
std::vector<std::uint8_t> capturePluginWindow(PluginWindow* w, int& width, int& height);
// The window as macOS shows it on screen (also what the plug-in draws with the graphics
// card): ScreenCaptureKit, for this app's own windows, which needs no permission (macOS
// 14.4+). Answers later, on another thread: `done(rgba, width, height)`, empty on failure.
void captureWindowAsShown(PluginWindow* w, std::function<void(std::vector<std::uint8_t>, int, int)> done);
// Linux: the windows' events (closed, resized), from the main loop, every frame. Elsewhere
// the system's own event loop delivers them.
#if defined(__linux__)
void pumpPluginWindows();
#else
inline void pumpPluginWindows() {}
#endif
// The scale a plug-in should draw at in its window, for Instrument::openEditor(). Linux: the
// desktop's for X11 programs (Xft.dpi / 96: KDE on Wayland sets 139 at 145 % when they scale
// themselves, 96 when it scales them), read again each time. Elsewhere 0: the system's own.
#if defined(__linux__)
double pluginWindowScale();
#else
inline double pluginWindowScale() { return 0.0; }
#endif

}  // namespace tormix::desktop
