#include "tormix/audio/playing_meter.hpp"

#if defined(__linux__)
#include <jack/jack.h>

#include <atomic>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include "rt_devices.hpp"
#endif

namespace tormix::audio {

#if defined(__linux__)

namespace {
// The output's monitor ports: the play client's own outputs, not physical ones. A device
// whose playback and recording share a name (the Notepad: "… Analog Stereo" both) has its
// inputs under the same client too, as physical outputs.
std::vector<std::string> monitorsOf(jack_client_t* client, const std::string& play) {
  std::vector<std::string> monitors;
  if (const char** names = jack_get_ports(client, rt::jackClientPattern(play).c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput)) {
    for (int i = 0; names[i]; ++i) {
      const auto* port = jack_port_by_name(client, names[i]);
      if (port && !(jack_port_flags(port) & JackPortIsPhysical)) monitors.emplace_back(names[i]);
    }
    jack_free(names);
  }
  return monitors;
}
}  // namespace

struct PlayingMeter::Impl {
  jack_client_t* client = nullptr;
  std::string play;
  rt::Relinker relinker;

  void link() {
    const auto monitors = monitorsOf(client, play);
    for (std::size_t c = 0; c < monitors.size() && c < ports.size(); ++c) jack_connect(client, monitors[c].c_str(), jack_port_name(ports[c]));
  }
  std::vector<jack_port_t*> ports;
  std::vector<std::atomic<float>> peaks;
  std::atomic<bool> gone{false};

  static int process(jack_nframes_t n, void* data) {
    auto& self = *static_cast<Impl*>(data);
    for (std::size_t c = 0; c < self.ports.size(); ++c) {
      const auto* in = static_cast<const float*>(jack_port_get_buffer(self.ports[c], n));
      float peak = 0.0f;
      for (jack_nframes_t f = 0; f < n; ++f) peak = std::max(peak, std::fabs(in[f]));
      if (peak > self.peaks[c].load(std::memory_order_relaxed)) self.peaks[c].store(peak, std::memory_order_relaxed);
    }
    return 0;
  }
};

PlayingMeter::PlayingMeter() : impl_(std::make_unique<Impl>()) {}
PlayingMeter::~PlayingMeter() { close(); }

bool PlayingMeter::open(std::string_view device, unsigned frames) {
  close();
  const auto card = rt::jackCard(std::string(device));
  if (!card || card->play.empty()) return false;
  auto* client = rt::openJackClient("Tormix meter", frames, card->rate);
  if (!client) return false;
  const auto monitors = monitorsOf(client, card->play);
  if (monitors.empty()) {
    jack_client_close(client);
    return false;
  }
  impl_->client = client;
  impl_->play = card->play;
  impl_->peaks = std::vector<std::atomic<float>>(monitors.size());
  for (std::size_t c = 0; c < monitors.size(); ++c)
    if (auto* p = jack_port_register(client, std::format("in {}", c + 1).c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0))
      impl_->ports.push_back(p);
  impl_->gone = false;
  jack_set_process_callback(client, &Impl::process, impl_.get());
  jack_on_shutdown(client, [](void* data) { static_cast<Impl*>(data)->gone.store(true, std::memory_order_release); }, impl_.get());
  // The output's ports made again (another program had the device): connected again.
  auto* impl = impl_.get();
  impl_->relinker.start(client, [impl] { impl->link(); });
  if (impl_->ports.size() != monitors.size() || jack_activate(client) != 0) {
    close();
    return false;
  }
  impl_->link();
  return true;
}

void PlayingMeter::close() {
  impl_->relinker.stop();
  if (impl_->client) {
    jack_deactivate(impl_->client);
    jack_client_close(impl_->client);
  }
  impl_->client = nullptr;
  impl_->ports.clear();
  impl_->peaks.clear();
}

bool PlayingMeter::isOpen() const { return impl_->client && !impl_->gone.load(std::memory_order_acquire); }
int PlayingMeter::channels() const { return isOpen() ? static_cast<int>(impl_->ports.size()) : 0; }

float PlayingMeter::takePeak(int channel) {
  if (channel < 0 || static_cast<std::size_t>(channel) >= impl_->peaks.size()) return 0.0f;
  return impl_->peaks[static_cast<std::size_t>(channel)].exchange(0.0f, std::memory_order_relaxed);
}

#else

struct PlayingMeter::Impl {};
PlayingMeter::PlayingMeter() : impl_(std::make_unique<Impl>()) {}
PlayingMeter::~PlayingMeter() = default;
bool PlayingMeter::open(std::string_view, unsigned) { return false; }
void PlayingMeter::close() {}
bool PlayingMeter::isOpen() const { return false; }
int PlayingMeter::channels() const { return 0; }
float PlayingMeter::takePeak(int) { return 0.0f; }

#endif

}  // namespace tormix::audio
