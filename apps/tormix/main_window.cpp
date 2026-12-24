#include "main_window.hpp"

#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <print>
#include <string_view>
#include <utility>

#include <SDL3/SDL_opengl.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include "tormix/audio/instrument.hpp"
#include "tormix/platform/files.hpp"
#include "app.hpp"
#include "logo.hpp"
#include "platform_shell.hpp"
#include "plugin_window.hpp"
#include "screenshot.hpp"

namespace tormix::desktop {

namespace {

// Started by the login there may be no tray yet: the desktop brings it up at the same time.
// Without one after a while the window comes up, or Tormix couldn't be reached at all.
constexpr auto kWaitForTray = std::chrono::seconds(25);

bool onWayland() {
  const char* driver = SDL_GetCurrentVideoDriver();
  return driver && std::string_view(driver) == "wayland";
}

std::optional<WindowFrame> loadWindowFrame(const std::filesystem::path& file) {
  std::ifstream in(file);
  WindowFrame f;
  int max = 0, full = 0;
  if (!(in >> f.x >> f.y >> f.w >> f.h >> max >> full) || f.w < 400 || f.h < 300) return std::nullopt;
  f.maximized = max != 0;
  f.fullscreen = full != 0;
  // Only where a screen is now (a display unplugged since: the default place).
  int n = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&n);
  bool onScreen = false;
  const SDL_Rect r{f.x, f.y, f.w, f.h};
  for (int i = 0; i < n && !onScreen; ++i) {
    SDL_Rect b{};
    SDL_Rect cut{};
    if (SDL_GetDisplayUsableBounds(displays[i], &b) && SDL_GetRectIntersection(&r, &b, &cut)) onScreen = cut.w >= 100 && cut.h >= 50;
  }
  SDL_free(displays);
  if (!onScreen) return std::nullopt;
  return f;
}

// A window without a system frame (kOwnWindowButtons): its edges and corners resize it, except
// maximised or in full screen. `p` in window coordinates.
[[maybe_unused]] SDL_HitTestResult resizeEdgeAt(SDL_Window* w, const SDL_Point& p) {  // unused on macOS
  if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) return SDL_HITTEST_NORMAL;
  int ww = 0, wh = 0;
  SDL_GetWindowSize(w, &ww, &wh);
  const float scale = SDL_GetWindowDisplayScale(w) > 0 ? SDL_GetWindowDisplayScale(w) : 1.0f;
  const int edge = static_cast<int>(6.0f * scale), corner = static_cast<int>(14.0f * scale);
  const bool left = p.x < edge, right = p.x >= ww - edge, top = p.y < edge, bottom = p.y >= wh - edge;
  const bool nearLeft = p.x < corner, nearRight = p.x >= ww - corner;
  const bool nearTop = p.y < corner, nearBottom = p.y >= wh - corner;
  if ((top && nearLeft) || (left && nearTop)) return SDL_HITTEST_RESIZE_TOPLEFT;
  if ((top && nearRight) || (right && nearTop)) return SDL_HITTEST_RESIZE_TOPRIGHT;
  if ((bottom && nearLeft) || (left && nearBottom)) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
  if ((bottom && nearRight) || (right && nearBottom)) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
  if (top) return SDL_HITTEST_RESIZE_TOP;
  if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
  if (left) return SDL_HITTEST_RESIZE_LEFT;
  if (right) return SDL_HITTEST_RESIZE_RIGHT;
  return SDL_HITTEST_NORMAL;
}

void saveWindowFrame(const std::filesystem::path& file, const WindowFrame& f) {
  if (f.w < 400 || f.h < 300) return;
  (void)platform::writeFileAtomic(file, std::format("{} {} {} {} {} {}\n", f.x, f.y, f.w, f.h, f.maximized ? 1 : 0, f.fullscreen ? 1 : 0));
}
// A button the app saw go down but never come up (its release went to a window drag, or
// happened outside): let go of it, or every later click on a control is ignored.
void releaseLostButtons() {
  auto& imio = ImGui::GetIO();
  const SDL_MouseButtonFlags real = SDL_GetGlobalMouseState(nullptr, nullptr);
  constexpr std::array<SDL_MouseButtonFlags, 3> kMask{SDL_BUTTON_LMASK, SDL_BUTTON_RMASK, SDL_BUTTON_MMASK};
  for (int b = 0; b < 3; ++b)
    if (imio.MouseDown[b] && !(real & kMask[static_cast<std::size_t>(b)])) imio.AddMouseButtonEvent(b, false);
}

}  // namespace

MainWindow::MainWindow(SDL_Window* window, SDL_GLContext gl, App& app, Options options)
    : window_(window), gl_(gl), app_(app), options_(std::move(options)) {
  routeAboutMenu([this] { app_.openAbout(); });
  setUpTitleBar();
  onReopen([this] { openAsked_ = true; });
  restoreFrame();
}

