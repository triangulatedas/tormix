// platform_shell.hpp on Linux (TriOS: KDE Plasma on Wayland, docs/PORT_PLAN.md).
//
// Most of it goes over the session's D-Bus, through sd-bus:
//   - one Tormix at a time: the bus name kAppId; a second start calls the first one's
//     org.freedesktop.Application.Activate and exits;
//   - the tray: Tormix's own StatusNotifierItem with a com.canonical.dbusmenu menu, on a bus
//     connection of its own (closing it takes the icon away);
//   - notifications (org.freedesktop.Notifications); a click opens the window;
//   - the file manager (org.freedesktop.FileManager1: Dolphin selects the file);
//   - the save and folder dialogs: the desktop portal's FileChooser, called directly (SDL 3.2
//     doesn't pass it the suggested file name); SDL's dialogs when there is no portal.
// The bus connections live on a thread of their own (Service); what they hear for the app
// (Activate, the tray's menu, a notification clicked) runs on the main thread through SDL.
//   - KDE on Wayland: where the window is, through a KWin script (Wayland lets no program
//     place its own window: KWin centred it each time it was shown);
// Not over the bus: the autostart folder (the installed Tormix takes over an entry a build in
// the source folder made), the freedesktop Trash (libplatform).
#include "platform_shell.hpp"

#include <SDL3/SDL.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "logo.hpp"
#include "screenshot.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/freedesktop.hpp"
#include "tormix/platform/paths.hpp"

extern char** environ;

namespace tormix::desktop {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kAtLogin = "--at-login";
constexpr const char* kAppPath = "/io/github/triangulatedas/Tormix";  // kAppId as a path
constexpr const char* kItemPath = "/StatusNotifierItem";
constexpr const char* kMenuPath = "/MenuBar";

// ---------- small things ----------

// Starts a program with these arguments (no shell in between) and doesn't wait for it; a
// thread of its own collects it when it ends, so it never stays behind as a zombie.
void launch(const std::vector<std::string>& args) {
  if (args.empty()) return;
  std::vector<char*> argv;
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = 0;
  if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) return;
  std::thread([pid] { waitpid(pid, nullptr, 0); }).detach();
}

// Runs `f` on the main thread (while SDL pumps events), not waiting for it.
void onMain(std::function<void()> f) {
  if (!f) return;
  auto* heap = new std::function<void()>(std::move(f));
  const auto run = [](void* data) {
    auto* fn = static_cast<std::function<void()>*>(data);
    (*fn)();
    delete fn;
  };
  if (!SDL_RunOnMainThread(run, heap, false)) delete heap;
}

std::uint64_t monotonicUs() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000u + static_cast<std::uint64_t>(ts.tv_nsec) / 1000u;
}

// The icon notifications show: written once next to the settings.
std::string notificationIcon() {
  static const std::string path = [] {
    const auto file = platform::prefDir() / "Tormix.png";
    std::error_code ec;
    if (fs::exists(file, ec)) return file.string();
    fs::create_directories(file.parent_path(), ec);
    constexpr int kPx = 256;
    return writePng(file, kPx, kPx, logoPixels(kPx, true)) ? file.string() : std::string();
  }();
  return path;
}

// The window a dialog belongs to, as the portal names it ("wayland:<handle>", "x11:<hex>").
std::string portalParent(SDL_Window* window) {
  if (!window) return {};
  const SDL_PropertiesID props = SDL_GetWindowProperties(window);
  if (const char* h = SDL_GetStringProperty(props, SDL_PROP_WINDOW_WAYLAND_XDG_TOPLEVEL_EXPORT_HANDLE_STRING, nullptr))
    return std::string("wayland:") + h;
  if (const auto xid = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0); xid != 0)
    return std::format("x11:{:x}", static_cast<std::uint64_t>(xid));
  return {};
}

SDL_Window* focusedWindow() { return SDL_GetKeyboardFocus() ? SDL_GetKeyboardFocus() : SDL_GetMouseFocus(); }

// What the mouse did while a dialog was up was for the dialog, not for Tormix's window.
void forgetMouse() { SDL_FlushEvents(SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_WHEEL); }

// ---------- the bus thread ----------

// The session bus connections and what they serve. Everything with sd-bus happens on its
// thread; other threads post work to it.
struct Service {
  static Service& get() {
    static Service s;
    return s;
  }

  // Runs `f` on the bus thread.
  void post(std::function<void()> f) {
    {
      std::lock_guard lock(mutex);
      queue.push_back(std::move(f));
    }
    const std::uint64_t one = 1;
    (void)!write(wake, &one, sizeof one);
  }
  // Runs `f` on the bus thread and waits for its answer. Never from the bus thread itself.
  template <class F>
  auto call(F f) -> decltype(f()) {
    std::promise<decltype(f())> answer;
    auto future = answer.get_future();
    post([&] { answer.set_value(f()); });
    return future.get();
  }

  // Calls the app's callback on the main thread (from the bus thread).
  void runOnMain(std::function<void()> Service::* which) {
    std::lock_guard lock(mutex);
    onMain(this->*which);
  }

