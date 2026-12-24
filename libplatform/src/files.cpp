#include "tormix/platform/files.hpp"
#include "tormix/platform/paths.hpp"

#include <cerrno>
#include <cstring>
#include <format>
#include <fstream>
#include <sstream>
#include <system_error>

#if defined(_WIN32)
#include <cstdio>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace tormix::platform {

namespace {

std::string reason() { return std::generic_category().message(errno); }

#if !defined(_WIN32)
// Flushes what was written to `fd` to the disk.
bool flush(int fd) {
#if defined(__APPLE__)
  // fsync only reaches the drive's cache on macOS; F_FULLFSYNC reaches the medium. Some file
  // systems (network, FAT) don't support it: fall back to fsync.
  if (::fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
  if (::fsync(fd) == 0) return true;
  // A file system that can't flush (some network and FUSE ones): written all the same.
  return errno == EINVAL || errno == ENOTSUP || errno == ENOSYS;
}

// Writes all of `text` to `fd` and flushes it to the disk.
bool writeAll(int fd, std::string_view text) {
  while (!text.empty()) {
    const auto n = ::write(fd, text.data(), text.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    text.remove_prefix(static_cast<std::size_t>(n));
  }
  return flush(fd);
}
#endif

}  // namespace

std::expected<void, std::string> writeFileAtomic(const std::filesystem::path& file, std::string_view text) {
  std::error_code ec;
  if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
  const auto tmp = std::filesystem::path(file).concat(".tmp");
  auto fail = [&](std::string why) -> std::expected<void, std::string> {
    std::error_code ignored;
    std::filesystem::remove(tmp, ignored);
    return std::unexpected(std::format("cannot write {}: {}", tildePath(file), why));
  };
#if defined(_WIN32)
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return fail("cannot create the temporary file");
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) return fail("write failed (disk full?)");
  }
#else
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return fail(reason());
  const bool written = writeAll(fd, text);
  const auto why = written ? std::string{} : reason();
  if (::close(fd) != 0 && written) return fail(reason());
  if (!written) return fail(why);
#endif
  std::filesystem::rename(tmp, file, ec);  // atomic replace
  if (ec) return fail(ec.message());
  return {};
}

std::expected<void, std::string> replaceFile(const std::filesystem::path& written, const std::filesystem::path& file) {
  std::string why;
#if !defined(_WIN32)
  if (const int fd = ::open(written.c_str(), O_RDONLY | O_CLOEXEC); fd < 0) {
    why = reason();
  } else {
    if (!flush(fd)) why = reason();
    ::close(fd);
  }
#endif
  std::error_code ec;
  if (why.empty()) {
    std::filesystem::rename(written, file, ec);
    if (!ec) return {};
    why = ec.message();
  }
  std::filesystem::remove(written, ec);
  return std::unexpected(std::format("cannot write {}: {}", tildePath(file), why));
}

std::expected<std::string, std::string> readFile(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::unexpected(std::format("cannot read {}", tildePath(file)));
  std::ostringstream ss;
  ss << in.rdbuf();
  if (in.bad()) return std::unexpected(std::format("cannot read {}", tildePath(file)));
  return std::move(ss).str();
}

std::filesystem::path keepAside(const std::filesystem::path& file) {
  const auto bad = std::filesystem::path(file).concat(".bad");
  std::error_code ec;
  std::filesystem::remove(bad, ec);
  std::filesystem::rename(file, bad, ec);
  return ec ? std::filesystem::path{} : bad;
}

}  // namespace tormix::platform
