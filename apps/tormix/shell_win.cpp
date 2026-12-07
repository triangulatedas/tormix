// platform_shell.hpp on Windows: Explorer, the Run key, the system's file dialogs, toasts.
//
// Paths come and go as the rest of the app passes them (std::filesystem::path::string(), the
// process's code page), so they are converted the way std::filesystem converts them.
#include "platform_shell.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <SDL3/SDL.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>

#include <cwctype>
#include <filesystem>
#include <functional>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tormix/platform/paths.hpp"

// The icon notifications show (apps/tormix/CMakeLists.txt, cmake/EmbedFile.cmake).
extern const unsigned char tormix_app_icon_png[];
extern const std::size_t tormix_app_icon_png_size;

namespace tormix::desktop {

namespace {

constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Where Settings > Apps > Startup (and Task Manager) note the user turned an entry off.
constexpr const wchar_t* kApprovedKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr const wchar_t* kRunValue = L"Tormix";
constexpr std::wstring_view kAtLogin = L"--at-login";

std::wstring wide(const std::string& s) { return std::filesystem::path(s).wstring(); }
std::string narrow(const wchar_t* s) { return std::filesystem::path(s).string(); }

// COM for this call: the dialogs and Explorer's selection need it on this thread. SDL may
// have started it already (then in the same mode, or another one: both are fine to use).
class ComScope {
 public:
  ComScope() : hr_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
  ~ComScope() {
    if (SUCCEEDED(hr_)) CoUninitialize();
  }
  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;

 private:
  HRESULT hr_;
};

// A COM pointer released at the end of its scope.
template <class T>
class Com {
 public:
  Com() = default;
  ~Com() {
    if (p_) p_->Release();
  }
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
  T** put() { return &p_; }
  T* operator->() const { return p_; }
  explicit operator bool() const { return p_ != nullptr; }
  T* get() const { return p_; }

 private:
  T* p_ = nullptr;
};

std::wstring exePath() {
  std::vector<wchar_t> buf(MAX_PATH);
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) return std::wstring(buf.data(), n);
    buf.resize(buf.size() * 2);
  }
}

// The window the dialogs belong to: the app's, while it is in front.
HWND ownerWindow() { return GetActiveWindow(); }

// Shows `dialog` starting in `folder`; the chosen path, or "" when cancelled.
std::string runDialog(IFileDialog* dialog, const std::string& title, const std::string& folder) {
  const auto t = wide(title);
  dialog->SetTitle(t.c_str());
  if (!folder.empty()) {
    Com<IShellItem> start;
    if (SUCCEEDED(SHCreateItemFromParsingName(wide(folder).c_str(), nullptr, IID_PPV_ARGS(start.put()))))
      dialog->SetFolder(start.get());
  }
  if (FAILED(dialog->Show(ownerWindow()))) return {};  // cancelled, or no dialog
  Com<IShellItem> item;
  if (FAILED(dialog->GetResult(item.put()))) return {};
  PWSTR path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return {};
  std::string out = narrow(path);
  CoTaskMemFree(path);
  return out;
}

}  // namespace