  Service(const Service&) = delete;
  Service& operator=(const Service&) = delete;

  int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  std::atomic<bool> stop = false;
  std::mutex mutex;  // queue and the app's callbacks
  std::vector<std::function<void()>> queue;
  std::function<void()> reopen, trayOpen, trayQuit;
  std::function<void(int, int)> windowMoved;

  // The bus thread's only.
  sd_bus* bus = nullptr;      // the name, notifications, the file manager
  sd_bus* trayBus = nullptr;  // the tray icon's own connection
  std::vector<std::uint8_t> trayArgb;
  int traySize = 0;
  std::map<std::string, std::uint32_t> notificationByTag;
  std::set<std::uint32_t> notifications;  // ours, for their clicks

  std::thread thread;  // last: starts once the rest is in place

 private:
  Service() : thread([this] { run(); }) {}
  ~Service() {
    stop = true;
    post([] {});
    if (thread.joinable()) thread.join();
    if (wake >= 0) close(wake);
  }
  void run();
};

int appActivate(sd_bus_message* m, void* self, sd_bus_error*) {
  static_cast<Service*>(self)->runOnMain(&Service::reopen);
  return sd_bus_reply_method_return(m, "");
}
int nothing(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, ""); }

// KWin's script (keepWindowPlace): the window's place, "x,y" in the desktop's coordinates.
int windowMovedCall(sd_bus_message* m, void* self, sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  const char* at = nullptr;
  if (sd_bus_message_read(m, "s", &at) >= 0 && at) {
    const std::string_view text = at;
    const auto comma = text.find(',');
    int x = 0, y = 0;
    if (comma != std::string_view::npos && std::from_chars(text.data(), text.data() + comma, x).ec == std::errc{} &&
        std::from_chars(text.data() + comma + 1, text.data() + text.size(), y).ec == std::errc{}) {
      // Asked for again on the main thread: forgetWindowPlace() may have come in between.
      onMain([s, x, y] {
        std::function<void(int, int)> f;
        {
          std::lock_guard lock(s->mutex);
          f = s->windowMoved;
        }
        if (f) f(x, y);
      });
    }
  }
  return sd_bus_reply_method_return(m, "");
}

constexpr const char* kWindowInterface = "io.github.triangulatedas.Tormix.Window";
const sd_bus_vtable kWindowVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Moved", "s", "", windowMovedCall, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

// org.freedesktop.Application: what a second Tormix (or the desktop) calls to show this one.
const sd_bus_vtable kAppVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Activate", "a{sv}", "", appActivate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Open", "asa{sv}", "", appActivate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ActivateAction", "sava{sv}", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

// A notification's default action (clicked): the window, for one of ours.
int actionInvoked(sd_bus_message* m, void* self, sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  std::uint32_t id = 0;
  const char* action = nullptr;
  if (sd_bus_message_read(m, "us", &id, &action) < 0) return 0;
  if (s->notifications.contains(id)) s->runOnMain(&Service::reopen);
  return 0;
}

