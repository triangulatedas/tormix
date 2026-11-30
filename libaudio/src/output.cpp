#include "tormix/audio/output.hpp"

#include <RtAudio.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <format>

namespace tormix::audio {

std::string pairName(int first) { return std::format("{}/{}", first + 1, first + 2); }

std::vector<int> pairs(int outputs) {
  std::vector<int> out;
  for (int first = 0; first + 1 < outputs; first += 2) out.push_back(first);
  return out;
}

std::vector<DeviceInfo> outputDevices() {
  RtAudio rt;
  std::vector<DeviceInfo> out;
  for (const unsigned id : rt.getDeviceIds()) {
    const auto info = rt.getDeviceInfo(id);
    if (info.outputChannels == 0) continue;
    out.push_back({info.name, static_cast<int>(info.outputChannels), static_cast<int>(info.inputChannels),
                   info.currentSampleRate, info.sampleRates, info.isDefaultOutput});
  }
  return out;
}

struct Output::Impl {
  RtAudio rt;
  Render render;
  std::string device;
  unsigned rate = 0;
  unsigned frames = 0;
  int channels = 0;
  std::atomic<std::uint64_t> underruns{0};

  static int callback(void* out, void*, unsigned frames, double, RtAudioStreamStatus status, void* data) {
    auto* self = static_cast<Impl*>(data);
    if (status & RTAUDIO_OUTPUT_UNDERFLOW) self->underruns.fetch_add(1, std::memory_order_relaxed);
    auto* buf = static_cast<float*>(out);
    std::memset(buf, 0, sizeof(float) * frames * static_cast<unsigned>(self->channels));
    if (self->render) self->render(buf, self->channels, static_cast<int>(frames));
    return 0;
  }
};

Output::Output() : impl_(std::make_unique<Impl>()) {}
Output::~Output() { close(); }

std::expected<void, std::string> Output::open(const Settings& settings, Render render) {
  close();
  auto& rt = impl_->rt;
  // By its full name ("Fender: Quantum HD 8"), else by part of it ("Quantum").
  unsigned id = 0;
  RtAudio::DeviceInfo info;
  auto lower = [](std::string t) {
    for (auto& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
  };
  for (const bool exact : {true, false}) {
    for (const unsigned d : rt.getDeviceIds()) {
      auto i = rt.getDeviceInfo(d);
      if (i.outputChannels == 0) continue;
      const bool match = settings.device.empty() ? i.isDefaultOutput
                         : exact                 ? i.name == settings.device
                                                 : lower(i.name).contains(lower(settings.device));
      if (match) {
        id = d;
        info = std::move(i);
        break;
      }
    }
    if (id != 0) break;
  }
  if (id == 0) return std::unexpected(settings.device.empty() ? std::string("no audio output") : std::format("no audio device \"{}\"", settings.device));
  // Its rate now: opening at another rate would switch the interface (and whatever else plays on it).
  const unsigned rate = info.currentSampleRate ? info.currentSampleRate : info.preferredSampleRate;
  RtAudio::StreamParameters params;
  params.deviceId = id;
  params.nChannels = info.outputChannels;
  params.firstChannel = 0;
  RtAudio::StreamOptions options;
  options.flags = RTAUDIO_SCHEDULE_REALTIME;
  options.streamName = "Tormix";
  unsigned frames = settings.bufferFrames;
  impl_->render = std::move(render);
  impl_->channels = static_cast<int>(info.outputChannels);
  impl_->underruns = 0;
  if (rt.openStream(&params, nullptr, RTAUDIO_FLOAT32, rate, &frames, &Impl::callback, impl_.get(), &options) != RTAUDIO_NO_ERROR)
    return std::unexpected(std::format("can't open {}: {}", info.name, rt.getErrorText()));
  if (rt.startStream() != RTAUDIO_NO_ERROR) {
    const auto error = rt.getErrorText();
    rt.closeStream();
    return std::unexpected(std::format("can't start {}: {}", info.name, error));
  }
  impl_->device = info.name;
  impl_->rate = rt.getStreamSampleRate();
  impl_->frames = frames;
  return {};
}

void Output::close() {
  auto& rt = impl_->rt;
  if (rt.isStreamRunning()) rt.stopStream();
  if (rt.isStreamOpen()) rt.closeStream();
  impl_->render = nullptr;
}

bool Output::isOpen() const { return impl_->rt.isStreamOpen(); }
const std::string& Output::device() const { return impl_->device; }
unsigned Output::rate() const { return impl_->rate; }
unsigned Output::bufferFrames() const { return impl_->frames; }
int Output::channels() const { return impl_->channels; }
std::uint64_t Output::underruns() const { return impl_->underruns.load(std::memory_order_relaxed); }

double Output::latencyMs() const {
  if (!isOpen() || impl_->rate == 0) return 0.0;
  const long reported = impl_->rt.getStreamLatency();  // frames, as the device reports them
  return 1000.0 * static_cast<double>(std::max<long>(reported, impl_->frames)) / impl_->rate;
}

}  // namespace tormix::audio
