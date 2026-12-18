#include "jack_stream.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string_view>

namespace tormix::audio::rt {
namespace {

// PipeWire's largest block (clock.quantum-limit); a bigger one is played as silence.
constexpr unsigned kMaxFrames = 8192;

// A pattern for exactly one client's ports.
std::string clientPattern(const std::string& client) {
  std::string out = "^";
  for (const char c : client) {
    if (std::string_view("()[]{}*+?$^.|\\").contains(c)) out += '\\';
    out += c;
  }
  return out + ':';
}

std::vector<std::string> physicalPorts(jack_client_t* client, const std::string& owner, unsigned long direction) {
  std::vector<std::string> out;
  if (owner.empty()) return out;
  if (const char** ports = jack_get_ports(client, clientPattern(owner).c_str(), JACK_DEFAULT_AUDIO_TYPE, direction | JackPortIsPhysical)) {
    for (int i = 0; ports[i]; ++i) out.emplace_back(ports[i]);
    jack_free(ports);
  }
  return out;
}

}  // namespace

std::expected<void, std::string> JackStream::open(const JackCard& card, int outputs, int inputs, unsigned frames, Process process,
                                                  void* user) {
  close();
  {
    // PipeWire's JACK side takes the block a client wants from this when it connects (frames
    // at the graph's rate).
    static std::mutex envLock;
    std::scoped_lock held(envLock);
    if (frames > 0 && card.rate > 0) setenv("PIPEWIRE_LATENCY", std::format("{}/{}", frames, card.rate).c_str(), 1);
    client_ = jack_client_open("Tormix", JackNoStartServer, nullptr);
  }
  if (!client_) return std::unexpected(std::string("can't reach PipeWire's JACK side"));
  rate_ = jack_get_sample_rate(client_);
  capacity_ = kMaxFrames;
  outBuf_.assign(static_cast<std::size_t>(capacity_) * static_cast<std::size_t>(std::max(outputs, 0)), 0.0f);
  inBuf_.assign(static_cast<std::size_t>(capacity_) * static_cast<std::size_t>(std::max(inputs, 0)), 0.0f);
  process_ = process;
  user_ = user;
  frames_ = jack_get_buffer_size(client_);
  xruns_ = 0;
  gone_ = false;
  for (int c = 0; c < outputs; ++c)
    if (auto* p = jack_port_register(client_, std::format("out {}", c + 1).c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0)) outs_.push_back(p);
  for (int c = 0; c < inputs; ++c)
    if (auto* p = jack_port_register(client_, std::format("in {}", c + 1).c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0)) ins_.push_back(p);
  if (outs_.size() != static_cast<std::size_t>(std::max(outputs, 0)) || ins_.size() != static_cast<std::size_t>(std::max(inputs, 0))) {
    close();
    return std::unexpected(std::string("can't make Tormix's ports in PipeWire"));
  }
  jack_set_process_callback(client_, &JackStream::onProcess, this);
  jack_set_buffer_size_callback(client_, &JackStream::onBlock, this);
  jack_set_xrun_callback(client_, &JackStream::onXrun, this);
  jack_on_shutdown(client_, &JackStream::onShutdown, this);
  if (jack_activate(client_) != 0) {
    close();
    return std::unexpected(std::string("PipeWire didn't start Tormix's stream"));
  }
  // Connected to the device's own ports, in order.
  const auto playback = physicalPorts(client_, card.play, JackPortIsInput);
  const auto capture = physicalPorts(client_, card.record, JackPortIsOutput);
  for (std::size_t c = 0; c < outs_.size() && c < playback.size(); ++c) jack_connect(client_, jack_port_name(outs_[c]), playback[c].c_str());
  for (std::size_t c = 0; c < ins_.size() && c < capture.size(); ++c) jack_connect(client_, capture[c].c_str(), jack_port_name(ins_[c]));
  return {};
}

void JackStream::close() {
  if (client_) {
    jack_deactivate(client_);
    jack_client_close(client_);
  }
  client_ = nullptr;
  outs_.clear();
  ins_.clear();
}

int JackStream::onProcess(jack_nframes_t n, void* data) {
  auto& s = *static_cast<JackStream*>(data);
  const auto outs = s.outs_.size(), ins = s.ins_.size();
  s.frames_.store(n, std::memory_order_relaxed);
  if (n > s.capacity_) {
    for (auto* p : s.outs_) std::memset(jack_port_get_buffer(p, n), 0, sizeof(float) * n);
    return 0;
  }
  for (std::size_t c = 0; c < ins; ++c) {
    const auto* from = static_cast<const float*>(jack_port_get_buffer(s.ins_[c], n));
    for (jack_nframes_t f = 0; f < n; ++f) s.inBuf_[f * ins + c] = from[f];
  }
  std::memset(s.outBuf_.data(), 0, sizeof(float) * n * outs);
  s.process_(ins ? s.inBuf_.data() : nullptr, s.outBuf_.data(), n, s.user_);
  for (std::size_t c = 0; c < outs; ++c) {
    auto* to = static_cast<float*>(jack_port_get_buffer(s.outs_[c], n));
    for (jack_nframes_t f = 0; f < n; ++f) to[f] = s.outBuf_[f * outs + c];
  }
  return 0;
}

int JackStream::onBlock(jack_nframes_t n, void* data) {
  static_cast<JackStream*>(data)->frames_.store(n, std::memory_order_relaxed);
  return 0;
}

int JackStream::onXrun(void* data) {
  static_cast<JackStream*>(data)->xruns_.fetch_add(1, std::memory_order_relaxed);
  return 0;
}

void JackStream::onShutdown(void* data) { static_cast<JackStream*>(data)->gone_.store(true, std::memory_order_release); }

}  // namespace tormix::audio::rt