void Service::run() {
  if (sd_bus_open_user(&bus) < 0) bus = nullptr;
  if (bus) {
    sd_bus_match_signal(bus, nullptr, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                        "org.freedesktop.Notifications", "ActionInvoked", actionInvoked, this);
  }
  while (!stop) {
    std::vector<std::function<void()>> work;
    {
      std::lock_guard lock(mutex);
      work.swap(queue);
    }
    for (auto& f : work) f();
    std::vector<pollfd> fds{{wake, POLLIN, 0}};
    std::uint64_t until = UINT64_MAX;
    for (sd_bus** b : {&bus, &trayBus}) {
      if (!*b) continue;
      int r = 0;
      while ((r = sd_bus_process(*b, nullptr)) > 0) {}
      // A broken connection (the session bus went away): its fd would poll as hung up at once,
      // round after round. Without it the features that use it do without; the tray's is
      // opened again when the tray is next asked for.
      if (r < 0) {
        *b = sd_bus_close_unref(*b);
        continue;
      }
      fds.push_back({sd_bus_get_fd(*b), static_cast<short>(sd_bus_get_events(*b)), 0});
      std::uint64_t t = UINT64_MAX;
      if (sd_bus_get_timeout(*b, &t) >= 0) until = std::min(until, t);
    }
    int ms = -1;
    if (until != UINT64_MAX) {
      const auto now = monotonicUs();
      ms = until <= now ? 0 : static_cast<int>(std::min<std::uint64_t>((until - now + 999) / 1000, 60'000));
    }
    if (poll(fds.data(), fds.size(), ms) > 0 && (fds[0].revents & POLLIN)) {
      std::uint64_t n = 0;
      (void)!read(wake, &n, sizeof n);
    }
  }
  sd_bus_flush_close_unref(trayBus);
  sd_bus_flush_close_unref(bus);
}

// ---------- the tray: a StatusNotifierItem and its menu ----------

int itemProperty(sd_bus*, const char*, const char*, const char* property, sd_bus_message* reply, void* self,
                 sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  const std::string_view p = property;
  if (p == "Category") return sd_bus_message_append(reply, "s", "ApplicationStatus");
  if (p == "Id") return sd_bus_message_append(reply, "s", "tormix");
  if (p == "Title") return sd_bus_message_append(reply, "s", "Tormix");
  if (p == "Status") return sd_bus_message_append(reply, "s", "Active");
  if (p == "WindowId") return sd_bus_message_append(reply, "i", 0);
  if (p == "IconName") return sd_bus_message_append(reply, "s", "");
  if (p == "ItemIsMenu") return sd_bus_message_append(reply, "b", 0);
  if (p == "Menu") return sd_bus_message_append(reply, "o", kMenuPath);
  if (p == "ToolTip") return sd_bus_message_append(reply, "(sa(iiay)ss)", "", 0, "Tormix", "");
  if (p == "IconPixmap") {
    // One picture: width, height, ARGB32 in network byte order.
    int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r >= 0) r = sd_bus_message_open_container(reply, 'r', "iiay");
    if (r >= 0) r = sd_bus_message_append(reply, "ii", s->traySize, s->traySize);
    if (r >= 0) r = sd_bus_message_append_array(reply, 'y', s->trayArgb.data(), s->trayArgb.size());
    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_message_close_container(reply);
    return r;
  }
  return -ENOENT;
}

int itemActivate(sd_bus_message* m, void* self, sd_bus_error*) {
  static_cast<Service*>(self)->runOnMain(&Service::trayOpen);
  return sd_bus_reply_method_return(m, "");
}

const sd_bus_vtable kItemVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("WindowId", "i", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ItemIsMenu", "b", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", itemProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Activate", "ii", "", itemActivate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", itemActivate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ContextMenu", "ii", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll", "is", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NewIcon", "", 0),
    SD_BUS_SIGNAL("NewTitle", "", 0),
    SD_BUS_SIGNAL("NewToolTip", "", 0),
    SD_BUS_SIGNAL("NewStatus", "s", 0),
    SD_BUS_VTABLE_END,
};

// The menu: 0 is its root; 1 "Open Tormix", 2 a line, 3 "Quit Tormix".
constexpr int kMenuOpen = 1, kMenuLine = 2, kMenuQuit = 3;

int appendMenuProps(sd_bus_message* m, int id) {
  switch (id) {
    case 0: return sd_bus_message_append(m, "a{sv}", 1, "children-display", "s", "submenu");
    case kMenuOpen: return sd_bus_message_append(m, "a{sv}", 1, "label", "s", "Open Tormix");
    case kMenuLine: return sd_bus_message_append(m, "a{sv}", 1, "type", "s", "separator");
    case kMenuQuit: return sd_bus_message_append(m, "a{sv}", 1, "label", "s", "Quit Tormix");
    default: return -ENOENT;
  }
}

// One item as (ia{sv}av); the root with its three children when `children`.
int appendMenuItem(sd_bus_message* m, int id, bool children) {
  int r = sd_bus_message_open_container(m, 'r', "ia{sv}av");
  if (r >= 0) r = sd_bus_message_append(m, "i", id);
  if (r >= 0) r = appendMenuProps(m, id);
  if (r >= 0) r = sd_bus_message_open_container(m, 'a', "v");
  if (children && id == 0)
    for (const int child : {kMenuOpen, kMenuLine, kMenuQuit}) {
      if (r >= 0) r = sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
      if (r >= 0) r = appendMenuItem(m, child, false);
      if (r >= 0) r = sd_bus_message_close_container(m);
    }
  if (r >= 0) r = sd_bus_message_close_container(m);
  if (r >= 0) r = sd_bus_message_close_container(m);
  return r;
}

int menuGetLayout(sd_bus_message* m, void*, sd_bus_error*) {
  int parent = 0, depth = 0;
  if (int r = sd_bus_message_read(m, "ii", &parent, &depth); r < 0) return r;
  if (parent < 0 || parent > kMenuQuit) return -ENOENT;
  sd_bus_message* reply = nullptr;
  int r = sd_bus_message_new_method_return(m, &reply);
  if (r >= 0) r = sd_bus_message_append(reply, "u", 1u);  // the layout's revision: it never changes
  if (r >= 0) r = appendMenuItem(reply, parent, depth != 0);
  if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
  sd_bus_message_unref(reply);
  return r;
}

int menuGroupProperties(sd_bus_message* m, void*, sd_bus_error*) {
  const void* ids = nullptr;
  std::size_t size = 0;
  if (int r = sd_bus_message_read_array(m, 'i', &ids, &size); r < 0) return r;
  sd_bus_message* reply = nullptr;
  int r = sd_bus_message_new_method_return(m, &reply);
  if (r >= 0) r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
  for (std::size_t i = 0; r >= 0 && i < size / sizeof(std::int32_t); ++i) {
    const int id = static_cast<const std::int32_t*>(ids)[i];
    if (id < 0 || id > kMenuQuit) continue;
    r = sd_bus_message_open_container(reply, 'r', "ia{sv}");
    if (r >= 0) r = sd_bus_message_append(reply, "i", id);
    if (r >= 0) r = appendMenuProps(reply, id);
    if (r >= 0) r = sd_bus_message_close_container(reply);
  }
  if (r >= 0) r = sd_bus_message_close_container(reply);
  if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
  sd_bus_message_unref(reply);
  return r;
}

int menuGetProperty(sd_bus_message* m, void*, sd_bus_error* error) {
  int id = 0;
  const char* name = nullptr;
  if (int r = sd_bus_message_read(m, "is", &id, &name); r < 0) return r;
  const std::string_view n = name;
  if (n == "label" && (id == kMenuOpen || id == kMenuQuit))
    return sd_bus_reply_method_return(m, "v", "s", id == kMenuOpen ? "Open Tormix" : "Quit Tormix");
  if (n == "type" && id == kMenuLine) return sd_bus_reply_method_return(m, "v", "s", "separator");
  return sd_bus_error_set(error, "com.canonical.dbusmenu.Error", "no such property");
}

void menuClicked(Service* s, int id) {
  if (id == kMenuOpen) s->runOnMain(&Service::trayOpen);
  if (id == kMenuQuit) s->runOnMain(&Service::trayQuit);
}

int menuEvent(sd_bus_message* m, void* self, sd_bus_error*) {
  int id = 0;
  const char* event = nullptr;
  if (int r = sd_bus_message_read(m, "is", &id, &event); r < 0) return r;
  if (std::string_view(event) == "clicked") menuClicked(static_cast<Service*>(self), id);
  return sd_bus_reply_method_return(m, "");
}

int menuEventGroup(sd_bus_message* m, void* self, sd_bus_error*) {
  int r = sd_bus_message_enter_container(m, 'a', "(isvu)");
  while (r >= 0 && (r = sd_bus_message_enter_container(m, 'r', "isvu")) > 0) {
    int id = 0;
    const char* event = nullptr;
    if ((r = sd_bus_message_read(m, "is", &id, &event)) < 0) break;
    if ((r = sd_bus_message_skip(m, "vu")) < 0) break;
    if ((r = sd_bus_message_exit_container(m)) < 0) break;
    if (std::string_view(event) == "clicked") menuClicked(static_cast<Service*>(self), id);
  }
  if (r < 0) return r;
  return sd_bus_reply_method_return(m, "ai", 0);
}

int menuAboutToShow(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "b", 0); }
int menuAboutToShowGroup(sd_bus_message* m, void*, sd_bus_error*) { return sd_bus_reply_method_return(m, "aiai", 0, 0); }

