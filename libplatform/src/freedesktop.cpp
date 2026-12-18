#include "tormix/platform/freedesktop.hpp"

#if defined(__linux__)

#include "tormix/platform/paths.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <format>
#include <system_error>

namespace tormix::platform {

namespace fs = std::filesystem;

std::string percentEncodePath(std::string_view path) {
  std::string out;
  for (const char ch : path) {
    const auto c = static_cast<unsigned char>(ch);
    if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += ch;
    else out += std::format("%{:02X}", c);
  }
  return out;
}

std::string fileUri(const fs::path& path) {
  std::error_code ec;
  const auto abs = fs::absolute(path, ec);
  return "file://" + percentEncodePath((ec ? path : abs).string());
}

std::string uriToPath(std::string_view uri) {
  constexpr std::string_view kFile = "file://";
  if (!uri.starts_with(kFile)) return {};
  uri.remove_prefix(kFile.size());
  auto hex = [](char c) {
    return std::isdigit(static_cast<unsigned char>(c)) ? c - '0' : std::tolower(static_cast<unsigned char>(c)) - 'a' + 10;
  };
  std::string out;
  for (std::size_t i = 0; i < uri.size(); ++i) {
    if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
      out += static_cast<char>(hex(uri[i + 1]) * 16 + hex(uri[i + 2]));
      i += 2;
    } else {
      out += uri[i];
    }
  }
  return out;
}

namespace {

// The mount point a path is on: up from it while the device stays the same.
fs::path mountPoint(const fs::path& p, dev_t dev) {
  fs::path at = p;
  while (at.has_relative_path()) {
    struct stat st {};
    if (stat(at.parent_path().c_str(), &st) != 0 || st.st_dev != dev) break;
    at = at.parent_path();
  }
  return at;
}

std::string deletionDate() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &local);
  return buf;
}

std::string reason(int err) { return std::generic_category().message(err); }

}  // namespace

std::string moveToTrash(const fs::path& path) {
  std::error_code ec;
  const fs::path item = fs::absolute(path, ec).lexically_normal();
  struct stat st {};
  if (ec || lstat(item.c_str(), &st) != 0) return "It isn't there any more";
  fs::path dataHome;
  if (const char* d = std::getenv("XDG_DATA_HOME"); d && *d == '/') dataHome = d;
  else dataHome = homeDir() / ".local" / "share";
  fs::path trash = dataHome / "Trash";
  fs::create_directories(trash, ec);
  // On another file system than the home Trash: the Trash at the top of the item's own.
  fs::path top;
  struct stat home {};
  if (stat(trash.c_str(), &home) != 0 || home.st_dev != st.st_dev) {
    top = mountPoint(item, st.st_dev);
    trash = top / std::format(".Trash-{}", getuid());
  }
  for (const auto* sub : {"files", "info"}) {
    ec.clear();
    fs::create_directories(trash / sub, ec);
    if (ec) return std::format("Couldn't make the Trash at {}: {}", trash.string(), ec.message());
  }
  if (!top.empty()) fs::permissions(trash, fs::perms::owner_all, ec);  // the spec: the user's only
  // The info file first, so the Trash always knows where an item came from. A $topdir Trash
  // keeps paths relative to its top, the home Trash absolute ones.
  const std::string where = top.empty() ? item.string() : item.lexically_relative(top).string();
  const std::string info = std::format("[Trash Info]\nPath={}\nDeletionDate={}\n", percentEncodePath(where), deletionDate());
  const std::string base = item.filename().string();
  for (int n = 1; n < 1000; ++n) {
    const std::string name = n == 1 ? base : std::format("{}.{}", base, n);
    const fs::path infoFile = trash / "info" / (name + ".trashinfo");
    const int fd = ::open(infoFile.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
      if (errno == EEXIST) continue;  // that name is in the Trash already: the next one
      return std::format("Couldn't write into the Trash: {}", reason(errno));
    }
    const bool written = ::write(fd, info.data(), info.size()) == static_cast<ssize_t>(info.size());
    ::close(fd);
    if (written && std::rename(item.c_str(), (trash / "files" / name).c_str()) == 0) return "";
    const int why = written ? errno : EIO;
    fs::remove(infoFile, ec);
    return std::format("Couldn't move it to the Trash: {}", reason(why));
  }
  return "The Trash holds too many items of that name";
}

}  // namespace tormix::platform

#endif
