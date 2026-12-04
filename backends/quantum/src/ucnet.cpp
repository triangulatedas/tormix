#include "tormix/quantum/ucnet.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <utility>

#include <zlib.h>

namespace tormix::ucnet {

namespace {

constexpr std::array<std::byte, 4> kMagic{std::byte{'U'}, std::byte{'C'}, std::byte{0x00}, std::byte{0x01}};
constexpr std::size_t kHeaderSize = 6;     // magic + u16 length
constexpr std::size_t kMinBody = 6;        // type(2) + cbytes(4)
constexpr std::size_t kMaxInflated = 64u * 1024u * 1024u;

void putU16(std::vector<std::byte>& out, std::uint16_t v) {
  out.push_back(std::byte(v & 0xFF));
  out.push_back(std::byte(v >> 8));
}

void putU32(std::vector<std::byte>& out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(std::byte((v >> (8 * i)) & 0xFF));
}

std::uint32_t getU32(std::span<const std::byte> b) {
  return std::to_integer<std::uint32_t>(b[0]) | (std::to_integer<std::uint32_t>(b[1]) << 8) |
         (std::to_integer<std::uint32_t>(b[2]) << 16) | (std::to_integer<std::uint32_t>(b[3]) << 24);
}

Error protocolError(std::string msg) { return Error{Error::Code::Protocol, std::move(msg)}; }

}  // namespace

std::vector<std::byte> encode(const Packet& packet) {
  std::vector<std::byte> out;
  const std::size_t bodyLen = kMinBody + packet.payload.size();
  if (bodyLen > 0xFFFF) return out;  // the length wouldn't fit: nothing rather than a broken stream
  out.reserve(kHeaderSize + bodyLen);
  out.insert(out.end(), kMagic.begin(), kMagic.end());
  putU16(out, static_cast<std::uint16_t>(bodyLen));
  for (std::size_t i = 0; i < 2; ++i)
    out.push_back(std::byte(i < packet.type.size() ? packet.type[i] : ' '));
  out.push_back(std::byte{packet.src});
  out.push_back(std::byte{0});
  out.push_back(std::byte{packet.dst});
  out.push_back(std::byte{0});
  out.insert(out.end(), packet.payload.begin(), packet.payload.end());
  return out;
}

void StreamDecoder::feed(std::span<const std::byte> data) { buffer_.insert(buffer_.end(), data.begin(), data.end()); }

std::optional<Packet> StreamDecoder::next() {
  for (;;) {
    auto it = std::search(buffer_.begin(), buffer_.end(), kMagic.begin(), kMagic.end());
    if (it == buffer_.end()) {
      // No magic yet: drop garbage but keep 3 bytes that may start a split magic.
      if (buffer_.size() > kMagic.size() - 1) {
        const auto drop = buffer_.size() - (kMagic.size() - 1);
        skipped_ += drop;
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(drop));
      }
      return std::nullopt;
    }
    if (it != buffer_.begin()) {
      skipped_ += static_cast<std::size_t>(it - buffer_.begin());
      buffer_.erase(buffer_.begin(), it);
    }
    if (buffer_.size() < kHeaderSize) return std::nullopt;
    const std::size_t bodyLen =
        std::to_integer<std::size_t>(buffer_[4]) | (std::to_integer<std::size_t>(buffer_[5]) << 8);
    if (bodyLen < kMinBody) {  // corrupt: resync past this magic
      skipped_ += kMagic.size();
      buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(kMagic.size()));
      continue;
    }
    if (buffer_.size() < kHeaderSize + bodyLen) return std::nullopt;

    const auto* body = buffer_.data() + kHeaderSize;
    Packet p;
    p.type = {static_cast<char>(body[0]), static_cast<char>(body[1])};
    p.src = std::to_integer<std::uint8_t>(body[2]);
    p.dst = std::to_integer<std::uint8_t>(body[4]);
    p.payload.assign(body + kMinBody, body + bodyLen);
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(kHeaderSize + bodyLen));
    return p;
  }
}

Packet makeUdpAnnounce(std::uint8_t endpoint, std::uint16_t udpPort) {
  Packet p{.type = "UM", .src = 0, .dst = endpoint, .payload = {}};
  putU16(p.payload, udpPort);
  return p;
}

