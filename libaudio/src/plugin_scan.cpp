// The parts of plug-in scanning that load plug-ins and start processes.
#include "tormix/audio/plugins.hpp"

#include <set>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <format>
#include <map>

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "public.sdk/source/vst/hosting/module.h"

#if defined(__APPLE__) || defined(__linux__)
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#if !defined(_WIN32)
extern char** environ;
#endif

namespace tormix::audio::plugins {

std::vector<std::filesystem::path> files() {
  // Each bundle once, even when two of the searched folders are one (Arch: /usr/lib64 is a
  // link to /usr/lib, and the SDK searches both): the first path to it stays.
  std::vector<std::filesystem::path> out;
  std::set<std::filesystem::path> seen;
  for (const auto& p : VST3::Hosting::Module::getModulePaths()) {
    std::error_code ec;
    auto real = std::filesystem::weakly_canonical(p, ec);
    if (ec) real = p;
    if (seen.insert(real).second) out.emplace_back(p);
  }
  std::ranges::sort(out);
  return out;
}

std::expected<std::vector<Plugin>, std::string> probe(const std::filesystem::path& file) {
  std::string error;
  auto module = VST3::Hosting::Module::create(file.string(), error);
  if (!module) return std::unexpected(error.empty() ? std::string("can't load it") : error);
  std::vector<Plugin> out;
  for (const auto& c : module->getFactory().classInfos()) {
    if (c.category() != kVstAudioEffectClass) continue;  // also controllers, components of other kinds
    out.push_back({c.ID().toString(), c.name(), c.vendor(), c.version(), c.subCategoriesString(), file});
  }
  return out;
}

namespace {

std::int64_t modifiedSeconds(const std::filesystem::path& file) {
  std::error_code ec;
  // A bundle is a folder: its binaries (Contents/MacOS, x86_64-linux, x86_64-win) change on
  // updates, written over or replaced; the folder's own time may not.
  auto t = std::filesystem::last_write_time(file, ec);
  const auto look = [&t](const std::filesystem::path& p) {
    std::error_code e;
    if (const auto s = std::filesystem::last_write_time(p, e); !e && s > t) t = s;
  };
  std::error_code none;
  using Folder = std::filesystem::directory_iterator;
  for (auto it = Folder(file / "Contents", none); !none && it != Folder(); it.increment(none)) {
    look(it->path());
    std::error_code e;
    if (it->path().filename() == "Resources" || !it->is_directory(e)) continue;  // Resources: pictures, presets
    for (auto in = Folder(it->path(), e); !e && in != Folder(); in.increment(e)) look(in->path());
  }
  if (ec) return 0;
  return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

#if defined(__APPLE__) || defined(__linux__)
// Runs `argv`, returns what it printed, or why it failed.
std::expected<std::string, std::string> run(const std::vector<std::string>& args, int timeoutSeconds) {
  int fds[2];
  if (pipe(fds) != 0) return std::unexpected("can't make a pipe");
  // Neither end goes to other children (another scan started meanwhile would hold the write
  // end, and this read would wait for it to finish too). The probe gets it as its stdout only.
  for (const int fd : fds) fcntl(fd, F_SETFD, FD_CLOEXEC);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_addclose(&actions, fds[0]);
  posix_spawn_file_actions_addclose(&actions, fds[1]);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  std::vector<char*> argv;
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = 0;
  const int rc = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  if (rc != 0) {
    close(fds[0]);
    return std::unexpected(std::format("can't start the probe: error {}", rc));
  }
  std::string out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
  bool timedOut = false;
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
      timedOut = true;
      break;
    }
    pollfd p{fds[0], POLLIN, 0};
    if (poll(&p, 1, static_cast<int>(std::min<long long>(left, 1000))) <= 0) continue;
    char buf[4096];
    const auto n = read(fds[0], buf, sizeof buf);
    if (n <= 0) break;
    out.append(buf, static_cast<std::size_t>(n));
  }
  close(fds[0]);
  if (timedOut) kill(pid, SIGKILL);
  int status = 0;
  waitpid(pid, &status, 0);
  if (timedOut) return std::unexpected(std::format("didn't answer within {} s", timeoutSeconds));
  if (WIFSIGNALED(status)) return std::unexpected(std::format("crashed while being read ({})", strsignal(WTERMSIG(status))));
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return std::unexpected(out.empty() ? std::string("couldn't be read") : out);
  }
  return out;
}
#elif defined(_WIN32)
// One argument for a command line, quoted the way CommandLineToArgvW reads it back.
std::wstring quoted(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
  std::wstring out = L"\"";
  std::size_t slashes = 0;
  for (const wchar_t c : a) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
    slashes = 0;
    out += c;
  }
  out.append(slashes * 2, L'\\');
  return out + L"\"";
}

