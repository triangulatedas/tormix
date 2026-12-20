// The tray (shell_linux.hpp): Tormix's own StatusNotifierItem with a com.canonical.dbusmenu
// menu, on a bus connection of its own (closing it takes the icon away).

#include <cerrno>
#include <chrono>
#include <mutex>
#include <string_view>

#include "platform_shell.hpp"
#include "shell_linux.hpp"

namespace tormix::desktop {

namespace {

constexpr const char* kItemPath = "/StatusNotifierItem";
constexpr const char* kMenuPath = "/MenuBar";
// How long the tray isn't asked for again after the desktop had none (the app asks every frame).
constexpr auto kTrayRetry = std::chrono::seconds(10);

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

// The desktop's token for the click it is about to pass on (Activate, a menu entry).
int itemActivationToken(sd_bus_message* m, void* self, sd_bus_error*) {
  const char* token = nullptr;
  if (int r = sd_bus_message_read(m, "s", &token); r < 0) return r;
  auto* s = static_cast<Service*>(self);
  {
    std::lock_guard lock(s->mutex);
    s->activationToken = token;
  }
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
    SD_BUS_METHOD("ProvideXdgActivationToken", "s", "", itemActivationToken, SD_BUS_VTABLE_UNPRIVILEGED),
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

}  // namespace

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

bool showTrayIcon(const std::vector<std::uint8_t>& rgba, int size, std::function<void()> open, std::function<void()> quit) {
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
  if (!shown) retry = std::chrono::steady_clock::now() + kTrayRetry;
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

}  // namespace tormix::desktop