int menuProperty(sd_bus*, const char*, const char*, const char* property, sd_bus_message* reply, void*, sd_bus_error*) {
  const std::string_view p = property;
  if (p == "Version") return sd_bus_message_append(reply, "u", 3u);
  if (p == "TextDirection") return sd_bus_message_append(reply, "s", "ltr");
  if (p == "Status") return sd_bus_message_append(reply, "s", "normal");
  if (p == "IconThemePath") return sd_bus_message_append(reply, "as", 0);
  return -ENOENT;
}

const sd_bus_vtable kMenuVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", menuProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("TextDirection", "s", menuProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", menuProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconThemePath", "as", menuProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", menuGetLayout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", menuGroupProperties, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetProperty", "is", "v", menuGetProperty, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", menuEvent, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", menuEventGroup, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow", "i", "b", menuAboutToShow, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", menuAboutToShowGroup, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
    SD_BUS_SIGNAL("ItemActivationRequested", "iu", 0),
    SD_BUS_VTABLE_END,
};

// The tray's watcher (KDE's plasmashell) knows the icon by this connection: told again when
// a new watcher comes (plasmashell restarted).
bool registerTray(Service* s) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  const int r = sd_bus_call_method(s->trayBus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                                   "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem", &error, nullptr, "s",
                                   kItemPath);
  sd_bus_error_free(&error);
  return r >= 0;
}

int watcherChanged(sd_bus_message* m, void* self, sd_bus_error*) {
  const char *name = nullptr, *before = nullptr, *now = nullptr;
  if (sd_bus_message_read(m, "sss", &name, &before, &now) >= 0 && now && *now) registerTray(static_cast<Service*>(self));
  return 0;
}

bool showTrayOnBus(Service* s, std::vector<std::uint8_t> argb, int size) {
  if (s->trayBus) return true;
  if (sd_bus_open_user(&s->trayBus) < 0) {
    s->trayBus = nullptr;
    return false;
  }
  s->trayArgb = std::move(argb);
  s->traySize = size;
  // Floating slots: they go with the connection.
  sd_bus_add_object_vtable(s->trayBus, nullptr, kItemPath, "org.kde.StatusNotifierItem", kItemVtable, s);
  sd_bus_add_object_vtable(s->trayBus, nullptr, kMenuPath, "com.canonical.dbusmenu", kMenuVtable, s);
  sd_bus_add_match(s->trayBus, nullptr,
                   "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',"
                   "arg0='org.kde.StatusNotifierWatcher'",
                   watcherChanged, s);
  if (registerTray(s)) return true;
  s->trayBus = sd_bus_flush_close_unref(s->trayBus);
  return false;
}