void routeAboutMenu(std::function<void()>) {}  // no app menu on Windows
void useCustomTitleBar(SDL_Window* window) {
  // SDL keeps the window's caption styles when it is borderless (snapping, Win+arrows, the
  // taskbar's minimise) and gives it no frame; maximised it fills the work area.
  SDL_SetWindowBordered(window, false);
  // Windows 11 rounds the corners of a framed window only: ask for them.
  if (auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                          SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))) {
    const DWM_WINDOW_CORNER_PREFERENCE round = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof round);
  }
}
namespace {
// The maximise button, answered to the system ahead of SDL (a subclass of SDL's window).
struct MaximizeButton {
  SDL_Window* window = nullptr;
  std::function<bool(float, float)> at;
  std::function<void(int)> state;
  std::function<void()> click;
  bool pressed = false;
};

LRESULT CALLBACK maximizeButtonProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
  auto& b = *reinterpret_cast<MaximizeButton*>(data);
  switch (msg) {
    case WM_NCHITTEST: {
      // SDL's answer first (the edges resize the window); only the rest may be the button.
      const LRESULT hit = DefSubclassProc(hwnd, msg, wp, lp);
      if (hit != HTCLIENT && hit != HTCAPTION) return hit;
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &p);
      int w = 0, h = 0, pw = 0, ph = 0;  // window points per client pixel
      SDL_GetWindowSize(b.window, &w, &h);
      SDL_GetWindowSizeInPixels(b.window, &pw, &ph);
      const float sx = pw > 0 ? static_cast<float>(w) / pw : 1.0f, sy = ph > 0 ? static_cast<float>(h) / ph : 1.0f;
      return b.at && b.at(p.x * sx, p.y * sy) ? HTMAXBUTTON : hit;
    }
    case WM_NCMOUSEMOVE:
      if (wp == HTMAXBUTTON) {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, hwnd, 0};
        TrackMouseEvent(&t);
        if (b.state) b.state(b.pressed ? 2 : 1);
        return 0;
      }
      b.pressed = false;
      if (b.state) b.state(0);
      break;
    case WM_NCMOUSELEAVE:
      b.pressed = false;
      if (b.state) b.state(0);
      break;
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
      if (wp == HTMAXBUTTON) {  // not the system's (it would draw a classic button)
        b.pressed = true;
        if (b.state) b.state(2);
        return 0;
      }
      break;
    case WM_NCLBUTTONUP:
      if (wp == HTMAXBUTTON) {
        const bool clicked = std::exchange(b.pressed, false);
        if (b.state) b.state(1);
        if (clicked && b.click) b.click();
        return 0;
      }
      break;
    case WM_NCDESTROY:
      RemoveWindowSubclass(hwnd, maximizeButtonProc, 1);
      delete &b;
      break;
    default:
      break;
  }
  return DefSubclassProc(hwnd, msg, wp, lp);
}
}  // namespace

void systemMaximizeButton(SDL_Window* window, std::function<bool(float, float)> at, std::function<void(int)> state,
                          std::function<void()> click) {
  auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
  if (!hwnd) return;
  auto* b = new MaximizeButton{window, std::move(at), std::move(state), std::move(click)};
  if (!SetWindowSubclass(hwnd, maximizeButtonProc, 1, reinterpret_cast<DWORD_PTR>(b))) delete b;
}

float placeWindowButtons(SDL_Window*, float) { return 0.0f; }
bool isDoubleClick() { return false; }  // Windows itself maximises on a caption double-click

void titleBarDoubleClick(SDL_Window* window) {
  if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window);
  else SDL_MaximizeWindow(window);
}

