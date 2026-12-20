// plugin_window.hpp on Linux: a plain X11 window the plug-in's editor embeds into (VST3's
// kPlatformTypeX11EmbedWindowID). Linux plug-ins draw with X11 only; on a Wayland desktop this
// window lives in XWayland, beside Tormix's own (Wayland) window. Its events come through
// pumpPluginWindows(), from the main loop; the plug-in's own through its run loop
// (audio::runLoop). Sizes are in pixels, as VST3 gives them on Linux.
#include "plugin_window.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <string_view>
#include <vector>

namespace tormix::desktop {

struct PluginWindow {
  Window window = 0;
  std::function<void()> onClose;
  std::function<void(int, int)> onResize;
  bool resizable = false;
  int width = 0, height = 0;  // as last set or told
};

namespace {

// One connection for all of them, opened with the first.
Display* display() {
  static Display* d = XOpenDisplay(nullptr);
  return d;
}

std::vector<PluginWindow*>& windows() {
  static std::vector<PluginWindow*> all;
  return all;
}

Atom atom(const char* name) { return XInternAtom(display(), name, False); }

// Not resizable: the window manager offers no edges (min = max = its size).
void setSizeHints(PluginWindow* w) {
  XSizeHints* hints = XAllocSizeHints();
  if (!hints) return;
  if (!w->resizable) {
    hints->flags = PMinSize | PMaxSize;
    hints->min_width = hints->max_width = w->width;
    hints->min_height = hints->max_height = w->height;
  }
  XSetWMNormalHints(display(), w->window, hints);
  XFree(hints);
}

void forget(PluginWindow* w) { std::erase(windows(), w); }

}  // namespace

PluginWindow* openPluginWindow(const std::string& title, int width, int height, bool resizable,
                               std::function<void()> onClose, std::function<void(int, int)> onResize) {
  Display* d = display();
  if (!d) return nullptr;
  auto* w = new PluginWindow{0, std::move(onClose), std::move(onResize), resizable, std::max(width, 1), std::max(height, 1)};
  const int screen = DefaultScreen(d);
  w->window = XCreateSimpleWindow(d, RootWindow(d, screen), 0, 0, static_cast<unsigned>(w->width), static_cast<unsigned>(w->height), 0,
                                  BlackPixel(d, screen), BlackPixel(d, screen));
  if (!w->window) {
    delete w;
    return nullptr;
  }
  XStoreName(d, w->window, title.c_str());
  XChangeProperty(d, w->window, atom("_NET_WM_NAME"), atom("UTF8_STRING"), 8, PropModeReplace,
                  reinterpret_cast<const unsigned char*>(title.c_str()), static_cast<int>(title.size()));
  // Tormix's: the desktop groups it with Tormix and shows its icon.
  XClassHint klass{const_cast<char*>("tormix"), const_cast<char*>("Tormix")};
  XSetClassHint(d, w->window, &klass);
  const long pid = getpid();
  XChangeProperty(d, w->window, atom("_NET_WM_PID"), XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&pid), 1);
  Atom close = atom("WM_DELETE_WINDOW");
  XSetWMProtocols(d, w->window, &close, 1);
  setSizeHints(w);
  XSelectInput(d, w->window, StructureNotifyMask);
  XMapRaised(d, w->window);
  XFlush(d);
  windows().push_back(w);
  return w;
}

void* pluginWindowView(PluginWindow* w) {
  return w ? reinterpret_cast<void*>(static_cast<std::uintptr_t>(w->window)) : nullptr;
}

void onPluginWindowScale(PluginWindow*, std::function<void(double)>) {}  // X11 tells no scale changes

double pluginWindowScale() {
  Display* d = display();
  if (!d) return 1.0;
  // The root window's RESOURCE_MANAGER as it is now (XResourceManagerString() keeps the one
  // from when the connection opened): "Xft.dpi:\t139" among the lines.
  Atom type = 0;
  int format = 0;
  unsigned long count = 0, after = 0;
  unsigned char* data = nullptr;
  double scale = 1.0;
  if (XGetWindowProperty(d, DefaultRootWindow(d), XA_RESOURCE_MANAGER, 0, 1 << 16, False, XA_STRING, &type, &format,
                         &count, &after, &data) == Success && data) {
    const std::string_view all(reinterpret_cast<const char*>(data), count);
    if (const auto at = all.find("Xft.dpi:"); at != std::string_view::npos && (at == 0 || all[at - 1] == '\n')) {
      const auto value = all.substr(at + 8);
      const auto start = value.find_first_not_of(" \t");
      double dpi = 0;
      if (start != std::string_view::npos) {
        const auto rest = value.substr(start);
        std::from_chars(rest.data(), rest.data() + rest.size(), dpi);
      }
      if (dpi >= 48 && dpi <= 960) scale = dpi / 96.0;
    }
    XFree(data);
  }
  return scale;
}