// ---------- the desktop portal's file dialogs ----------

struct PortalAnswer {
  bool done = false;
  std::string chosen;  // "" when cancelled
};

int portalResponse(sd_bus_message* m, void* data, sd_bus_error*) {
  auto* answer = static_cast<PortalAnswer*>(data);
  answer->done = true;
  std::uint32_t code = 2;
  if (sd_bus_message_read(m, "u", &code) < 0 || code != 0) return 0;  // 1: cancelled, 2: failed
  if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char* key = nullptr;
    if (sd_bus_message_read(m, "s", &key) < 0) return 0;
    if (std::string_view(key) == "uris") {
      if (sd_bus_message_enter_container(m, 'v', "as") < 0 || sd_bus_message_enter_container(m, 'a', "s") < 0) return 0;
      const char* uri = nullptr;
      if (sd_bus_message_read(m, "s", &uri) > 0 && uri) answer->chosen = platform::uriToPath(uri);
      return 0;
    }
    if (sd_bus_message_skip(m, "v") < 0 || sd_bus_message_exit_container(m) < 0) return 0;
  }
  return 0;
}

// The portal leaving the bus (it crashed or was restarted): its answer won't come.
int portalGone(sd_bus_message* m, void* data, sd_bus_error*) {
  const char* name = nullptr;
  const char* before = nullptr;
  const char* after = nullptr;
  if (sd_bus_message_read(m, "sss", &name, &before, &after) >= 0 && after && !*after)
    static_cast<PortalAnswer*>(data)->done = true;
  return 0;
}

// The portal's SaveFile (or OpenFile for a folder), waited for: modal like the other
// systems' dialogs, while the window's events stay queued for the app. nullopt when there is
// no portal to ask; "" when the user cancelled.
std::optional<std::string> portalDialog(bool save, const std::string& title, const std::string& folder,
                                        const std::string& name, const std::string& extension) {
  sd_bus* bus = nullptr;
  if (sd_bus_open_user(&bus) < 0) return std::nullopt;
  // The answer comes as a signal on a path made from this connection's name and a token of
  // ours: listened to before asking, so it can't come first.
  static int counter = 0;
  const std::string token = std::format("tormix{}", ++counter);
  const char* unique = nullptr;
  if (sd_bus_get_unique_name(bus, &unique) < 0 || !unique || !*unique) {
    sd_bus_flush_close_unref(bus);
    return std::nullopt;
  }
  std::string sender = unique + 1;
  std::ranges::replace(sender, '.', '_');
  const std::string path = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
  PortalAnswer answer;
  sd_bus_slot* slot = nullptr;
  sd_bus_slot* goneSlot = nullptr;
  if (sd_bus_match_signal(bus, &slot, "org.freedesktop.portal.Desktop", path.c_str(), "org.freedesktop.portal.Request",
                          "Response", portalResponse, &answer) < 0 ||
      sd_bus_add_match(bus, &goneSlot,
                       "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',"
                       "arg0='org.freedesktop.portal.Desktop'",
                       portalGone, &answer) < 0) {
    sd_bus_slot_unref(slot);
    sd_bus_slot_unref(goneSlot);
    sd_bus_flush_close_unref(bus);
    return std::nullopt;
  }

  sd_bus_message* m = nullptr;
  int r = sd_bus_message_new_method_call(bus, &m, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                         "org.freedesktop.portal.FileChooser", save ? "SaveFile" : "OpenFile");
  const std::string parent = portalParent(focusedWindow());
  if (r >= 0) r = sd_bus_message_append(m, "ss", parent.c_str(), title.c_str());
  if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
  if (r >= 0) r = sd_bus_message_append(m, "{sv}", "handle_token", "s", token.c_str());
  if (r >= 0) r = sd_bus_message_append(m, "{sv}", "modal", "b", 1);
  if (save && !name.empty()) {
    std::string suggested = name;
    if (!extension.empty() && fs::path(suggested).extension() != "." + extension) suggested += "." + extension;
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "current_name", "s", suggested.c_str());
  }
  if (!save) {
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "directory", "b", 1);
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "accept_label", "s", "Choose");
  }
  if (!folder.empty()) {  // a byte string with its NUL
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", "current_folder");
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "ay");
    if (r >= 0) r = sd_bus_message_append_array(m, 'y', folder.c_str(), folder.size() + 1);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
  }
  if (save && !extension.empty()) {  // one filter: "FLAC file", *.flac
    std::string label;
    for (const char c : extension) label += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    label += " file";
    const std::string pattern = "*." + extension;
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", "filters");
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "a(sa(us))");
    if (r >= 0) r = sd_bus_message_append(m, "a(sa(us))", 1, label.c_str(), 1, 0u, pattern.c_str());
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
  }
  if (r >= 0) r = sd_bus_message_close_container(m);
  sd_bus_error error = SD_BUS_ERROR_NULL;
  if (r >= 0) r = sd_bus_call(bus, m, 0, &error, nullptr);
  sd_bus_error_free(&error);
  sd_bus_message_unref(m);
  if (r < 0) {  // no portal (or no FileChooser in it)
    sd_bus_slot_unref(slot);
    sd_bus_slot_unref(goneSlot);
    sd_bus_flush_close_unref(bus);
    return std::nullopt;
  }
  // Until the answer, the portal leaves, or the connection breaks (the last two as a cancel:
  // the dialog may have been on screen, so no second one in its place).
  while (!answer.done) {
    while (!answer.done && (r = sd_bus_process(bus, nullptr)) > 0) {}
    if (answer.done || r < 0) break;
    if (sd_bus_wait(bus, 10'000) < 0) break;
    SDL_PumpEvents();
  }
  sd_bus_slot_unref(slot);
  sd_bus_slot_unref(goneSlot);
  sd_bus_flush_close_unref(bus);
  forgetMouse();
  return answer.chosen;
}

// SDL's dialogs (the portal through SDL, or zenity), for when there is no portal to ask.
struct SdlDialog {
  std::atomic<bool> done = false;
  std::string chosen;
};

void SDLCALL sdlDialogAnswered(void* data, const char* const* files, int) {
  auto* wait = static_cast<SdlDialog*>(data);
  if (files && files[0]) wait->chosen = files[0];
  wait->done.store(true, std::memory_order_release);
}

std::string sdlDialog(SDL_FileDialogType type, const std::string& title, const std::string& folder) {
  SdlDialog wait;
  const SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
  if (type == SDL_FILEDIALOG_OPENFOLDER) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_ACCEPT_STRING, "Choose");
  if (!folder.empty()) SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, folder.c_str());
  if (SDL_Window* w = focusedWindow()) SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, w);
  SDL_ShowFileDialogWithProperties(type, &sdlDialogAnswered, &wait, props);
  SDL_DestroyProperties(props);
  while (!wait.done.load(std::memory_order_acquire)) {
    SDL_PumpEvents();
    SDL_Delay(10);
  }
  forgetMouse();
  return wait.chosen;
}

}  // namespace

