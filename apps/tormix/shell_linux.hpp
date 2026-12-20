#pragma once
// The parts of the Linux shell (platform_shell.hpp) that its files share; inside the app only.
//   shell_linux.cpp          the entry points: the title bar, the file manager, notifications,
//                            one Tormix at a time, autostart
//   bus_service_linux.cpp    the session bus connections and the thread they live on (Service)
//   tray_linux.cpp           the tray: a StatusNotifierItem and its menu
//   portal_dialog_linux.cpp  the save and folder dialogs: the desktop portal's, or SDL's
//   window_place_linux.cpp   KDE on Wayland: the window's place, through a KWin script
// Everything with sd-bus happens on Service's thread; what the bus hears for the app runs on
// the main thread through SDL (onMain).

#include <systemd/sd-bus.h>

#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace tormix::desktop {

inline constexpr const char* kAppPath = "/io/github/triangulatedas/Tormix";  // kAppId as a path
inline constexpr const char* kWindowInterface = "io.github.triangulatedas.Tormix.Window";

// Runs `f` on the main thread (while SDL pumps events), not waiting for it.
void onMain(std::function<void()> f);
// Starts a program with these arguments (no shell in between) and doesn't wait for it; the bus
// thread collects it when it ends, so it never stays behind as a zombie.
void launch(const std::vector<std::string>& args);

// The session bus connections and what they serve, on a thread of their own; other threads post
// work to it.
struct Service {
  static Service& get();

  // Runs `f` on the bus thread.
  void post(std::function<void()> f);
  // Runs `f` on the bus thread and waits for its answer. Never from the bus thread itself.
  template <class F>
  auto call(F f) -> decltype(f()) {
    std::promise<decltype(f())> answer;
    auto future = answer.get_future();
    post([&] { answer.set_value(f()); });
    return future.get();
  }
  // Calls the app's callback on the main thread (from the bus thread).
  void runOnMain(std::function<void()> Service::* which);

  Service(const Service&) = delete;
  Service& operator=(const Service&) = delete;

  std::mutex mutex;  // queue, children and the app's callbacks
  std::function<void()> reopen, trayOpen, trayQuit;
  std::function<void(int, int)> windowMoved;
  // The desktop's go-ahead to bring the window forward (xdg-activation), for the click that asked
  // for it: kept until raiseWindow() spends it.
  std::string activationToken;

  // The bus thread's only.
  sd_bus* bus = nullptr;      // the name, notifications, the file manager, KWin
  sd_bus* trayBus = nullptr;  // the tray icon's own connection
  std::vector<std::uint8_t> trayArgb;
  int traySize = 0;
  std::map<std::string, std::uint32_t> notificationByTag;
  std::set<std::uint32_t> notifications;  // ours, for their clicks

 private:
  friend void launch(const std::vector<std::string>& args);
  Service();
  ~Service();
  void run(std::stop_token stop);
  void wakeUp();

  int wake_ = -1;  // an eventfd: work queued, a child to watch, or stop
  std::vector<std::function<void()>> queue_;
  std::vector<int> children_;  // pidfds of programs launch() started, collected when they end
  std::jthread thread_;        // last: starts once the rest is in place
};

// A method handler that answers with nothing: for the methods Tormix takes and has no use for.
inline int nothing(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, ""); }

// The tray icon on its own bus connection (the bus thread); false when the desktop has no tray.
bool showTrayOnBus(Service* s, std::vector<std::uint8_t> argb, int size);

}  // namespace tormix::desktop
