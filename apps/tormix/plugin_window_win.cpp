// plugin_window.hpp on Windows: a plain top-level window (HWND) the plug-in's editor attaches
// to. Its messages arrive through SDL's event pump (SDL dispatches every message of the UI
// thread, these windows' too). Sizes are in pixels, as VST3 gives them on Windows.
#include "plugin_window.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>

namespace tormix::desktop {

struct PluginWindow {
  HWND hwnd = nullptr;
  std::function<void()> onClose;
  std::function<void(int, int)> onResize;
  bool resizable = false;
  std::function<void(double)> onScale;
  bool sizing = false;  // set while Tormix sizes it: no onResize for that
};

namespace {

constexpr const wchar_t* kClass = L"TormixPluginWindow";

DWORD styleFor(bool resizable) {
  return resizable ? WS_OVERLAPPEDWINDOW : (WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX));
}

SIZE outerSize(HWND hwnd, DWORD style, int width, int height);

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* w = reinterpret_cast<PluginWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_DPICHANGED: {
      // Moved to a screen of another scale. Windows suggests a window as large to the eye, but
      // the plug-in's picture is in pixels: keep its size, move the window where suggested
      // (the frame at the new scale), then tell the plug-in, which may ask for another size.
      const auto* suggested = reinterpret_cast<const RECT*>(lp);
      RECT client{};
      GetClientRect(hwnd, &client);
      const SIZE outer = outerSize(hwnd, w ? styleFor(w->resizable) : WS_OVERLAPPEDWINDOW, client.right, client.bottom);
      if (w) w->sizing = true;
      SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, outer.cx, outer.cy, SWP_NOZORDER | SWP_NOACTIVATE);
      if (w) w->sizing = false;
      if (w && w->onScale) w->onScale(HIWORD(wp) / 96.0);
      return 0;
    }
    case WM_CLOSE:
      // The user closed it: the owner detaches the plug-in while the window still exists, then
      // it goes. The PluginWindow itself stays until freePluginWindow().
      if (w) {
        if (w->onClose) w->onClose();
        w->hwnd = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      }
      DestroyWindow(hwnd);
      return 0;
    case WM_SIZE:
      if (w && !w->sizing && wp != SIZE_MINIMIZED && w->onResize) w->onResize(LOWORD(lp), HIWORD(lp));
      return 0;
    case WM_ERASEBKGND:
      return 1;  // the plug-in paints all of it
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void registerClass() {
  static const bool done = [] {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = windowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));  // Tormix's own (tormix.rc)
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kClass;
    return RegisterClassExW(&wc) != 0;
  }();
  (void)done;
}

// The window's outer size for a content (client) size, at the window's own DPI.
SIZE outerSize(HWND hwnd, DWORD style, int width, int height) {
  RECT r{0, 0, width, height};
  AdjustWindowRectExForDpi(&r, style, FALSE, 0, hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem());
  return {r.right - r.left, r.bottom - r.top};
}

}  // namespace

PluginWindow* openPluginWindow(const std::string& title, int width, int height, bool resizable,
                               std::function<void()> onClose, std::function<void(int, int)> onResize) {
  registerClass();
  auto* w = new PluginWindow{nullptr, std::move(onClose), std::move(onResize), resizable};
  const DWORD style = styleFor(resizable);
  const SIZE outer = outerSize(nullptr, style, width, height);
  w->hwnd = CreateWindowExW(0, kClass, std::filesystem::path(title).wstring().c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                            outer.cx, outer.cy, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!w->hwnd) {
    delete w;
    return nullptr;
  }
  SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
  ShowWindow(w->hwnd, SW_SHOWNORMAL);
  return w;
}

void* pluginWindowView(PluginWindow* w) { return w ? w->hwnd : nullptr; }

void onPluginWindowScale(PluginWindow* w, std::function<void(double)> onScale) {
  if (w) w->onScale = std::move(onScale);
}

void resizePluginWindow(PluginWindow* w, int width, int height) {
  if (!w || !w->hwnd) return;
  const SIZE outer = outerSize(w->hwnd, styleFor(w->resizable), width, height);
  w->sizing = true;
  SetWindowPos(w->hwnd, nullptr, 0, 0, outer.cx, outer.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  w->sizing = false;
}

void setPluginWindowResizable(PluginWindow* w, bool resizable) {
  if (!w || !w->hwnd || w->resizable == resizable) return;
  w->resizable = resizable;
  SetWindowLongPtrW(w->hwnd, GWL_STYLE, static_cast<LONG_PTR>(styleFor(resizable) | WS_VISIBLE));
  w->sizing = true;  // the frame changes, the content doesn't: no onResize for that
  SetWindowPos(w->hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  w->sizing = false;
}

void raisePluginWindow(PluginWindow* w) {
  if (!w || !w->hwnd) return;
  if (IsIconic(w->hwnd)) ShowWindow(w->hwnd, SW_RESTORE);
  SetForegroundWindow(w->hwnd);
}

void closePluginWindow(PluginWindow* w) {
  if (!w) return;
  if (w->hwnd) {
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
    DestroyWindow(w->hwnd);
  }
  delete w;
}

void freePluginWindow(PluginWindow* w) { delete w; }

// PrintWindow with PW_RENDERFULLCONTENT: what DWM composes for the window, so plug-ins that
// draw with the graphics card come out too.
std::vector<std::uint8_t> capturePluginWindow(PluginWindow* w, int& width, int& height) {
  width = height = 0;
  if (!w || !w->hwnd) return {};
  RECT r{};
  GetClientRect(w->hwnd, &r);
  const int cw = r.right - r.left, ch = r.bottom - r.top;
  if (cw <= 0 || ch <= 0) return {};
  HDC screen = GetDC(nullptr);
  HDC dc = CreateCompatibleDC(screen);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = cw;
  bi.bmiHeader.biHeight = -ch;  // top row first
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  std::vector<std::uint8_t> out;
  if (bmp && bits) {
    HGDIOBJ old = SelectObject(dc, bmp);
    if (PrintWindow(w->hwnd, dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT)) {
      GdiFlush();
      const auto* px = static_cast<const std::uint8_t*>(bits);
      out.resize(static_cast<std::size_t>(cw) * ch * 4);
      bool any = false;
      for (std::size_t i = 0; i < out.size(); i += 4) {
        out[i] = px[i + 2];  // BGRA -> RGBA
        out[i + 1] = px[i + 1];
        out[i + 2] = px[i];
        out[i + 3] = 255;
        any = any || px[i] || px[i + 1] || px[i + 2];
      }
      if (any) {
        width = cw;
        height = ch;
      } else {
        out.clear();  // all black: nothing drawn yet
      }
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
  }
  DeleteDC(dc);
  ReleaseDC(nullptr, screen);
  return out;
}

// capturePluginWindow already sees what the graphics card drew: the same, answered at once.
void captureWindowAsShown(PluginWindow* w, std::function<void(std::vector<std::uint8_t>, int, int)> done) {
  int cw = 0, ch = 0;
  auto px = capturePluginWindow(w, cw, ch);
  done(std::move(px), cw, ch);
}

}  // namespace tormix::desktop