// ---------- platform_shell.hpp ----------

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
  // moving, so Tormix tells it: two presses on the title bar, close in time and place.
  // The hit test is asked on every pointer move too (for the cursor), and SDL notes a move's
  // position (in fractions of a pixel) before asking; a press comes where the pointer already
  // is. So an ask at exactly the last ask's position is a press. (The button state can't tell:
  // once KWin has taken a press for a move, SDL never hears the button come up.)
  float x = 0, y = 0;
  SDL_GetMouseState(&x, &y);
  static float lastAskX = -1e9f, lastAskY = -1e9f;
  const bool press = x == lastAskX && y == lastAskY;
  lastAskX = x;
  lastAskY = y;
  if (!press) return false;
  static Uint64 lastPress = 0;
  static float pressX = 0, pressY = 0;
  const Uint64 now = SDL_GetTicks();
  const bool twice = lastPress != 0 && now - lastPress <= 400 && std::abs(x - pressX) <= 6 && std::abs(y - pressY) <= 6;
  lastPress = twice ? 0 : now;
  pressX = x;
  pressY = y;
  return twice;
}

void titleBarDoubleClick(SDL_Window* window) {
  if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window);
  else SDL_MaximizeWindow(window);
}

void showInFinder(const std::string& path, bool select) {
  const std::string uri = platform::fileUri(path);
  Service::get().post([uri, path, select] {
    auto& s = Service::get();
    if (s.bus) {
      sd_bus_error error = SD_BUS_ERROR_NULL;
      const int r = sd_bus_call_method(s.bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                       "org.freedesktop.FileManager1", select ? "ShowItems" : "ShowFolders", &error,
                                       nullptr, "ass", 1, uri.c_str(), "");
      sd_bus_error_free(&error);
      if (r >= 0) return;
    }
    // No file manager on the bus: the folder, opened the desktop's way.
    fs::path p(path);
    std::error_code ec;
    if (select || !fs::is_directory(p, ec)) p = p.parent_path();
    launch({"xdg-open", p.string()});
  });
}

std::string moveToTrash(const std::string& path) { return platform::moveToTrash(path); }

