#include "jack_stream.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string_view>

#include "computer_block.hpp"
#include "tormix/audio/computer_sound.hpp"

namespace tormix::audio::rt {
namespace {

// PipeWire's largest block (clock.quantum-limit); a bigger one is played as silence.
constexpr unsigned kMaxFrames = 8192;

std::vector<std::string> physicalPorts(jack_client_t* client, const std::string& owner, unsigned long direction) {
  std::vector<std::string> out;
  if (owner.empty()) return out;
  if (const char** ports = jack_get_ports(client, jackClientPattern(owner).c_str(), JACK_DEFAULT_AUDIO_TYPE, direction | JackPortIsPhysical)) {
    for (int i = 0; ports[i]; ++i) out.emplace_back(ports[i]);
    jack_free(ports);
  }
  return out;
}

// The open streams, for connectComputer().
std::mutex streamsMutex;
std::vector<JackStream*> streams;

}  // namespace

std::expected<void, std::string> JackStream::open(const std::string& device, const JackCard& card, int outputs, int inputs,
                                                  unsigned frames, Process process, void* user) {
  close();
  device_ = device;
  computerOn_ = false;
  wantComputer_ = false;
  // Not "Tormix": that is Tormix's output (computer_sound.hpp), which other programs play into.
  client_ = openJackClient("Tormix audio", frames, card.rate);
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
  computerBuf_.assign(static_cast<std::size_t>(capacity_) * 2, 0.0f);
  for (const char* side : {"computer L", "computer R"})
    if (auto* p = jack_port_register(client_, side, JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0)) computer_.push_back(p);
  if (outs_.size() != static_cast<std::size_t>(std::max(outputs, 0)) || ins_.size() != static_cast<std::size_t>(std::max(inputs, 0)) ||
      computer_.size() != 2) {
    close();
    return std::unexpected(std::string("can't make Tormix's ports in PipeWire"));
  }
  jack_set_process_callback(client_, &JackStream::onProcess, this);
  jack_set_buffer_size_callback(client_, &JackStream::onBlock, this);
  jack_set_xrun_callback(client_, &JackStream::onXrun, this);
  jack_on_shutdown(client_, &JackStream::onShutdown, this);
  card_ = card;
  // New ports in the graph: the device's made again (another program had it), connected again,
  // and the computer's sound, again or for the first time (its monitor ports come a moment
  // after Tormix's output itself).
  relinker_.start(client_, [this] {
    linkDevice();
    std::scoped_lock lock(streamsMutex);
    if (wantComputer_ || computerOn_.load(std::memory_order_relaxed)) connectComputerHere();
  });
  if (jack_activate(client_) != 0) {
    close();
    return std::unexpected(std::string("PipeWire didn't start Tormix's stream"));
  }
  linkDevice();
  const bool computer = computer::device() == device;
  std::scoped_lock lock(streamsMutex);
  streams.push_back(this);
  if (computer) connectComputerHere();
  return {};
}

// Connected to the device's own ports, in order.
void JackStream::linkDevice() {
  const auto playback = physicalPorts(client_, card_.play, JackPortIsInput);
  const auto capture = physicalPorts(client_, card_.record, JackPortIsOutput);
  for (std::size_t c = 0; c < outs_.size() && c < playback.size(); ++c) jack_connect(client_, jack_port_name(outs_[c]), playback[c].c_str());
  for (std::size_t c = 0; c < ins_.size() && c < capture.size(); ++c) jack_connect(client_, capture[c].c_str(), jack_port_name(ins_[c]));
}

void JackStream::close() {
  relinker_.stop();
  {
    std::scoped_lock lock(streamsMutex);
    std::erase(streams, this);
  }
  if (client_) {
    jack_deactivate(client_);
    jack_client_close(client_);
  }
  client_ = nullptr;
  outs_.clear();
  ins_.clear();
  computer_.clear();
}

void JackStream::connectComputer(const std::string& device) {
  std::scoped_lock lock(streamsMutex);
  for (auto* s : streams)
    if (s->device_ == device) s->connectComputerHere();
}

// With streamsMutex held. What the other programs play into Tormix's output: its monitor ports.
// Not there yet, it is left wanted, and the relinker connects it when they come.
void JackStream::connectComputerHere() {
  if (!client_ || computer_.size() != 2) return;
  const auto pattern = jackClientPattern("Tormix") + "monitor_";
  std::vector<std::string> monitors;
  if (const char** ports = jack_get_ports(client_, pattern.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput)) {
    for (int i = 0; ports[i]; ++i) monitors.emplace_back(ports[i]);
    jack_free(ports);
  }
  wantComputer_ = monitors.size() < 2;
  if (wantComputer_) return;
  for (std::size_t c = 0; c < 2; ++c) jack_connect(client_, monitors[c].c_str(), jack_port_name(computer_[c]));
  computerOn_.store(true, std::memory_order_relaxed);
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
  // Never connected (no Tormix output for this device): not handed on. (Once it was, what comes
  // is silence after the output goes.)
  if (s.computerOn_.load(std::memory_order_relaxed)) {
    for (std::size_t c = 0; c < 2; ++c) {
      const auto* from = static_cast<const float*>(jack_port_get_buffer(s.computer_[c], n));
      for (jack_nframes_t f = 0; f < n; ++f) s.computerBuf_[f * 2 + c] = from[f];
    }
    detail::computerBlock = {s.computerBuf_.data(), n};
  }
  s.process_(ins ? s.inBuf_.data() : nullptr, s.outBuf_.data(), n, s.user_);
  detail::computerBlock = {};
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
