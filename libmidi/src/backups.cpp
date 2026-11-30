#include "tormix/midi/backups.hpp"

#include <algorithm>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>

#include "tormix/midi/sysex.hpp"

namespace tormix::midi::backups {

std::string folderName(std::string_view device) {
  std::string out;
  for (char c : device) out += std::string_view("/\\:*?\"<>|").contains(c) || static_cast<unsigned char>(c) < 0x20 ? '-' : c;
  while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
  while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
  return out.empty() ? "Device" : out;
}

std::expected<std::filesystem::path, std::string> save(const std::filesystem::path& dir, std::string_view device,
                                                       std::span<const Message> messages) {
  if (messages.empty()) return std::unexpected("nothing to save");
  const auto folder = dir / folderName(device);
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  if (ec) return std::unexpected(std::format("can't make {}: {}", folder.string(), ec.message()));
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  char stamp[32];
  std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &tm);
  auto file = folder / (std::string(stamp) + ".syx");
  for (int n = 2; std::filesystem::exists(file, ec); ++n) file = folder / std::format("{} ({}).syx", stamp, n);
  const auto bytes = sysex::join(messages);
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  if (!out) return std::unexpected(std::format("can't write {}", file.string()));
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  if (!out) return std::unexpected(std::format("can't write {}", file.string()));
  return file;
}

std::vector<Backup> list(const std::filesystem::path& dir, std::string_view device) {
  std::vector<Backup> out;
  std::error_code ec;
  const auto folder = dir / folderName(device);
  for (const auto& e : std::filesystem::directory_iterator(folder, ec)) {
    if (e.path().extension() != ".syx") continue;
    out.push_back({e.path(), folderName(device), e.last_write_time(ec), e.path().stem().string()});
  }
  std::ranges::sort(out, [](const Backup& a, const Backup& b) { return a.when > b.when; });
  return out;
}

std::vector<std::string> devices(const std::filesystem::path& dir) {
  std::vector<std::string> out;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec))
    if (e.is_directory(ec) && !list(dir, e.path().filename().string()).empty()) out.push_back(e.path().filename().string());
  std::ranges::sort(out);
  return out;
}

std::expected<std::vector<Message>, std::string> load(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::unexpected(std::format("can't open {}", file.string()));
  const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  auto msgs = sysex::split(bytes);
  if (!msgs) return std::unexpected(std::format("{} isn't a SysEx file: {}", file.filename().string(), msgs.error()));
  return std::move(*msgs);
}

std::optional<Firmware> recogniseFirmware(std::span<const Message> messages) {
  if (messages.size() < 2) return std::nullopt;
  // Behringer X-Touch: data blocks F0 00 20 32 40 46 <part> ..., then F0 00 20 32 40 47 F7.
  // Part 00 is the firmware, 20 the boot loader (seen in X-TOUCH_sysex_update_1-25_1-07.syx).
  auto xtouch = [](const Message& m, std::uint8_t cmd) {
    const auto& b = m.bytes;
    return b.size() >= 7 && b[0] == 0xF0 && b[1] == 0x00 && b[2] == 0x20 && b[3] == 0x32 && b[4] == 0x40 && b[5] == cmd;
  };
  const bool data = std::all_of(messages.begin(), messages.end() - 1, [&](const Message& m) { return xtouch(m, 0x46); });
  if (data && xtouch(messages.back(), 0x47)) {
    const bool boot = std::ranges::any_of(messages, [](const Message& m) { return m.bytes.size() > 6 && m.bytes[6] == 0x20; });
    Firmware f;
    f.device = "Behringer X-Touch";
    f.what = std::format("{}, {} messages", boot ? "firmware and boot loader" : "firmware", messages.size());
    f.steps = "Switch the X-Touch off. Hold DISPLAY and switch it on, then let go: it starts in update mode "
              "and its USB port \"X-Touch UPDATE\" appears. It restarts by itself when the update is done.";
    f.port = "X-Touch UPDATE";
    f.gapMs = 100;
    return f;
  }
  return std::nullopt;
}

double sendSeconds(std::span<const Message> messages, int gapMs) {
  std::size_t bytes = 0;
  for (const auto& m : messages) bytes += m.bytes.size();
  return static_cast<double>(bytes) * 10.0 / 31250.0 + static_cast<double>(messages.size()) * gapMs / 1000.0;
}

}  // namespace tormix::midi::backups
