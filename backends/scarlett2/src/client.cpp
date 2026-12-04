#include "tormix/scarlett2/client.hpp"

#include <format>

namespace tormix::scarlett2 {

using namespace std::chrono_literals;

std::expected<void, std::string> Client::init() {
  // Step 0: a plain read on the init request.
  auto step0 = transport_.controlIn(kRequestInit, 24);
  if (!step0) return std::unexpected("init step 0: " + step0.error());

  // Drop notifications left over from before we opened the device.
  while (auto n = transport_.waitNotification(20ms)) seen_ |= *n & ~kNotifyAck;

  seq_ = 1;
  if (auto r = request(cmd::Init1, {}, 0); !r) return std::unexpected("init step 1: " + r.error());
  seq_ = 1;
  auto r2 = request(cmd::Init2, {}, 84);
  if (!r2) return std::unexpected("init step 2: " + r2.error());
  firmware_ = readLe32(*r2, 8);
  return {};
}

std::expected<std::vector<std::uint8_t>, std::string> Client::request(std::uint32_t command,
                                                                     std::span<const std::uint8_t> payload,
                                                                     std::size_t responseSize) {
  if (!writes_ && !isReadOnly(command))
    return std::unexpected(std::format("command {:#x} would change the device; writes are off", command));

  // An ACK still queued belongs to an earlier request that gave up waiting: it would pass for
  // this one's, and its response would be read as this one's. Taken off first (what else the
  // notification says is kept).
  while (auto n = transport_.waitNotification(0ms)) seen_ |= *n & ~kNotifyAck;

  const std::uint16_t seq = seq_++;
  const auto packet = encodeRequest(command, seq, payload);
  if (auto r = transport_.controlOut(kRequestCommand, packet); !r) return std::unexpected("send: " + r.error());

  // Wait for the ACK on the interrupt endpoint.
  const auto deadline = std::chrono::steady_clock::now() + 1000ms;
  bool acked = false;
  while (!acked) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left <= 0ms) break;
    auto n = transport_.waitNotification(left);
    if (!n) break;
    if (*n & kNotifyAck) acked = true;
    seen_ |= *n & ~kNotifyAck;
  }
  if (!acked) return std::unexpected(std::format("no answer to command {:#x} within 1 s", command));

  auto bytes = transport_.controlIn(kRequestResponse, static_cast<std::uint16_t>(kHeaderSize + responseSize));
  if (!bytes) return std::unexpected("receive: " + bytes.error());
  auto resp = decodePacket(*bytes);
  if (!resp) return std::unexpected(resp.error());
  if (auto ok = checkResponse(*resp, command, seq, responseSize); !ok) return std::unexpected(ok.error());
  resp->data.resize(responseSize);
  return std::move(resp->data);
}

std::expected<std::vector<std::uint8_t>, std::string> Client::getData(std::uint32_t offset, std::uint32_t size) {
  std::vector<std::uint8_t> req;
  appendLe32(req, offset);
  appendLe32(req, size);
  return request(cmd::GetData, req, size);
}

std::expected<bool, std::string> Client::getSync() {
  auto r = request(cmd::GetSync, {}, 4);
  if (!r) return std::unexpected(r.error());
  return readLe32(*r, 0) != 0;
}

std::expected<std::vector<int>, std::string> Client::getRouting() {
  const int count = destinationCount(model_);
  std::vector<std::uint8_t> req;
  appendLe16(req, 0);  // routing table 0: 44.1/48 kHz
  appendLe16(req, static_cast<std::uint16_t>(count));
  auto r = request(cmd::GetMux, req, static_cast<std::size_t>(count) * 4);
  if (!r) return std::unexpected(r.error());
  return decodeRouting(model_, *r);
}

std::expected<std::vector<std::uint16_t>, std::string> Client::getMix(int mix) {
  const int inputs = mixInputCount(model_);
  std::vector<std::uint8_t> req;
  appendLe16(req, static_cast<std::uint16_t>(mix));
  appendLe16(req, static_cast<std::uint16_t>(inputs));
  auto r = request(cmd::GetMix, req, static_cast<std::size_t>(inputs) * 2);
  if (!r) return std::unexpected(r.error());
  std::vector<std::uint16_t> gains;
  for (int i = 0; i < inputs; ++i) gains.push_back(readLe16(*r, static_cast<std::size_t>(i) * 2));
  return gains;
}

std::expected<std::vector<std::uint32_t>, std::string> Client::getMeters() {
  const int count = destinationCount(model_);
  std::vector<std::uint8_t> req;
  appendLe16(req, 0);  // pad
  appendLe16(req, static_cast<std::uint16_t>(count));
  appendLe32(req, 1);  // "get levels" magic
  auto r = request(cmd::GetMeter, req, static_cast<std::size_t>(count) * 4);
  if (!r) return std::unexpected(r.error());
  std::vector<std::uint32_t> levels;
  for (int i = 0; i < count; ++i) levels.push_back(readLe32(*r, static_cast<std::size_t>(i) * 4));
  return levels;
}

std::expected<void, std::string> Client::setRouting(std::span<const int> routing) {
  for (int t = 0; t < static_cast<int>(kMuxTables); ++t) {
    auto payload = encodeSetMux(model_, routing, t);
    if (!payload) return std::unexpected(payload.error());
    if (auto r = request(cmd::SetMux, *payload, 0); !r)
      return std::unexpected(std::format("routing table {}: {}", t, r.error()));
  }
  return {};
}

std::expected<void, std::string> Client::setStandalone(bool on) {
  if (auto r = request(cmd::SetData, encodeSetData(model_.config.standalone, 1, on ? 1 : 0), 0); !r)
    return std::unexpected("standalone: " + r.error());
  std::vector<std::uint8_t> act;
  appendLe32(act, activate::Save);
  if (auto r = request(cmd::DataCmd, act, 0); !r) return std::unexpected("standalone (apply): " + r.error());
  return {};
}

std::expected<void, std::string> Client::setMix(int mix, std::span<const std::uint16_t> gains) {
  if (mix < 0 || mix >= mixCount(model_)) return std::unexpected(std::format("no mix {}", mix));
  if (gains.size() != static_cast<std::size_t>(mixInputCount(model_)))
    return std::unexpected("mix gains have the wrong size");
  if (auto r = request(cmd::SetMix, encodeSetMix(mix, gains), 0); !r) return std::unexpected("mix: " + r.error());
  return {};
}

std::expected<void, std::string> Client::setConfig(std::uint32_t offset, std::uint32_t size, std::uint32_t value,
                                                   std::uint32_t activateValue) {
  if (auto r = request(cmd::SetData, encodeSetData(offset, size, value), 0); !r)
    return std::unexpected(std::format("setting {:#x}: {}", offset, r.error()));
  std::vector<std::uint8_t> act;
  appendLe32(act, activateValue);
  if (auto r = request(cmd::DataCmd, act, 0); !r)
    return std::unexpected(std::format("setting {:#x} (apply): {}", offset, r.error()));
  return {};
}

std::expected<void, std::string> Client::saveConfig() {
  std::vector<std::uint8_t> act;
  appendLe32(act, activate::Save);
  if (auto r = request(cmd::DataCmd, act, 0); !r) return std::unexpected("save: " + r.error());
  return {};
}

}  // namespace tormix::scarlett2