MainWindow::~MainWindow() {
  saveFrame();
#if defined(__linux__)
  if (placeFromKwin_) forgetWindowPlace();
#endif
  if (tray_) hideTrayIcon();
  onReopen({});
  routeAboutMenu({});  // the app goes away after this
  SDL_SetWindowHitTest(window_, nullptr, nullptr);
  systemMaximizeButton(window_, {}, {}, {});
}

void MainWindow::setUpTitleBar() {
  // No system title bar: the toolbar is the top of the window. Dragging an empty part of it
  // moves the window; double-clicking does what a title bar does (macOS: System Settings;
  // Windows does it itself). Off the Mac the window has no frame: its edges resize it.
  useCustomTitleBar(window_);
  SDL_SetWindowHitTest(
      window_,
      [](SDL_Window* w, const SDL_Point* p, void* data) -> SDL_HitTestResult {
        const auto* a = static_cast<const App*>(data);
        if constexpr (kOwnWindowButtons) {
          if (const auto edge = resizeEdgeAt(w, *p); edge != SDL_HITTEST_NORMAL) return edge;
        }
        if (!a->titleBarAt(static_cast<float>(p->x), static_cast<float>(p->y))) return SDL_HITTEST_NORMAL;
        if (isDoubleClick()) {
          titleBarDoubleClick(w);
          return SDL_HITTEST_NORMAL;
        }
        return SDL_HITTEST_DRAGGABLE;
      },
      &app_);
  if constexpr (kOwnWindowButtons) {
    systemMaximizeButton(
        window_, [this](float x, float y) { return app_.maximizeButtonAt(x, y); },
        [this](int state) { app_.setMaximizeButtonState(state); }, [this] { titleBarDoubleClick(window_); });
  }
}

// Where the window was last time (not for screenshots: those keep the default size), shown or
// (started by the login) put away.
void MainWindow::restoreFrame() {
  const bool startHidden = app_.keepRunning() && options_.screenshot.empty() && options_.atLogin;
  const bool keepFrame = options_.screenshot.empty();
  SDL_GetWindowPosition(window_, &frame_.x, &frame_.y);
  SDL_GetWindowSize(window_, &frame_.w, &frame_.h);
  const auto saved = keepFrame ? loadWindowFrame(options_.frameFile) : std::nullopt;
  if (saved) {
    frame_ = *saved;
    SDL_SetWindowSize(window_, frame_.w, frame_.h);
    SDL_SetWindowPosition(window_, frame_.x, frame_.y);
  }
  // Wayland tells no program where its window is: on KDE KWin does (keepWindowPlace), and
  // puts it back there when it is shown.
#if defined(__linux__)
  if (keepFrame && onWayland()) {
    std::optional<std::pair<int, int>> at;
    if (saved && (saved->x != 0 || saved->y != 0)) at = std::pair{saved->x, saved->y};  // 0,0: from before, unknown
    placeFromKwin_ = keepWindowPlace(at, [this](int x, int y) {
      if (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) return;
      frame_.x = x;
      frame_.y = y;
    });
  }
#endif
  if (startHidden) {
    trayBy_ = std::chrono::steady_clock::now() + kWaitForTray;
    hide();
  } else {
    show();
  }
  if (saved && saved->maximized) SDL_MaximizeWindow(window_);
  if (saved && saved->fullscreen) SDL_SetWindowFullscreen(window_, true);
}

void MainWindow::show() {
#if defined(__linux__)
  raiseWindow(window_);
#else
  SDL_ShowWindow(window_);
  if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
  SDL_RaiseWindow(window_);
#endif
  showInDock(true);
  shown_ = true;
}

void MainWindow::hide() {
  SDL_HideWindow(window_);
  showInDock(false);
  shown_ = false;
}

// Closed while Tormix keeps running in the tray: hidden. Where a hidden window comes back
// wherever the desktop puts it (Wayland without KWin's help: GNOME centers it), minimized
// instead, which keeps its place and size; the tray's "Open Tormix" brings it back either way.
void MainWindow::putAway() {
  if (onWayland() && !placeFromKwin_) SDL_MinimizeWindow(window_);
  else hide();
}

void MainWindow::close() {
  if (app_.keepRunning() && tray_) putAway();
  else quitUnlessBusy();
}

void MainWindow::quitUnlessBusy() {
  if (app_.mayQuit()) running_ = false;
  else show();  // it asks in the window
}

// The tray icon while Tormix keeps running with its window closed (platform_shell.hpp).
void MainWindow::updateTray() {
  if (app_.keepRunning() == tray_) return;
  if (tray_) {
    hideTrayIcon();
    tray_ = false;
    return;
  }
  constexpr int kTrayPx = 64;  // drawn at 22 points in the Mac's menu bar
  tray_ = showTrayIcon(logoPixels(kTrayPx, false), kTrayPx, [this] { openAsked_ = true; }, [this] { quitAsked_ = true; });
}