Packet makeJson(std::uint8_t src, std::uint8_t dst, std::string_view json) {
  Packet p{.type = "JM", .src = src, .dst = dst, .payload = {}};
  putU32(p.payload, static_cast<std::uint32_t>(json.size()));
  for (char c : json) p.payload.push_back(std::byte(static_cast<unsigned char>(c)));
  return p;
}

Packet makeKeepAlive(std::uint8_t src, std::uint8_t dst) { return Packet{.type = "KA", .src = src, .dst = dst, .payload = {}}; }

Packet makeParamValue(std::uint8_t src, std::uint8_t dst, std::string_view path, float value) {
  Packet p{.type = "PV", .src = src, .dst = dst, .payload = {}};
  for (char c : path) p.payload.push_back(std::byte(static_cast<unsigned char>(c)));
  p.payload.push_back(std::byte{0});  // terminator
  p.payload.push_back(std::byte{0});  // two reserved bytes, always zero so far
  p.payload.push_back(std::byte{0});
  putU32(p.payload, std::bit_cast<std::uint32_t>(value));
  return p;
}

std::expected<std::string, Error> jsonText(const Packet& packet) {
  if (packet.payload.size() < 4) return std::unexpected(protocolError(packet.type + " payload too short"));
  const std::uint32_t declared = getU32(packet.payload);
  const std::span<const std::byte> rest{packet.payload.data() + 4, packet.payload.size() - 4};

  if (packet.type == "JM") {
    const auto n = std::min<std::size_t>(declared, rest.size());
    return std::string(reinterpret_cast<const char*>(rest.data()), n);
  }
  if (packet.type == "ZM" || packet.type == "ZB") {
    // The u32 is the *compressed* length; the inflated size is not announced.
    const auto input = rest.first(std::min<std::size_t>(declared, rest.size()));
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return std::unexpected(protocolError("inflateInit failed"));
    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
    zs.avail_in = static_cast<uInt>(input.size());
    std::string out;
    int rc = Z_OK;
    while (rc == Z_OK) {
      if (out.size() >= kMaxInflated) {
        inflateEnd(&zs);
        return std::unexpected(protocolError("inflated payload too large"));
      }
      const std::size_t chunk = std::max<std::size_t>(input.size() * 4, 16 * 1024);
      const std::size_t used = out.size();
      out.resize(used + chunk);
      zs.next_out = reinterpret_cast<Bytef*>(out.data() + used);
      zs.avail_out = static_cast<uInt>(chunk);
      rc = inflate(&zs, Z_NO_FLUSH);
      out.resize(used + (chunk - zs.avail_out));
      if (rc == Z_BUF_ERROR && zs.avail_in == 0) break;  // truncated input
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END) return std::unexpected(protocolError(std::format("zlib error {}", rc)));
    return out;
  }
  return std::unexpected(protocolError("packet type " + packet.type + " carries no JSON"));
}

namespace {
void putPath(std::vector<std::byte>& out, std::string_view path) {
  for (char c : path) out.push_back(std::byte(static_cast<unsigned char>(c)));
  out.push_back(std::byte{0});  // terminator
  out.push_back(std::byte{0});  // two reserved bytes
  out.push_back(std::byte{0});
}
}  // namespace

Packet makeStringValue(std::uint8_t src, std::uint8_t dst, std::string_view path, std::string_view text) {
  Packet p{.type = "PS", .src = src, .dst = dst, .payload = {}};
  putPath(p.payload, path);
  for (char c : text) p.payload.push_back(std::byte(static_cast<unsigned char>(c)));
  p.payload.push_back(std::byte{0});
  return p;
}

Packet makeColorValue(std::uint8_t src, std::uint8_t dst, std::string_view path, std::uint32_t abgr) {
  Packet p{.type = "PC", .src = src, .dst = dst, .payload = {}};
  putPath(p.payload, path);
  putU32(p.payload, abgr);
  return p;
}

Packet makeFileRequest(std::uint8_t src, std::uint8_t dst, std::uint16_t requestId, std::string_view name) {
  Packet p{.type = "FR", .src = src, .dst = dst, .payload = {}};
  p.payload.push_back(std::byte(requestId & 0xFF));
  p.payload.push_back(std::byte(requestId >> 8));
  for (char c : name) p.payload.push_back(std::byte(static_cast<unsigned char>(c)));
  p.payload.push_back(std::byte{0});
  p.payload.push_back(std::byte{0});
  return p;
}