// Runs `args`, returns what it printed, or why it failed. The probe gets only the pipe (its
// stdout) and NUL (its stderr): no other handle of Tormix's, so a scan started meanwhile
// can't hold this pipe open.
std::expected<std::string, std::string> run(const std::vector<std::string>& args, int timeoutSeconds) {
  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE readEnd = nullptr, writeEnd = nullptr;
  if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0)) return std::unexpected("can't make a pipe");
  SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0,
                           nullptr);
  HANDLE handles[] = {writeEnd, nul};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<std::byte> attrs(size);
  auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
  InitializeProcThreadAttributeList(list, 1, 0, &size);
  UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = nul;
  si.StartupInfo.hStdOutput = writeEnd;
  si.StartupInfo.hStdError = nul;
  si.lpAttributeList = list;
  std::wstring command;
  for (const auto& a : args) command += (command.empty() ? L"" : L" ") + quoted(std::filesystem::path(a).wstring());
  PROCESS_INFORMATION pi{};
  const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
  const DWORD startError = started ? 0 : GetLastError();
  DeleteProcThreadAttributeList(list);
  CloseHandle(writeEnd);
  CloseHandle(nul);
  if (!started) {
    CloseHandle(readEnd);
    return std::unexpected(std::format("can't start the probe: error {}", startError));
  }
  CloseHandle(pi.hThread);
  std::string out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
  bool timedOut = false;
  for (;;) {
    DWORD ready = 0;
    if (!PeekNamedPipe(readEnd, nullptr, 0, nullptr, &ready, nullptr)) break;  // the probe closed its end
    if (ready > 0) {
      char buf[4096];
      DWORD n = 0;
      if (!ReadFile(readEnd, buf, sizeof buf, &n, nullptr) || n == 0) break;
      out.append(buf, n);
      continue;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      timedOut = true;
      break;
    }
    WaitForSingleObject(pi.hProcess, 20);
  }
  CloseHandle(readEnd);
  if (timedOut) TerminateProcess(pi.hProcess, 1);
  WaitForSingleObject(pi.hProcess, 5000);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  if (timedOut) return std::unexpected(std::format("didn't answer within {} s", timeoutSeconds));
  if (code >= 0xC0000000) return std::unexpected(std::format("crashed while being read (0x{:08X})", code));
  if (code != 0) {
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return std::unexpected(out.empty() ? std::string("couldn't be read") : out);
  }
  return out;
}
#else
std::expected<std::string, std::string> run(const std::vector<std::string>&, int) {
  return std::unexpected("scanning isn't available on this system yet");
}
#endif

}  // namespace

Cache scan(const Cache& cache, const std::vector<std::string>& probeCommand,
           const std::function<void(const std::filesystem::path&)>& progress, int timeoutSeconds) {
  std::map<std::filesystem::path, const ScannedFile*> known;
  for (const auto& f : cache.files) known[f.file] = &f;
  Cache out;
  for (const auto& file : files()) {
    const auto modified = modifiedSeconds(file);
    const bool windows = windowsBridge(file);
    if (auto it = known.find(file); it != known.end() && it->second->modified == modified) {
      out.files.push_back(*it->second);
      for (auto& p : out.files.back().plugins) p.windows = windows;  // a cache from before the mark
      continue;
    }
    if (progress) progress(file);
    ScannedFile f{file, modified, {}, {}};
    auto args = probeCommand;
    args.push_back(file.string());
    if (auto text = run(args, timeoutSeconds); !text) f.error = probeAnswer(text.error());
    else if (auto list = pluginsFromJson(probeAnswer(*text)); !list) f.error = list.error();
    else f.plugins = std::move(*list);
    for (auto& p : f.plugins) p.windows = windows;
    out.files.push_back(std::move(f));
  }
  return out;
}

std::filesystem::path currentExecutable() {
#if defined(__APPLE__)
  char buf[4096];
  std::uint32_t size = sizeof buf;
  if (_NSGetExecutablePath(buf, &size) == 0) return std::filesystem::weakly_canonical(buf);
  return {};
#elif defined(__linux__)
  std::error_code ec;
  return std::filesystem::read_symlink("/proc/self/exe", ec);
#elif defined(_WIN32)
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size()) return {};
  buf.resize(n);
  return std::filesystem::path(buf);
#else
  return {};
#endif
}

}  // namespace tormix::audio::plugins