void showInFinder(const std::string& path, bool select) {
  const auto p = wide(path);
  if (!select) {
    ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return;
  }
  ComScope com;
  if (PIDLIST_ABSOLUTE item = ILCreateFromPathW(p.c_str())) {
    SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    ILFree(item);
  } else {  // gone already: its folder, if that is still there
    ShellExecuteW(nullptr, L"open", std::filesystem::path(p).parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
}

std::string moveToTrash(const std::string& path) {
  ComScope com;
  IFileOperation* op = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return "Couldn't reach the Recycle Bin";
  IShellItem* item = nullptr;
  HRESULT hr = op->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOFX_RECYCLEONDELETE);
  if (SUCCEEDED(hr)) hr = SHCreateItemFromParsingName(wide(path).c_str(), nullptr, IID_PPV_ARGS(&item));
  if (SUCCEEDED(hr)) hr = op->DeleteItem(item, nullptr);
  if (SUCCEEDED(hr)) hr = op->PerformOperations();
  BOOL aborted = FALSE;
  if (SUCCEEDED(hr)) op->GetAnyOperationsAborted(&aborted);
  if (item) item->Release();
  op->Release();
  if (FAILED(hr) || aborted) return "Couldn't move it to the Recycle Bin";
  return {};
}

// Notifications: Windows toasts. A program not installed from the Store shows them under an
// app id it registers for the user (HKCU\Software\Classes\AppUserModelId\Tormix: its name
// and icon); no shortcut or package needed. The icon is written next to the settings.
namespace {
constexpr const wchar_t* kAppId = L"Tormix";

bool registerAppId() {
  static const bool done = [] {
    std::error_code ec;
    const auto icon = platform::prefDir() / "Tormix.png";
    std::filesystem::create_directories(icon.parent_path(), ec);
    if (!std::filesystem::exists(icon, ec)) {
      std::ofstream out(icon, std::ios::binary);
      out.write(reinterpret_cast<const char*>(tormix_app_icon_png), static_cast<std::streamsize>(tormix_app_icon_png_size));
    }
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\AppUserModelId\\Tormix", 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) != ERROR_SUCCESS)
      return false;
    const std::wstring name = L"Tormix";
    const std::wstring iconPath = icon.wstring();
    RegSetValueExW(key, L"DisplayName", 0, REG_SZ, reinterpret_cast<const BYTE*>(name.c_str()),
                   static_cast<DWORD>((name.size() + 1) * sizeof(wchar_t)));
    RegSetValueExW(key, L"IconUri", 0, REG_SZ, reinterpret_cast<const BYTE*>(iconPath.c_str()),
                   static_cast<DWORD>((iconPath.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return true;
  }();
  return done;
}

std::wstring xmlText(const std::string& s) {
  std::wstring out;
  for (const wchar_t c : wide(s)) {
    switch (c) {
      case L'&': out += L"&amp;"; break;
      case L'<': out += L"&lt;"; break;
      case L'>': out += L"&gt;"; break;
      case L'"': out += L"&quot;"; break;
      default: out += c;
    }
  }
  return out;
}
}  // namespace

void notify(const std::string& title, const std::string& text, const std::string& tag) {
  if (!registerAppId()) return;
  ComScope com;
  try {
    namespace dom = winrt::Windows::Data::Xml::Dom;
    namespace toasts = winrt::Windows::UI::Notifications;
    dom::XmlDocument xml;
    xml.LoadXml(L"<toast><visual><binding template=\"ToastGeneric\"><text>" + xmlText(title) + L"</text><text>" +
                xmlText(text) + L"</text></binding></visual></toast>");
    toasts::ToastNotification toast(xml);
    if (!tag.empty()) {
      toast.Tag(winrt::hstring(wide(tag)));
      toast.Group(L"Tormix");
    }
    toasts::ToastNotificationManager::CreateToastNotifier(kAppId).Show(toast);
  } catch (const winrt::hresult_error&) {
    // notifications off, or no notification platform: the toolbar still says it
  }
}

void showInDock(bool) {}             // the taskbar follows the window
// One Tormix per login session: a named mutex says one runs; a second start sets the named
// event, which the running one waits on and answers by showing its window.
namespace {
constexpr const wchar_t* kRunningMutex = L"Local\\Tormix.Running";
constexpr const wchar_t* kReopenEvent = L"Local\\Tormix.Reopen";
HANDLE reopenEvent = nullptr;
HANDLE reopenWait = nullptr;
std::function<void()> reopenCallback;  // the main thread's only
}  // namespace

bool claimSingleInstance() {
  // Kept until the process ends: Windows lets go of both then, even after a crash.
  static HANDLE running = nullptr;
  running = CreateMutexW(nullptr, FALSE, kRunningMutex);
  const bool first = running == nullptr || GetLastError() != ERROR_ALREADY_EXISTS;
  reopenEvent = CreateEventW(nullptr, FALSE, FALSE, kReopenEvent);  // auto-reset; opens the first's
  if (first) return true;
  // The user just started this one, so it may hand the foreground on to the running one.
  AllowSetForegroundWindow(ASFW_ANY);
  if (reopenEvent) SetEvent(reopenEvent);
  return false;
}

void onReopen(std::function<void()> reopen) {
  if (reopenWait) {
    UnregisterWaitEx(reopenWait, INVALID_HANDLE_VALUE);  // waits for a callback under way
    reopenWait = nullptr;
  }
  reopenCallback = std::move(reopen);
  if (!reopenCallback || !reopenEvent) return;
  // On a pool thread: pass it to the main thread (SDL runs it while pumping events).
  RegisterWaitForSingleObject(
      &reopenWait, reopenEvent,
      [](void*, BOOLEAN) {
        SDL_RunOnMainThread([](void*) { if (reopenCallback) reopenCallback(); }, nullptr, false);
      },
      nullptr, INFINITE, WT_EXECUTEDEFAULT);
}

bool startsAtLogin() {
  DWORD size = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS)
    return false;
  // Turned off in Settings > Apps > Startup: the first byte is odd (3), on is even (2).
  BYTE approved[12] = {};
  DWORD approvedSize = sizeof approved;
  if (RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, kRunValue, RRF_RT_REG_BINARY, nullptr, approved, &approvedSize) ==
      ERROR_SUCCESS)
    return approvedSize == 0 || (approved[0] & 1) == 0;
  return true;
}

std::string setStartAtLogin(bool on) {
  // Either way the user's own "off" from Settings goes: the checkbox is the newer word.
  RegDeleteKeyValueW(HKEY_CURRENT_USER, kApprovedKey, kRunValue);
  if (!on) {
    const LSTATUS r = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND ? "" : "Could not change the startup list (error " + std::to_string(r) + ")";
  }
  const auto exe = exePath();
  if (exe.empty()) return "Could not find Tormix's own program file";
  const std::wstring command = L"\"" + exe + L"\" " + std::wstring(kAtLogin);
  const LSTATUS r = RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, command.c_str(),
                                    static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  return r == ERROR_SUCCESS ? "" : "Could not add Tormix to the startup list (error " + std::to_string(r) + ")";
}

bool startedAtLogin() {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv) return false;
  bool found = false;
  for (int i = 1; i < argc && !found; ++i) found = kAtLogin == argv[i];
  LocalFree(argv);
  return found;
}

std::string chooseSaveLocation(const std::string& title, const std::string& folder, const std::string& name,
                               const std::string& extension) {
  ComScope com;
  Com<IFileSaveDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put())))) return {};
  FILEOPENDIALOGOPTIONS options = 0;
  dialog->GetOptions(&options);
  dialog->SetOptions(options | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_NOREADONLYRETURN);
  dialog->SetFileName(wide(name).c_str());
  std::wstring label, pattern;
  if (!extension.empty()) {
    const auto ext = wide(extension);
    for (const wchar_t c : ext) label += static_cast<wchar_t>(towupper(c));
    label += L" file";  // "FLAC file"
    pattern = L"*." + ext;
    const COMDLG_FILTERSPEC types[] = {{label.c_str(), pattern.c_str()}};
    dialog->SetFileTypes(1, types);
    dialog->SetDefaultExtension(ext.c_str());
  }
  return runDialog(dialog.get(), title, folder);
}

std::string chooseFolder(const std::string& title, const std::string& folder) {
  ComScope com;
  Com<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put())))) return {};
  FILEOPENDIALOGOPTIONS options = 0;
  dialog->GetOptions(&options);
  dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
  dialog->SetOkButtonLabel(L"Choose");
  return runDialog(dialog.get(), title, folder);
}

void attachParentConsole() {
  // Redirected already: the CRT took those handles at start.
  const auto redirected = [](DWORD which) {
    const HANDLE h = GetStdHandle(which);
    return h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
  };
  const bool out = redirected(STD_OUTPUT_HANDLE), err = redirected(STD_ERROR_HANDLE);
  if ((out && err) || !AttachConsole(ATTACH_PARENT_PROCESS)) return;
  FILE* f = nullptr;
  if (!out) freopen_s(&f, "CONOUT$", "w", stdout);
  if (!err) freopen_s(&f, "CONOUT$", "w", stderr);
}

}  // namespace tormix::desktop
