// The window's place on KDE under Wayland (shell_linux.hpp), through a KWin script: Wayland lets
// no program place its own window (KWin centred it each time it was shown), so KWin puts it
// back and tells Tormix where it went.

#include <unistd.h>

#include <charconv>
#include <filesystem>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>

#include "platform_shell.hpp"
#include "shell_linux.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"

namespace tormix::desktop {

namespace {

namespace fs = std::filesystem;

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

const sd_bus_vtable kWindowVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Moved", "s", "", windowMovedCall, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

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

// In the session's runtime folder, which only the user can write; empty without one (then
// KWin isn't asked: a shared folder such as /tmp would let another user put a script there).
fs::path kwinScriptFile() {
  const auto runtime = platform::runtimeDir();
  return runtime.empty() ? fs::path{} : runtime / std::format("tormix-window-{}.js", getpid());
}

}  // namespace

bool keepWindowPlace(std::optional<std::pair<int, int>> at, std::function<void(int, int)> moved) {
  auto& s = Service::get();
  {
    std::lock_guard lock(s.mutex);
    s.windowMoved = std::move(moved);
  }
  const auto file = kwinScriptFile();
  if (file.empty() || !platform::writeFileAtomic(file, kwinScript(at))) return false;
  const bool kept = s.call([&] {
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
  std::error_code ec;
  if (!kept) fs::remove(file, ec);  // no KWin to read it
  return kept;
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
  if (const auto file = kwinScriptFile(); !file.empty()) fs::remove(file, ec);
}

}  // namespace tormix::desktop
