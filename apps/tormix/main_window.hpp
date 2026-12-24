// The app's main window: shows the App in it, keeps its place between runs, and keeps Tormix
// in the menu bar or tray while it is closed.
#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>

#include <SDL3/SDL.h>

namespace tormix::desktop {

class App;

// The window's place and size between runs (window.txt in the settings folder): its normal
// frame, and whether it was maximized or full screen.
struct WindowFrame {
  int x = 0, y = 0, w = 0, h = 0;
  bool maximized = false, fullscreen = false;
};

class MainWindow {
 public:
  struct Options {
    std::filesystem::path frameFile;
    std::filesystem::path screenshot;  // draws `frames` frames, writes the last there and ends
    int frames = 30;
    bool atLogin = false;  // the login started it: straight to the menu bar or tray, when it keeps running
  };
  MainWindow(SDL_Window* window, SDL_GLContext gl, App& app, Options options);
  ~MainWindow();
  MainWindow(const MainWindow&) = delete;
  MainWindow& operator=(const MainWindow&) = delete;

  void run();  // until Tormix quits

 private:
  void setUpTitleBar();
  void restoreFrame();
  void show();  // shown, or brought back from the taskbar and to the front
  void hide();
  void putAway();
  void close();  // its close button: put away while Tormix keeps running, else quit
  void quitUnlessBusy();
  void updateTray();
  void noteFrame();
  void saveFrame() const;
  void readEvents();
  void windowRequest();
  void showTitle();
  void drawFrame();
  void takeScreenshot(int w, int h);
  [[nodiscard]] bool drawn() const { return shown_ && !(SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED); }

  SDL_Window* window_;
  SDL_GLContext gl_;
  App& app_;
  Options options_;
  WindowFrame frame_;
  std::string title_;
  bool running_ = true, shown_ = false;
  bool tray_ = false;                       // its icon is there (platform_shell.hpp)
  bool openAsked_ = false, quitAsked_ = false;  // from the menu bar or tray
  bool placeFromKwin_ = false;              // KWin says where the window is, and puts it back there
  std::optional<std::chrono::steady_clock::time_point> trayBy_;  // no tray by then: the window is shown
  int framesDrawn_ = 0;
};

}  // namespace tormix::desktop