// The normal frame follows the window while it is neither maximized nor full screen.
void MainWindow::noteFrame() {
  const auto flags = SDL_GetWindowFlags(window_);
  frame_.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
  frame_.fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
  if (frame_.maximized || frame_.fullscreen || (flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))) return;
  if (!placeFromKwin_) SDL_GetWindowPosition(window_, &frame_.x, &frame_.y);
  SDL_GetWindowSize(window_, &frame_.w, &frame_.h);
}

void MainWindow::saveFrame() const {
  if (options_.screenshot.empty()) saveWindowFrame(options_.frameFile, frame_);
}

void MainWindow::readEvents() {
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_QUIT) quitUnlessBusy();
    if (e.window.windowID != SDL_GetWindowID(window_)) continue;
    switch (e.type) {
      case SDL_EVENT_WINDOW_MOVED:
      case SDL_EVENT_WINDOW_RESIZED:
      case SDL_EVENT_WINDOW_MAXIMIZED:
      case SDL_EVENT_WINDOW_RESTORED:
      case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
      case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: noteFrame(); break;
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        saveFrame();
        close();
        break;
      default: break;
    }
  }
}

// What the app asked of its window (a shortcut, a controller, the window's own buttons).
void MainWindow::windowRequest() {
  using WindowRequest = App::WindowRequest;
  switch (app_.takeWindowRequest()) {
    case WindowRequest::FullScreen:
      SDL_SetWindowFullscreen(window_, (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) == 0);
      break;
    case WindowRequest::Close:  // as the window's close button
      close();
      break;
    case WindowRequest::Minimize: SDL_MinimizeWindow(window_); break;
    case WindowRequest::Maximize:
      if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window_);
      else SDL_MaximizeWindow(window_);
      break;
    case WindowRequest::None: break;
  }
}

void MainWindow::showTitle() {
  auto title = app_.windowTitle();
  if (title == title_) return;
  title_ = std::move(title);
  SDL_SetWindowTitle(window_, title_.c_str());
}

void MainWindow::drawFrame() {
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplSDL3_NewFrame();
  ImGui::NewFrame();
  // The window buttons sit in the toolbar's first row; the toolbar starts after them.
  app_.toolbarBand().leadingInset = placeWindowButtons(window_, app_.toolbarBand().rowBottom);
  if constexpr (kOwnWindowButtons) {
    const auto flags = SDL_GetWindowFlags(window_);
    app_.setWindowButtons((flags & SDL_WINDOW_FULLSCREEN) == 0, (flags & SDL_WINDOW_MAXIMIZED) != 0);
  }
  app_.draw();
  ImGui::Render();

#ifdef TORMIX_HAS_PLUGIN_WINDOWS
  // A plug-in window that draws with OpenGL (CS-80 V4) makes its own context current on this
  // thread and leaves it so; SDL doesn't notice (it skips a MakeCurrent it thinks is done), and
  // the window would show its last frame for good. Make ours current again, for real.
  SDL_GL_MakeCurrent(window_, nullptr);
  SDL_GL_MakeCurrent(window_, gl_);
#endif
  int fbW = 0, fbH = 0;
  SDL_GetWindowSizeInPixels(window_, &fbW, &fbH);
  glViewport(0, 0, fbW, fbH);
  glClearColor(0.08f, 0.08f, 0.09f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  if (!options_.screenshot.empty() && ++framesDrawn_ >= options_.frames) takeScreenshot(fbW, fbH);
  SDL_GL_SwapWindow(window_);
}

void MainWindow::takeScreenshot(int w, int h) {
  if (auto r = writeFramebufferPng(options_.screenshot, w, h); !r) std::println(stderr, "screenshot failed: {}", r.error());
  else std::println("wrote {} ({}x{})", options_.screenshot.string(), w, h);
  running_ = false;
}

void MainWindow::run() {
  while (running_) {
    updateTray();
    if (tray_ || shown_) trayBy_.reset();
    if (trayBy_ && std::chrono::steady_clock::now() >= *trayBy_) show();
#if defined(__linux__)
    // Plug-in windows and the plug-ins' own descriptors and timers: Linux has no system loop
    // for them, this is it (plugin_window.hpp, audio::runLoop).
    pumpPluginWindows();
    audio::runLoop(0);
#endif
    readEvents();
    if (std::exchange(quitAsked_, false)) quitUnlessBusy();
    if (app_.takeQuit()) running_ = false;
    releaseLostButtons();
    if (std::exchange(openAsked_, false)) show();  // opened again
    app_.update();
    if (!drawn()) {  // closed, or in the Dock: the rest goes on, at about 100 updates a second
      SDL_Delay(10);
      continue;
    }
    windowRequest();
    showTitle();
    drawFrame();
  }
}

}  // namespace tormix::desktop
