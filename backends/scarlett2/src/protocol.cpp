#include "tormix/scarlett2/protocol.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace tormix::scarlett2 {

namespace {

constexpr std::array<std::uint16_t, kPortTypes> kPortBase{
    0x000,  // None
    0x080,  // Analogue
    0x180,  // S/PDIF
    0x200,  // ADAT
    0x300,  // Mix
    0x600,  // PCM
};

constexpr std::array<Model, 1> kModels{{
    {
        .name = "Scarlett 18i20 2nd Gen",
        .productId = 0x8201,
        //            sources, destinations
        .ports = {{{1, 0}, {8, 10}, {2, 2}, {8, 8}, {10, 18}, {20, 18}}},
        .lineOutNames = {"Monitor L", "Monitor R", "", "", "", "", "Headphones 1 L", "Headphones 1 R",
                         "Headphones 2 L", "Headphones 2 R"},
        .config = {.dimMute = 0x31,
                   .lineOutVolume = 0x34,
                   .muteSwitch = 0x5c,
                   .swHwSwitch = 0x66,
                   .masterVolume = 0x76,
                   .standalone = 0x8d},
        // Meters 0..17 are the recording channels (destinations 38..55), then 0..37.
        .meterMap = {{{38, 18}, {0, 38}, {0, 0}}},
        .muxTables = {{
            {{{PortType::Pcm, 0, 18}, {PortType::Analogue, 0, 10}, {PortType::Spdif, 0, 2},
              {PortType::Adat, 0, 8}, {PortType::Mix, 0, 18}, {PortType::None, 0, 8}}},
            {{{PortType::Pcm, 0, 14}, {PortType::Analogue, 0, 10}, {PortType::Spdif, 0, 2},
              {PortType::Adat, 0, 4}, {PortType::Mix, 0, 18}, {PortType::None, 0, 8}}},
            {{{PortType::Pcm, 0, 10}, {PortType::Analogue, 0, 10}, {PortType::Spdif, 0, 2},
              {PortType::Mix, 0, 18}, {PortType::None, 0, 6}}},
        }},
    },
}};

std::size_t typeIndex(PortType t) { return static_cast<std::size_t>(t); }

std::optional<Port> flatToPort(const Model& m, int flat, bool destination) {
  if (flat < 0) return std::nullopt;
  for (std::size_t t = 0; t < kPortTypes; ++t) {
    const int n = destination ? m.ports[t].destinations : m.ports[t].sources;
    if (flat < n) return Port{static_cast<PortType>(t), flat};
    flat -= n;
  }
  return std::nullopt;
}

int portToFlat(const Model& m, Port p, bool destination) {
  int base = 0;
  for (std::size_t t = 0; t < kPortTypes; ++t) {
    const int n = destination ? m.ports[t].destinations : m.ports[t].sources;
    if (t == typeIndex(p.type)) return p.index >= 0 && p.index < n ? base + p.index : -1;
    base += n;
  }
  return -1;
}

}  // namespace

bool isReadOnly(std::uint32_t command) {
  switch (command) {
    case cmd::Init1:
    case cmd::Init2:
    case cmd::GetMeter:
    case cmd::GetMix:
    case cmd::GetMux:
    case cmd::GetSync:
    case cmd::GetData:
      return true;
    default:
      return false;
  }
}

std::uint16_t readLe16(std::span<const std::uint8_t> b, std::size_t at) {
  if (at + 2 > b.size()) return 0;
  return static_cast<std::uint16_t>(b[at] | (b[at + 1] << 8));
}

std::uint32_t readLe32(std::span<const std::uint8_t> b, std::size_t at) {
  if (at + 4 > b.size()) return 0;
  return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8) |
         (static_cast<std::uint32_t>(b[at + 2]) << 16) | (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

void appendLe16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xff));
  out.push_back(static_cast<std::uint8_t>(v >> 8));
}

void appendLe32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xff));
}

std::vector<std::uint8_t> encodeRequest(std::uint32_t command, std::uint16_t seq,
                                        std::span<const std::uint8_t> payload) {
  std::vector<std::uint8_t> out;
  out.reserve(kHeaderSize + payload.size());
  appendLe32(out, command);
  appendLe16(out, static_cast<std::uint16_t>(payload.size()));
  appendLe16(out, seq);
  appendLe32(out, 0);  // error
  appendLe32(out, 0);  // pad
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

std::expected<Packet, std::string> decodePacket(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kHeaderSize) return std::unexpected(std::format("packet too short ({} bytes)", bytes.size()));
  Packet p;
  p.cmd = readLe32(bytes, 0);
  p.size = readLe16(bytes, 4);
  p.seq = readLe16(bytes, 6);
  p.error = readLe32(bytes, 8);
  p.pad = readLe32(bytes, 12);
  p.data.assign(bytes.begin() + kHeaderSize, bytes.end());
  return p;
}