void notify(const std::string& title, const std::string& text, const std::string& tag) {
  const std::string icon = notificationIcon();
  Service::get().post([title, text, tag, icon] {
    auto& s = Service::get();
    if (!s.bus) return;
    sd_bus_message* m = nullptr;
    sd_bus_message* reply = nullptr;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    const auto last = tag.empty() ? s.notificationByTag.end() : s.notificationByTag.find(tag);
    const std::uint32_t replaces = last != s.notificationByTag.end() ? last->second : 0;
    int r = sd_bus_message_new_method_call(s.bus, &m, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                           "org.freedesktop.Notifications", "Notify");
    if (r >= 0) r = sd_bus_message_append(m, "susss", "Tormix", replaces, icon.c_str(), title.c_str(), text.c_str());
    if (r >= 0) r = sd_bus_message_append(m, "as", 2, "default", "Open Tormix");  // a click on it
    if (r >= 0) r = sd_bus_message_append(m, "a{sv}", 2, "desktop-entry", "s", kAppId, "suppress-sound", "b", 1);
    if (r >= 0) r = sd_bus_message_append(m, "i", -1);
    if (r >= 0) r = sd_bus_call(s.bus, m, 2'000'000, &error, &reply);
    std::uint32_t id = 0;
    if (r >= 0 && sd_bus_message_read(reply, "u", &id) >= 0 && id != 0) {
      s.notifications.insert(id);
      if (!tag.empty()) s.notificationByTag[tag] = id;
    }
    sd_bus_error_free(&error);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
  });
}

void showInDock(bool) {}  // the taskbar follows the window

namespace {
void adoptLoginEntry();
}

bool claimSingleInstance() {
  const bool only = Service::get().call([] {
    auto& s = Service::get();
    if (!s.bus) return true;  // no session bus: nothing to tell by
    const int r = sd_bus_request_name(s.bus, kAppId, 0);
    if (r >= 0) {
      sd_bus_add_object_vtable(s.bus, nullptr, kAppPath, "org.freedesktop.Application", kAppVtable, &s);
      return true;
    }
    if (r != -EEXIST) return true;
    // One runs already: it shows its window, this one goes.
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_call_method(s.bus, kAppId, kAppPath, "org.freedesktop.Application", "Activate", &error, nullptr, "a{sv}", 0);
    sd_bus_error_free(&error);
    return false;
  });
  if (only) adoptLoginEntry();
  return only;
}

namespace {

constexpr const char* kKwinScript = "tormix-window";

// The script KWin runs: Tormix's window (by this process) put at `at` whenever it appears, and
// its place told to Tormix whenever it moves. Not off every screen (one unplugged since).
std::string kwinScript(std::optional<std::pair<int, int>> at) {
  return std::format(R"(const pid = {};
let place = {};
function mine(w) {{ return w.pid === pid && w.normalWindow; }}
function onScreen(p) {{
  return workspace.screens.some(s => p.x >= s.geometry.x && p.y >= s.geometry.y &&
                                     p.x < s.geometry.x + s.geometry.width - 40 && p.y < s.geometry.y + s.geometry.height - 40);
}}
function put(w) {{
  if (!place || !onScreen(place)) return;
  const g = w.frameGeometry;
  w.frameGeometry = {{x: place.x, y: place.y, width: g.width, height: g.height}};
}}
function watch(w) {{
  w.frameGeometryChanged.connect(() => {{
    if (w.minimized || w.fullScreen || w.hidden || w.deleted) return;
    const g = w.frameGeometry;
    place = {{x: Math.round(g.x), y: Math.round(g.y)}};
    callDBus("{}", "{}", "{}", "Moved", place.x + "," + place.y);
  }});
}}
workspace.windowAdded.connect(w => {{ if (mine(w)) {{ put(w); watch(w); }} }});
for (const w of workspace.windowList()) if (mine(w)) {{ put(w); watch(w); }}
)",
                     getpid(), at ? std::format("{{x: {}, y: {}}}", at->first, at->second) : std::string("null"), kAppId, kAppPath,
                     kWindowInterface);
}

fs::path kwinScriptFile() {
  const char* runtime = std::getenv("XDG_RUNTIME_DIR");
  return fs::path(runtime && *runtime ? runtime : "/tmp") / std::format("tormix-window-{}.js", getpid());
}

}  // namespace

