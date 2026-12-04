#include "tormix/platform/processes.hpp"

#include <algorithm>
#include <cctype>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#elif defined(__linux__)
#include <filesystem>
#include <fstream>
#include <system_error>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace tormix::platform {

namespace {

std::string lower(std::string s) {
  std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string baseName(const std::string& path) {
  auto pos = path.find_last_of("/\\");
  return pos == std::string::npos ? path : path.substr(pos + 1);
}

}  // namespace

#if defined(__APPLE__)
std::vector<ProcessInfo> listProcesses() {
  std::vector<ProcessInfo> out;
  int count = proc_listallpids(nullptr, 0);
  if (count <= 0) return out;
  std::vector<pid_t> pids(static_cast<std::size_t>(count) + 64);
  count = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
  for (int i = 0; i < count; ++i) {
    const pid_t pid = pids[static_cast<std::size_t>(i)];
    if (pid <= 0) continue;
    char path[PROC_PIDPATHINFO_MAXSIZE] = {};
    ProcessInfo info{.pid = pid};
    if (proc_pidpath(pid, path, sizeof(path)) > 0) {
      info.path = path;
      info.name = baseName(info.path);
    } else {
      char name[2 * MAXCOMLEN + 1] = {};
      if (proc_name(pid, name, sizeof(name)) > 0) info.name = name;
    }
    if (!info.name.empty()) out.push_back(std::move(info));
  }
  return out;
}
#elif defined(__linux__)
std::vector<ProcessInfo> listProcesses() {
  namespace fs = std::filesystem;
  std::vector<ProcessInfo> out;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator("/proc", ec)) {
    const auto dirName = entry.path().filename().string();
    if (dirName.empty() || !std::ranges::all_of(dirName, [](unsigned char c) { return std::isdigit(c); }))
      continue;
    ProcessInfo info{.pid = std::stoi(dirName)};
    std::error_code linkEc;
    auto exe = fs::read_symlink(entry.path() / "exe", linkEc);
    if (!linkEc) info.path = exe.string();
    std::ifstream comm(entry.path() / "comm");
    std::getline(comm, info.name);
    if (info.name.empty() && !info.path.empty()) info.name = baseName(info.path);
    if (!info.name.empty()) out.push_back(std::move(info));
  }
  return out;
}
#elif defined(_WIN32)
std::vector<ProcessInfo> listProcesses() {
  std::vector<ProcessInfo> out;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL ok = Process32First(snap, &entry); ok; ok = Process32Next(snap, &entry)) {
    ProcessInfo info{.pid = static_cast<int>(entry.th32ProcessID)};
#if defined(UNICODE)
    char buf[MAX_PATH * 4] = {};
    WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, buf, sizeof(buf), nullptr, nullptr);
    info.name = buf;
#else
    info.name = entry.szExeFile;
#endif
    out.push_back(std::move(info));
  }
  CloseHandle(snap);
  return out;
}
#else
std::vector<ProcessInfo> listProcesses() { return {}; }
#endif

bool matches(const ProcessRule& rule, const ProcessInfo& proc) {
  const auto name = lower(proc.name);
  const auto path = lower(proc.path);
  return std::ranges::any_of(rule.patterns, [&](const std::string& pattern) {
    const auto p = lower(pattern);
    return name.find(p) != std::string::npos || path.find(p) != std::string::npos;
  });
}

std::vector<RuleResult> checkRules(std::span<const ProcessRule> rules, std::span<const ProcessInfo> processes) {
  std::vector<RuleResult> results;
  results.reserve(rules.size());
  for (const auto& rule : rules) {
    RuleResult r{.rule = &rule};
    for (const auto& proc : processes)
      if (matches(rule, proc)) r.matches.push_back(proc);
    switch (rule.kind) {
      case RuleKind::Required: r.ok = !r.matches.empty(); break;
      case RuleKind::Conflicting: r.ok = r.matches.empty(); break;
      case RuleKind::Info: r.ok = true; break;
    }
    results.push_back(std::move(r));
  }
  return results;
}

}  // namespace tormix::platform