std::expected<void, std::string> checkResponse(const Packet& resp, std::uint32_t command, std::uint16_t seq,
                                               std::size_t expectedSize) {
  if (resp.cmd != command)
    return std::unexpected(std::format("answer is for command {:#x}, not {:#x}", resp.cmd, command));
  const bool initSeq = seq == 1 && resp.seq == 0;
  if (resp.seq != seq && !initSeq)
    return std::unexpected(std::format("answer has sequence {}, expected {}", resp.seq, seq));
  if (resp.size != expectedSize || resp.data.size() < expectedSize)
    return std::unexpected(std::format("answer has {} bytes, expected {}", resp.size, expectedSize));
  if (resp.error != 0) return std::unexpected(std::format("device reports error {}", resp.error));
  if (resp.pad != 0) return std::unexpected(std::format("answer has unexpected pad {:#x}", resp.pad));
  return {};
}

// ---------- models and ports ----------

std::span<const Model> models() { return kModels; }

const Model* findModel(std::uint16_t productId) {
  auto it = std::ranges::find(kModels, productId, &Model::productId);
  return it == kModels.end() ? nullptr : &*it;
}

int sourceCount(const Model& m) {
  int n = 0;
  for (const auto& p : m.ports) n += p.sources;
  return n;
}

int destinationCount(const Model& m) {
  int n = 0;
  for (const auto& p : m.ports) n += p.destinations;
  return n;
}

int lineOutCount(const Model& m) { return m.ports[typeIndex(PortType::Analogue)].destinations; }
int mixCount(const Model& m) { return m.ports[typeIndex(PortType::Mix)].sources; }
int mixInputCount(const Model& m) { return m.ports[typeIndex(PortType::Mix)].destinations; }

std::optional<Port> sourceAt(const Model& m, int flat) { return flatToPort(m, flat, false); }
std::optional<Port> destinationAt(const Model& m, int flat) { return flatToPort(m, flat, true); }
int sourceIndex(const Model& m, Port p) { return portToFlat(m, p, false); }
int destinationIndex(const Model& m, Port p) { return portToFlat(m, p, true); }

std::uint16_t portId(Port p) {
  return static_cast<std::uint16_t>(kPortBase[typeIndex(p.type)] + p.index);
}

std::optional<Port> portFromId(const Model& m, std::uint16_t id, bool destination) {
  for (std::size_t t = 0; t < kPortTypes; ++t) {
    const int n = destination ? m.ports[t].destinations : m.ports[t].sources;
    if (n > 0 && id >= kPortBase[t] && id < kPortBase[t] + n)
      return Port{static_cast<PortType>(t), id - kPortBase[t]};
  }
  return std::nullopt;
}

std::string sourceName(const Model& /*m*/, Port p) {
  const int n = p.index + 1;
  switch (p.type) {
    case PortType::None: return "Off";
    case PortType::Analogue: return std::format("Analogue in {}", n);
    case PortType::Spdif: return std::format("S/PDIF in {}", n);
    case PortType::Adat: return std::format("ADAT in {}", n);
    case PortType::Mix: return std::format("Mix {}", static_cast<char>('A' + p.index));
    case PortType::Pcm: return std::format("Playback {}", n);
  }
  return "?";
}

std::string destinationName(const Model& m, Port p) {
  const int n = p.index + 1;
  switch (p.type) {
    case PortType::None: return "Off";
    case PortType::Analogue: {
      const auto idx = static_cast<std::size_t>(p.index);
      if (idx < m.lineOutNames.size() && !m.lineOutNames[idx].empty())
        return std::format("Line out {} ({})", n, m.lineOutNames[idx]);
      return std::format("Line out {}", n);
    }
    case PortType::Spdif: return std::format("S/PDIF out {}", n);
    case PortType::Adat: return std::format("ADAT out {}", n);
    case PortType::Mix: return std::format("Mixer in {}", n);
    case PortType::Pcm: return std::format("To computer {}", n);
  }
  return "?";
}