void resizePluginWindow(PluginWindow* w, int width, int height) {
  if (!w || !w->window || width <= 0 || height <= 0) return;
  w->width = width;
  w->height = height;
  setSizeHints(w);
  XResizeWindow(display(), w->window, static_cast<unsigned>(width), static_cast<unsigned>(height));
  XFlush(display());
}

void setPluginWindowResizable(PluginWindow* w, bool resizable) {
  if (!w || !w->window) return;
  w->resizable = resizable;
  setSizeHints(w);
  XFlush(display());
}

void raisePluginWindow(PluginWindow* w) {
  if (!w || !w->window) return;
  Display* d = display();
  // Asked of the window manager (_NET_ACTIVE_WINDOW): XRaiseWindow alone doesn't focus it.
  XEvent e{};
  e.xclient.type = ClientMessage;
  e.xclient.window = w->window;
  e.xclient.message_type = atom("_NET_ACTIVE_WINDOW");
  e.xclient.format = 32;
  e.xclient.data.l[0] = 1;  // from an application
  e.xclient.data.l[1] = CurrentTime;
  XSendEvent(d, DefaultRootWindow(d), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
  XMapRaised(d, w->window);
  XFlush(d);
}

void closePluginWindow(PluginWindow* w) {
  if (!w) return;
  forget(w);
  if (w->window) {
    XDestroyWindow(display(), w->window);
    XFlush(display());
  }
  delete w;
}

void freePluginWindow(PluginWindow* w) {
  forget(w);
  delete w;
}

void pumpPluginWindows() {
  Display* d = display();
  if (!d || windows().empty()) return;
  while (XPending(d) > 0) {
    XEvent e;
    XNextEvent(d, &e);
    const auto& all = windows();
    auto it = std::ranges::find_if(all, [&](const PluginWindow* w) { return w->window == e.xany.window; });
    if (it == all.end()) continue;
    PluginWindow* w = *it;
    if (e.type == ClientMessage && static_cast<Atom>(e.xclient.data.l[0]) == atom("WM_DELETE_WINDOW")) {
      // The user closed it: the owner detaches the plug-in while the window still exists, then
      // it goes. The PluginWindow itself stays until freePluginWindow().
      const Window gone = w->window;
      if (w->onClose) w->onClose();
      w->window = 0;
      XDestroyWindow(d, gone);
      XFlush(d);
    } else if (e.type == ConfigureNotify && (e.xconfigure.width != w->width || e.xconfigure.height != w->height)) {
      w->width = e.xconfigure.width;
      w->height = e.xconfigure.height;
      if (w->resizable && w->onResize) w->onResize(w->width, w->height);
    }
  }
}

namespace {

// An X error during a capture fails that capture: XGetImage answers BadMatch when part of the
// window is off the screen, and Xlib's default handler would end Tormix. Main thread only.
int captureError = 0;
int onCaptureError(Display*, XErrorEvent* e) {
  captureError = e->error_code;
  return 0;
}

}  // namespace

// What the window holds now, the plug-in's drawing included where X still has it (a plug-in
// that draws with OpenGL may come out black: then nothing).
std::vector<std::uint8_t> capturePluginWindow(PluginWindow* w, int& width, int& height) {
  width = height = 0;
  if (!w || !w->window) return {};
  Display* d = display();
  XWindowAttributes a{};
  if (!XGetWindowAttributes(d, w->window, &a) || a.map_state != IsViewable || a.width <= 0 || a.height <= 0) return {};
  XSync(d, False);  // errors from before aren't this capture's
  captureError = 0;
  auto* const previous = XSetErrorHandler(onCaptureError);
  XImage* image = XGetImage(d, w->window, 0, 0, static_cast<unsigned>(a.width), static_cast<unsigned>(a.height), AllPlanes, ZPixmap);
  XSync(d, False);
  XSetErrorHandler(previous);
  if (captureError != 0) {
    if (image) XDestroyImage(image);
    return {};
  }
  if (!image) return {};
  std::vector<std::uint8_t> out(static_cast<std::size_t>(a.width) * static_cast<std::size_t>(a.height) * 4);
  bool any = false;
  for (int y = 0; y < a.height; ++y)
    for (int x = 0; x < a.width; ++x) {
      const unsigned long px = XGetPixel(image, x, y);
      auto* o = &out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(a.width) + static_cast<std::size_t>(x)) * 4];
      o[0] = static_cast<std::uint8_t>((px >> 16) & 0xFF);
      o[1] = static_cast<std::uint8_t>((px >> 8) & 0xFF);
      o[2] = static_cast<std::uint8_t>(px & 0xFF);
      o[3] = 255;
      any = any || (px & 0xFFFFFF) != 0;
    }
  XDestroyImage(image);
  if (!any) return {};  // all black: nothing drawn yet, or drawn where X can't see
  width = a.width;
  height = a.height;
  return out;
}

void captureWindowAsShown(PluginWindow* w, std::function<void(std::vector<std::uint8_t>, int, int)> done) {
  int cw = 0, ch = 0;
  auto px = capturePluginWindow(w, cw, ch);
  done(std::move(px), cw, ch);
}

}  // namespace tormix::desktop