std::expected<FileDataMsg, Error> parseFileData(const Packet& packet) {
  if (packet.type != "FD") return std::unexpected(protocolError("not an FD packet"));
  const auto& b = packet.payload;
  constexpr std::size_t kHeader = 14;
  if (b.size() < kHeader) return std::unexpected(protocolError("FD too short"));
  FileDataMsg msg;
  msg.requestId = static_cast<std::uint16_t>(std::to_integer<unsigned>(b[0]) | (std::to_integer<unsigned>(b[1]) << 8));
  msg.content.assign(reinterpret_cast<const char*>(b.data()) + kHeader, b.size() - kHeader);
  return msg;
}

namespace {
// path \0, 2 reserved bytes, 4 value bytes (PV and PC)
std::expected<std::pair<std::string, std::uint32_t>, Error> parsePathValue(const Packet& packet, std::string_view type) {
  if (packet.type != type) return std::unexpected(protocolError(std::format("not a {} packet", type)));
  const auto& b = packet.payload;
  auto nul = std::find(b.begin(), b.end(), std::byte{0});
  if (nul == b.end()) return std::unexpected(protocolError(std::format("{} without path terminator", type)));
  const auto pathLen = static_cast<std::size_t>(nul - b.begin());
  if (b.size() < pathLen + 1 + 2 + 4) return std::unexpected(protocolError(std::format("{} too short", type)));
  return std::pair{std::string(reinterpret_cast<const char*>(b.data()), pathLen),
                   getU32(std::span(b).subspan(pathLen + 3, 4))};
}
}  // namespace

std::expected<ParamValueMsg, Error> parseParamValue(const Packet& packet) {
  auto r = parsePathValue(packet, "PV");
  if (!r) return std::unexpected(r.error());
  return ParamValueMsg{std::move(r->first), std::bit_cast<float>(r->second)};
}

std::expected<StringValueMsg, Error> parseStringValue(const Packet& packet) {
  if (packet.type != "PS") return std::unexpected(protocolError("not a PS packet"));
  const auto& b = packet.payload;
  auto nul = std::find(b.begin(), b.end(), std::byte{0});
  if (nul == b.end()) return std::unexpected(protocolError("PS without path terminator"));
  const auto pathLen = static_cast<std::size_t>(nul - b.begin());
  if (b.size() < pathLen + 3) return std::unexpected(protocolError("PS too short"));
  StringValueMsg msg;
  msg.path.assign(reinterpret_cast<const char*>(b.data()), pathLen);
  const auto* text = reinterpret_cast<const char*>(b.data()) + pathLen + 3;
  const auto rest = b.size() - pathLen - 3;
  msg.text.assign(text, strnlen(text, rest));
  return msg;
}

std::expected<ColorValueMsg, Error> parseColorValue(const Packet& packet) {
  auto r = parsePathValue(packet, "PC");
  if (!r) return std::unexpected(r.error());
  return ColorValueMsg{std::move(r->first), r->second};
}

std::expected<MeterMsg, Error> parseMeters(std::span<const std::byte> d) {
  constexpr std::size_t kHeader = 20;  // magic 4, 2, "MS" 2, cbytes 4, "levl" 4, offset 2, count 2
  auto at = [&](std::size_t i) { return static_cast<char>(d[i]); };
  if (d.size() < kHeader || at(0) != 'U' || at(1) != 'C' || at(6) != 'M' || at(7) != 'S')
    return std::unexpected(protocolError("not an MS datagram"));
  if (at(12) != 'l' || at(13) != 'e' || at(14) != 'v' || at(15) != 'l')
    return std::unexpected(protocolError("MS datagram without levl block"));
  auto u16 = [&](std::size_t i) {
    return static_cast<std::uint16_t>(std::to_integer<unsigned>(d[i]) | (std::to_integer<unsigned>(d[i + 1]) << 8));
  };
  MeterMsg msg;
  msg.offset = u16(16);
  const std::size_t count = u16(18);
  if (d.size() < kHeader + count * 2) return std::unexpected(protocolError("MS datagram too short"));
  msg.levels.reserve(count);
  for (std::size_t i = 0; i < count; ++i) msg.levels.push_back(u16(kHeader + i * 2));
  return msg;
}

}  // namespace tormix::ucnet