std::vector<int> decodeRouting(const Model& m, std::span<const std::uint8_t> data) {
  std::vector<int> routing(static_cast<std::size_t>(destinationCount(m)), -1);
  for (std::size_t at = 0; at + 4 <= data.size(); at += 4) {
    const std::uint32_t e = readLe32(data, at);
    const auto dst = portFromId(m, static_cast<std::uint16_t>(e & 0xfff), true);
    const auto src = portFromId(m, static_cast<std::uint16_t>((e >> 12) & 0xfff), false);
    if (!dst || !src) continue;
    const int d = destinationIndex(m, *dst);
    if (d >= 0) routing[static_cast<std::size_t>(d)] = sourceIndex(m, *src);
  }
  return routing;
}

std::expected<std::vector<std::uint8_t>, std::string> encodeSetMux(const Model& m, std::span<const int> routing,
                                                                  int table) {
  if (table < 0 || static_cast<std::size_t>(table) >= kMuxTables)
    return std::unexpected(std::format("no routing table {}", table));
  if (routing.size() != static_cast<std::size_t>(destinationCount(m)))
    return std::unexpected("routing has the wrong size");
  std::vector<std::uint8_t> out;
  appendLe16(out, 0);  // pad
  appendLe16(out, static_cast<std::uint16_t>(table));
  for (const auto& run : m.muxTables[static_cast<std::size_t>(table)]) {
    if (run.count == 0) break;
    for (int j = 0; j < run.count; ++j) {
      if (run.type == PortType::None) {
        appendLe32(out, 0);
        continue;
      }
      const Port dst{run.type, run.start + j};
      const int d = destinationIndex(m, dst);
      if (d < 0) return std::unexpected("routing table names an unknown destination");
      const auto src = sourceAt(m, routing[static_cast<std::size_t>(d)]);
      if (!src) return std::unexpected(std::format("{}: source unknown", destinationName(m, dst)));
      appendLe32(out, static_cast<std::uint32_t>(portId(dst)) | (static_cast<std::uint32_t>(portId(*src)) << 12));
    }
  }
  return out;
}

std::vector<std::uint8_t> encodeSetMix(int mix, std::span<const std::uint16_t> gains) {
  std::vector<std::uint8_t> out;
  appendLe16(out, static_cast<std::uint16_t>(mix));
  for (auto g : gains) appendLe16(out, g);
  return out;
}

std::vector<std::uint8_t> encodeSetData(std::uint32_t offset, std::uint32_t size, std::uint32_t value) {
  std::vector<std::uint8_t> out;
  appendLe32(out, offset);
  appendLe32(out, size);
  for (std::uint32_t i = 0; i < size && i < 4; ++i) out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xff));
  return out;
}

// ---------- levels ----------

double mixValueToDb(std::uint16_t value) {
  if (value == 0) return -std::numeric_limits<double>::infinity();
  return 20.0 * std::log10(value / 8192.0);
}

std::uint16_t mixDbToValue(double db) {
  if (!(db > kMixMinDb)) return 0;  // also NaN
  const double step = std::round(std::min(db, kMixMaxDb) * 2.0) / 2.0;
  return static_cast<std::uint16_t>(8192.0 * std::pow(10.0, step / 20.0));  // truncated, like the device's table
}

double meterToDbfs(std::uint32_t value) {
  if (value == 0) return -std::numeric_limits<double>::infinity();
  return 20.0 * std::log10(value / 4095.0);
}

int meterDestination(const Model& m, int meterIndex) {
  if (meterIndex < 0) return -1;
  for (const auto& r : m.meterMap) {
    if (r.count == 0) break;
    if (meterIndex < r.count) return r.start + meterIndex;
    meterIndex -= r.count;
  }
  return -1;
}

std::vector<std::uint32_t> levelsBySource(const Model& m, std::span<const int> routing,
                                          std::span<const std::uint32_t> meters) {
  std::vector<std::uint32_t> out(static_cast<std::size_t>(sourceCount(m)), 0);
  std::vector<bool> seen(out.size(), false);
  for (std::size_t i = 0; i < meters.size(); ++i) {
    const int dst = meterDestination(m, static_cast<int>(i));
    if (dst < 0 || static_cast<std::size_t>(dst) >= routing.size()) continue;
    const int src = routing[static_cast<std::size_t>(dst)];
    if (src <= 0 || static_cast<std::size_t>(src) >= out.size()) continue;  // unknown or Off
    if (seen[static_cast<std::size_t>(src)]) continue;
    seen[static_cast<std::size_t>(src)] = true;
    out[static_cast<std::size_t>(src)] = meters[i];
  }
  return out;
}

}  // namespace tormix::scarlett2
