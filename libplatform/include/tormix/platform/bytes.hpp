#pragma once
// Little-endian numbers in byte buffers, for the device protocols (UCNet, Scarlett2) and
// file formats (WAV, .vstpreset): one copy for std::uint8_t and std::byte buffers alike. Reads past the end give 0.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tormix::bytes {

namespace detail {
template <class B>
std::uint32_t le(std::span<const B> b, std::size_t at, int n) {
  if (at + static_cast<std::size_t>(n) > b.size()) return 0;
  std::uint32_t v = 0;
  for (int i = 0; i < n; ++i) v |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(b[at + static_cast<std::size_t>(i)])) << (8 * i);
  return v;
}
template <class B>
void putLe(std::vector<B>& out, std::uint32_t v, int n) {
  for (int i = 0; i < n; ++i) out.push_back(static_cast<B>((v >> (8 * i)) & 0xFF));
}
}  // namespace detail

[[nodiscard]] inline std::uint16_t readLe16(std::span<const std::uint8_t> b, std::size_t at) {
  return static_cast<std::uint16_t>(detail::le(b, at, 2));
}
[[nodiscard]] inline std::uint16_t readLe16(std::span<const std::byte> b, std::size_t at) {
  return static_cast<std::uint16_t>(detail::le(b, at, 2));
}
[[nodiscard]] inline std::uint32_t readLe32(std::span<const std::uint8_t> b, std::size_t at) { return detail::le(b, at, 4); }
[[nodiscard]] inline std::uint32_t readLe32(std::span<const std::byte> b, std::size_t at) { return detail::le(b, at, 4); }

[[nodiscard]] inline std::uint64_t readLe64(std::span<const std::uint8_t> b, std::size_t at) {
  if (at + 8 > b.size()) return 0;
  return readLe32(b, at) | (static_cast<std::uint64_t>(readLe32(b, at + 4)) << 32);
}

inline void appendLe16(std::vector<std::uint8_t>& out, std::uint16_t v) { detail::putLe(out, v, 2); }
inline void appendLe16(std::vector<std::byte>& out, std::uint16_t v) { detail::putLe(out, v, 2); }
inline void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t v) { detail::putLe(out, v, 4); }
inline void appendLe32(std::vector<std::byte>& out, std::uint32_t v) { detail::putLe(out, v, 4); }

}  // namespace tormix::bytes
