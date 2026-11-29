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

}  // namespace tormix::scarlett2
