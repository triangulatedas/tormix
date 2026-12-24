#include <format>
#include <utility>

#include "tormix/platform/bytes.hpp"
#include "tormix/quantum/usb.hpp"

namespace tormix::quantum::usb {

namespace {
constexpr auto kTimeout = std::chrono::milliseconds(1000);
// Answers to other messages (a late one after a timeout) are skipped; this many at most.
constexpr int kMaxSkipped = 8;
// The device answers sequence numbers 1 to 255 only; Universal Control goes from 255 back to 1.
constexpr std::uint32_t kLastSeq = 255;
}  // namespace

std::expected<void, std::string> Client::open() {
  auto v = link_.vendorIn(0, 0, 2);
  if (!v) return std::unexpected(std::format("version request: {}", v.error()));
  if (v->size() >= 2) version_ = bytes::readLe16(*v, 0);
  // The same answer for wValue 0 and 1 on the HD 8 (2048): taken as the limit for both ways.
  for (std::uint16_t way = 0; way < 2; ++way) {
    auto s = link_.vendorIn(1, way, 4);
    if (!s) return std::unexpected(std::format("size request: {}", s.error()));
    if (s->size() >= 4) {
      const auto n = bytes::readLe32(*s, 0);
      if (n > 0 && (way == 0 || n < maxMessage_)) maxMessage_ = n;
    }
  }
  return {};
}

std::expected<Message, std::string> Client::exchange(Message m) {
  if (m.op != kGet && !writes_)
    return std::unexpected(std::format("refused: {} {} would change the device, and writes are off",
                                       fourccText(m.op), fourccText(m.kind)));
  seq_ = seq_ % kLastSeq + 1;
  m.seq = seq_;
  m.fromDevice = false;
  const auto out = encode(m);
  if (out.size() > maxMessage_)
    return std::unexpected(std::format("message of {} bytes, the device takes {}", out.size(), maxMessage_));
  if (auto r = link_.send(out); !r) return std::unexpected(r.error());
  for (int skipped = 0; skipped <= kMaxSkipped; ++skipped) {
    auto in = link_.receive(maxMessage_, kTimeout);
    if (!in) return std::unexpected(in.error());
    auto answer = decode(*in);
    if (!answer) return std::unexpected(std::format("answer: {}", answer.error()));
    if (answer->fromDevice && answer->seq == m.seq) return answer;
  }
  return std::unexpected(std::format("no answer to message {}", m.seq));
}

std::expected<void, std::string> Client::write(Message m) {
  const bool was = std::exchange(writes_, true);
  auto answer = exchange(std::move(m));
  writes_ = was;
  if (!answer) return std::unexpected(answer.error());
  if (!isAck(*answer)) return std::unexpected(std::string("no ack"));
  return {};
}

std::expected<std::vector<std::uint8_t>, std::string> Client::readStatusRaw(std::size_t size) {
  auto answer = exchange(makeStatusRequest(0, size));
  if (!answer) return std::unexpected(answer.error());
  if (answer->op != kReply || answer->kind != kStatus)
    return std::unexpected(std::format("status: answered {} {}", fourccText(answer->op), fourccText(answer->kind)));
  return std::move(answer->body);
}

std::expected<Status, std::string> Client::readStatus(const StatusLayout& layout) {
  auto body = readStatusRaw(layout.size);
  if (!body) return std::unexpected(body.error());
  return parseStatus(*body, layout);
}

}  // namespace tormix::quantum::usb