bool keepWindowPlace(std::optional<std::pair<int, int>> at, std::function<void(int, int)> moved) {
  auto& s = Service::get();
  {
    std::lock_guard lock(s.mutex);
    s.windowMoved = std::move(moved);
  }
  const auto file = kwinScriptFile();
  {
    std::ofstream out(file, std::ios::trunc);
    out << kwinScript(at);
    if (!out) return false;
  }
  return s.call([&] {
    if (!s.bus) return false;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    // One left from a Tormix that didn't get to take it away (it watched that one's window only).
    sd_bus_call_method(s.bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript", &error, nullptr, "s", kKwinScript);
    sd_bus_error_free(&error);
    static bool registered = false;
    if (!registered)
      registered = sd_bus_add_object_vtable(s.bus, nullptr, kAppPath, kWindowInterface, kWindowVtable, &s) >= 0;
    sd_bus_message* reply = nullptr;
    int id = -1;
    bool ok = sd_bus_call_method(s.bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript", &error, &reply, "ss",
                                 file.c_str(), kKwinScript) >= 0 &&
              sd_bus_message_read(reply, "i", &id) >= 0 && id >= 0;
    sd_bus_message_unref(reply);
    sd_bus_error_free(&error);
    if (ok) ok = sd_bus_call_method(s.bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "start", &error, nullptr, "") >= 0;
    sd_bus_error_free(&error);
    return ok;
  });
}

void forgetWindowPlace() {
  auto& s = Service::get();
  {
    std::lock_guard lock(s.mutex);
    s.windowMoved = nullptr;
  }
  s.call([&] {
    if (s.bus) {
      sd_bus_error error = SD_BUS_ERROR_NULL;
      sd_bus_call_method(s.bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript", &error, nullptr, "s", kKwinScript);
      sd_bus_error_free(&error);
    }
    return true;
  });
  std::error_code ec;
  fs::remove(kwinScriptFile(), ec);
}

void onReopen(std::function<void()> reopen) {
  auto& s = Service::get();
  std::lock_guard lock(s.mutex);
  s.reopen = std::move(reopen);
}

bool showTrayIcon(const std::vector<std::uint8_t>& rgba, int size, std::function<void()> open, std::function<void()> quit) {
  // Not asked again for a while after the desktop had no tray: the app asks every frame.
  static std::chrono::steady_clock::time_point retry{};
  if (std::chrono::steady_clock::now() < retry) return false;
  std::vector<std::uint8_t> argb(rgba.size());
  for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {  // RGBA -> ARGB, network byte order
    argb[i] = rgba[i + 3];
    argb[i + 1] = rgba[i];
    argb[i + 2] = rgba[i + 1];
    argb[i + 3] = rgba[i + 2];
  }
  auto& s = Service::get();
  {
    std::lock_guard lock(s.mutex);
    s.trayOpen = std::move(open);
    s.trayQuit = std::move(quit);
  }
  const bool shown = s.call([&] { return showTrayOnBus(&s, std::move(argb), size); });
  if (!shown) retry = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  return shown;
}

void hideTrayIcon() {
  auto& s = Service::get();
  s.call([&] {
    s.trayBus = sd_bus_flush_close_unref(s.trayBus);
    return true;
  });
  std::lock_guard lock(s.mutex);
  s.trayOpen = nullptr;
  s.trayQuit = nullptr;
}

namespace {

// $XDG_CONFIG_HOME/autostart (~/.config/autostart): the desktop starts what is in there at login.
fs::path autostartFile() {
  fs::path base;
  if (const char* c = std::getenv("XDG_CONFIG_HOME"); c && *c == '/') base = c;
  else if (const auto home = platform::homeDir(); !home.empty()) base = home / ".config";
  if (base.empty()) return {};
  return base / "autostart" / "tormix.desktop";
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

}  // namespace

bool startsAtLogin() {
  std::error_code ec;
  const auto file = autostartFile();
  return !file.empty() && fs::exists(file, ec);
}

namespace {

// The login entry that starts `exe`.
std::string loginEntry(const fs::path& exe) {
  return "[Desktop Entry]\n"
         "Type=Application\n"
         "Name=Tormix\n"
         "Comment=Mix, route and play your studio hardware\n"
         "Exec=" + execQuoted(exe.string()) + " " + std::string(kAtLogin) + "\n"
         "Icon=" + std::string(kAppId) + "\n"
         "Terminal=false\n"
         "X-GNOME-Autostart-enabled=true\n";
}

// The installed Tormix (the package's, TORMIX_INSTALLED_EXE) takes over the login entry when
// it starts: one made by a build in the source folder would otherwise go on starting that.
void adoptLoginEntry() {
  std::error_code ec;
  const auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (ec || exe != fs::path(TORMIX_INSTALLED_EXE) || !startsAtLogin()) return;
  const auto file = autostartFile();
  std::ifstream in(file, std::ios::binary);
  const std::string now((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (const std::string entry = loginEntry(exe); now != entry) (void)platform::writeFileAtomic(file, entry);
}

}  // namespace

std::string setStartAtLogin(bool on) {
  const auto file = autostartFile();
  if (file.empty()) return "Could not find the autostart folder";
  std::error_code ec;
  if (!on) {
    fs::remove(file, ec);
    return ec ? "Could not remove Tormix from autostart: " + ec.message() : "";
  }
  ec.clear();
  const auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (ec || exe.empty()) return "Could not find Tormix's own program file";
  fs::create_directories(file.parent_path(), ec);
  if (auto written = platform::writeFileAtomic(file, loginEntry(exe)); !written)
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
  // A save dialog for a folder too (stems): the path to make, as on the other systems.
  if (auto chosen = portalDialog(true, title, folder, name, extension)) return *chosen;
  return sdlDialog(SDL_FILEDIALOG_SAVEFILE, title, folder);
}

std::string chooseFolder(const std::string& title, const std::string& folder) {
  if (auto chosen = portalDialog(false, title, folder, {}, {})) return *chosen;
  return sdlDialog(SDL_FILEDIALOG_OPENFOLDER, title, folder);
}

}  // namespace tormix::desktop
