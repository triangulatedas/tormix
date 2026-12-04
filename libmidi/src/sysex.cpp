#include "tormix/midi/sysex.hpp"

#include <cassert>
#include <array>
#include <cctype>
#include <format>

namespace tormix::midi::sysex {

namespace {

std::string addressText(std::uint32_t a, int size) {
  return size == 3 ? std::format("{:02X} {:02X} {:02X}", (a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF)
                   : std::format("{:02X} {:02X} {:02X} {:02X}", (a >> 24) & 0xFF, (a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF);
}

// Older Roland gear with one-byte model ids and 3-byte addresses.
bool threeByteAddress(std::span<const std::uint8_t> model) {
  if (model.size() != 1) return false;
  switch (model[0]) {
    case 0x14:  // D-50
    case 0x16:  // MT-32, D-110, D-10/D-20, CM-32L
    case 0x23:  // U-110
    case 0x2B:  // U-20 / U-220
      return true;
    default: return false;
  }
}

std::string manufacturerName(std::span<const std::uint8_t> b, std::size_t& idLen) {
  idLen = 1;
  if (b.size() < 2) return "?";
  switch (b[1]) {
    case 0x7E: return "Universal (non-realtime)";
    case 0x7F: return "Universal (realtime)";
    case 0x7D: return "Non-commercial";
    case 0x41: return "Roland";
    case 0x42: return "Korg";
    case 0x43: return "Yamaha";
    case 0x40: return "Kawai";
    case 0x44: return "Casio";
    case 0x47: return "Akai";
    case 0x01: return "Sequential";
    case 0x04: return "Moog";
    case 0x06: return "Lexicon";
    case 0x10: return "Oberheim";
    case 0x18: return "E-mu";
    case 0x00:
      idLen = 3;
      if (b.size() >= 4) {
        if (b[2] == 0x20 && b[3] == 0x32) return "Behringer";
        if (b[2] == 0x20 && b[3] == 0x29) return "Focusrite / Novation";
        if (b[2] == 0x00 && b[3] == 0x66) return "Mackie";
        if (b[2] == 0x20 && b[3] == 0x6B) return "Arturia";
        if (b[2] == 0x21 && b[3] == 0x09) return "Native Instruments";
        if (b[2] == 0x01 && b[3] == 0x06) return "PreSonus";
        if (b[2] == 0x00 && b[3] == 0x0E) return "Alesis";
        return std::format("id 00 {:02X} {:02X}", b[2], b[3]);
      }
      return "?";
    default: return std::format("id {:02X}", b[1]);
  }
}

}  // namespace

std::expected<std::vector<Message>, std::string> split(std::span<const std::uint8_t> bytes) {
  std::vector<Message> out;
  std::optional<std::size_t> start;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const auto b = bytes[i];
    if (b == 0xF0) {
      if (start) return std::unexpected(std::format("a message at byte {} has no end (F7)", *start));
      start = i;
    } else if (b == 0xF7) {
      if (start) {
        Message m;
        // Realtime bytes (a clock running while the dump was taken) aren't part of it.
        for (std::size_t k = *start; k <= i; ++k)
          if (bytes[k] < 0xF8) m.bytes.push_back(bytes[k]);
        out.push_back(std::move(m));
        start.reset();
      }
    } else if (start && b >= 0x80 && b < 0xF8) {
      return std::unexpected(std::format("the message at byte {} is broken by {:02X} at byte {}", *start, b, i));
    }
  }
  if (start) return std::unexpected(std::format("the last message (from byte {}) has no end (F7)", *start));
  return out;
}

std::vector<std::uint8_t> join(std::span<const Message> messages) {
  std::vector<std::uint8_t> out;
  for (const auto& m : messages) out.insert(out.end(), m.bytes.begin(), m.bytes.end());
  return out;
}

std::expected<std::vector<std::uint8_t>, std::string> parseHex(std::string_view text) {
  std::vector<std::uint8_t> out;
  std::size_t i = 0;
  auto isSep = [](char c) { return std::isspace(static_cast<unsigned char>(c)) || c == ',' || c == ';'; };
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  while (i < text.size()) {
    if (isSep(text[i])) {
      ++i;
      continue;
    }
    if (text[i] == '$') ++i;
    else if (text.substr(i, 2) == "0x" || text.substr(i, 2) == "0X") i += 2;
    const auto start = i;
    while (i < text.size() && !isSep(text[i]) && i - start < 2) ++i;
    const auto tok = text.substr(start, i - start);
    // A run of hex digits without spaces ("F04110"): take two at a time.
    if (tok.size() != 2 || digit(tok[0]) < 0 || digit(tok[1]) < 0) {
      std::size_t end = start;
      while (end < text.size() && !isSep(text[end])) ++end;
      return std::unexpected(std::format("'{}' is not a hex byte", text.substr(start, end - start)));
    }
    out.push_back(static_cast<std::uint8_t>(digit(tok[0]) * 16 + digit(tok[1])));
  }
  return out;
}

std::string hex(std::span<const std::uint8_t> bytes, std::size_t maxBytes) {
  std::string s;
  const std::size_t n = maxBytes && bytes.size() > maxBytes ? maxBytes : bytes.size();
  for (std::size_t i = 0; i < n; ++i) s += std::format("{}{:02X}", i ? " " : "", bytes[i]);
  if (n < bytes.size()) s += std::format(" ... ({} bytes)", bytes.size());
  return s;
}

Message identityRequest(int device) {
  Message m;
  m.bytes = {0xF0, 0x7E, static_cast<std::uint8_t>(device & 0x7F), 0x06, 0x01, 0xF7};
  return m;
}

std::uint8_t rolandChecksum(std::span<const std::uint8_t> addressAndData) {
  unsigned sum = 0;
  for (auto b : addressAndData) sum += b;
  return static_cast<std::uint8_t>((128 - sum % 128) % 128);
}

std::optional<Roland> parseRoland(const Message& m) {
  const auto& b = m.bytes;
  // F0 41 dev model... cmd a a a a data... sum F7
  if (b.size() < 10 || b[0] != 0xF0 || b[1] != 0x41 || b.back() != 0xF7) return std::nullopt;
  for (std::size_t modelLen = 1; modelLen <= 4; ++modelLen) {
    const std::size_t cmd = 3 + modelLen;
    if (cmd + 6 > b.size()) break;
    if (b[cmd] != 0x11 && b[cmd] != 0x12 && b[cmd] != 0x40 && b[cmd] != 0x41 && b[cmd] != 0x42) continue;
    const std::span<const std::uint8_t> body(b.data() + cmd + 1, b.size() - cmd - 3);  // address + data
    if (body.size() < 4) continue;
    if (rolandChecksum(body) != b[b.size() - 2]) continue;
    Roland r;
    r.device = b[2];
    r.model.assign(b.begin() + 3, b.begin() + static_cast<std::ptrdiff_t>(cmd));
    r.command = b[cmd];
    r.addressSize = threeByteAddress(r.model) ? 3 : 4;
    const auto n = static_cast<std::size_t>(r.addressSize);
    for (std::size_t i = 0; i < n; ++i) r.address = (r.address << 8) | body[i];
    r.data.assign(body.begin() + static_cast<std::ptrdiff_t>(n), body.end());
    r.checksumOk = true;
    return r;
  }
  return std::nullopt;
}

std::optional<Handshake> parseHandshake(const Message& m) {
  const auto& b = m.bytes;
  if (b.size() < 6 || b[0] != 0xF0 || b[1] != 0x41 || b.back() != 0xF7) return std::nullopt;
  // With an address (WSD, DAT): the checksum tells the model id's length.
  if (auto r = parseRoland(m); r && (r->command == 0x40 || r->command == 0x42))
    return Handshake{r->command == 0x40 ? Handshake::Kind::WantToSend : Handshake::Kind::Data, r->device, r->model};
  // Without (EOD, ERR, RJC): F0 41 dev model.. cmd F7.
  const auto cmd = b[b.size() - 2];
  Handshake::Kind kind;
  switch (cmd) {
    case 0x45: kind = Handshake::Kind::End; break;
    case 0x4E: kind = Handshake::Kind::Error; break;
    case 0x4F: kind = Handshake::Kind::Reject; break;
    default: return std::nullopt;
  }
  if (b.size() > 3 + 4 + 2) return std::nullopt;  // model ids are 1-4 bytes
  return Handshake{kind, b[2], std::vector<std::uint8_t>(b.begin() + 3, b.end() - 2)};
}

namespace {
Message handshakeReply(const Handshake& h, std::uint8_t cmd) {
  Message m;
  m.bytes = {0xF0, 0x41, static_cast<std::uint8_t>(h.device & 0x7F)};
  m.bytes.insert(m.bytes.end(), h.model.begin(), h.model.end());
  m.bytes.push_back(cmd);
  m.bytes.push_back(0xF7);
  return m;
}
}  // namespace

Message rolandAck(const Handshake& h) { return handshakeReply(h, 0x43); }
Message rolandError(const Handshake& h) { return handshakeReply(h, 0x4E); }

Message dataAsDt1(const Message& m) {
  auto r = parseRoland(m);
  if (!r || r->command != 0x42) return m;
  Message out = m;
  out.bytes[3 + r->model.size()] = 0x12;
  return out;
}

Message rolandRequest(int device, std::span<const std::uint8_t> model, std::uint32_t address, std::uint32_t size) {
  assert(isRoland7(address) && isRoland7(size) && "Roland addresses and sizes come in 7-bit bytes: roland7()");
  Message m;
  m.bytes = {0xF0, 0x41, static_cast<std::uint8_t>(device & 0x7F)};
  m.bytes.insert(m.bytes.end(), model.begin(), model.end());
  m.bytes.push_back(0x11);
  std::array<std::uint8_t, 8> body{};
  for (int i = 0; i < 4; ++i) {
    body[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((address >> (24 - 8 * i)) & 0x7F);
    body[static_cast<std::size_t>(4 + i)] = static_cast<std::uint8_t>((size >> (24 - 8 * i)) & 0x7F);
  }
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(rolandChecksum(body));
  m.bytes.push_back(0xF7);
  return m;
}

std::string nameAt(std::span<const std::uint8_t> bytes, std::size_t from, std::size_t n) {
  std::string s;
  for (std::size_t i = from; i < from + n && i < bytes.size(); ++i)
    s += bytes[i] >= 0x20 && bytes[i] < 0x7F ? static_cast<char>(bytes[i]) : ' ';
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

Message rolandSet(int device, std::span<const std::uint8_t> model, std::uint32_t address, std::span<const std::uint8_t> data) {
  assert(isRoland7(address) && "Roland addresses come in 7-bit bytes: roland7()");
  std::vector<std::uint8_t> body;
  for (int shift : {24, 16, 8, 0}) body.push_back(static_cast<std::uint8_t>((address >> shift) & 0x7F));
  body.insert(body.end(), data.begin(), data.end());
  Message m;
  m.bytes = {0xF0, 0x41, static_cast<std::uint8_t>(device & 0x7F)};
  m.bytes.insert(m.bytes.end(), model.begin(), model.end());
  m.bytes.push_back(0x12);
  m.bytes.insert(m.bytes.end(), body.begin(), body.end());
  m.bytes.push_back(rolandChecksum(body));
  m.bytes.push_back(0xF7);
  return m;
}

Info describe(const Message& m) {
  Info info;
  const auto& b = m.bytes;
  std::size_t idLen = 1;
  info.manufacturer = manufacturerName(b, idLen);
  if (b.size() >= 6 && b[1] == 0x7E && b[3] == 0x06 && b[4] == 0x01) {
    info.what = "Identity request";
  } else if (b.size() >= 6 && b[1] == 0x7E && b[3] == 0x06 && b[4] == 0x02) {
    std::size_t len = 1;
    const auto who = b.size() > 5 ? manufacturerName(std::span(b).subspan(4), len) : std::string("?");
    info.what = std::format("Identity reply: {}", who);
  } else if (auto h = parseHandshake(m); h && h->kind != Handshake::Kind::Data && h->kind != Handshake::Kind::WantToSend) {
    info.what = h->kind == Handshake::Kind::End     ? "End of data (handshake)"
                : h->kind == Handshake::Kind::Error ? "Communication error (handshake)"
                                                    : "Rejected (handshake)";
  } else if (auto r = parseRoland(m)) {
    if (r->command == 0x40 || r->command == 0x41) {
      info.what = std::format("{} at {} (handshake)", r->command == 0x40 ? "Wants to send data" : "Requests data",
                              addressText(r->address, r->addressSize));
      return info;
    }
    info.what = r->command != 0x11
                    ? std::format("Data set ({}) at {}, {} bytes", r->command == 0x42 ? "DAT" : "DT1",
                                  addressText(r->address, r->addressSize), r->data.size())
                    : std::format("Data request (RQ1) at {}", addressText(r->address, r->addressSize));
  } else {
    info.what = std::format("{} bytes", b.size());
  }
  return info;
}

}  // namespace tormix::midi::sysex
