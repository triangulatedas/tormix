#pragma once
// A test's own folder or file in the system's temp folder: the name plus this process's id, so
// tests run side by side (ctest -j starts one process per test case) never share one.

#include <filesystem>
#include <format>
#include <string_view>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace tormix::test {

inline std::filesystem::path tempPath(std::string_view name) {
#if defined(_WIN32)
  const auto pid = ::_getpid();
#else
  const auto pid = ::getpid();
#endif
  // "name.json" -> "name-123.json": the extension stays last.
  const std::filesystem::path p(name);
  return std::filesystem::temp_directory_path() / std::format("{}-{}{}", p.stem().string(), pid, p.extension().string());
}

}  // namespace tormix::test
