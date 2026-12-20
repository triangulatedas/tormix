#include "tormix/audio/output.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/audio/devices.hpp"

#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#endif

#include "rt_devices.hpp"
#if defined(__linux__)
#include "jack_stream.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <mutex>
#include <cstdlib>
#include <format>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace tormix::audio {

namespace {

// Tiny numbers (denormals) are flushed to zero while a block renders: reverb and filter tails
// decaying into them can cost a plug-in many times its usual time. The thread's own setting
// is put back after.
class DenormalsOff {
 public:
  DenormalsOff() {
#if defined(__aarch64__)
    was_ = __builtin_arm_rsr64("fpcr");
    __builtin_arm_wsr64("fpcr", was_ | (1ull << 24));  // FZ
#elif defined(__x86_64__) || defined(_M_X64)
    was_ = _mm_getcsr();
    _mm_setcsr(static_cast<unsigned>(was_) | 0x8040);  // FTZ | DAZ
#endif
  }
  ~DenormalsOff() {
#if defined(__aarch64__)
    __builtin_arm_wsr64("fpcr", was_);
#elif defined(__x86_64__) || defined(_M_X64)
    _mm_setcsr(static_cast<unsigned>(was_));
#endif
  }
  DenormalsOff(const DenormalsOff&) = delete;
  DenormalsOff& operator=(const DenormalsOff&) = delete;

 private:
  [[maybe_unused]] std::uint64_t was_ = 0;
};

}  // namespace

std::vector<std::string> inputNames(std::string_view device) {
  auto d = findSystemDevice(device);
  if (!d || std::ranges::all_of(d->inputNames, &std::string::empty)) return {};
  return std::move(d->inputNames);
}

std::string pairName(int first) { return std::format("{}/{}", first + 1, first + 2); }

std::vector<int> pairs(int outputs) {
  std::vector<int> out;
  for (int first = 0; first + 1 < outputs; first += 2) out.push_back(first);
  return out;
}

std::vector<DeviceInfo> outputDevices() {
  std::vector<DeviceInfo> out;
  for (const auto& [api, info] : rt::devices()) {
    if (info.outputChannels == 0) continue;
    out.push_back({info.name, static_cast<int>(info.outputChannels), static_cast<int>(info.inputChannels),
                   info.currentSampleRate, info.sampleRates, info.isDefaultOutput});
  }
  return out;
}

namespace {

// An open stream, however it plays: what Output asks of it besides the blocks.
class Stream {
 public:
  virtual ~Stream() = default;
  // False once its device went away (unplugged, switched off): its owner closes it.
  [[nodiscard]] virtual bool running() const = 0;
  [[nodiscard]] virtual unsigned frames() const = 0;  // the block now
  [[nodiscard]] virtual std::uint64_t xruns() const { return 0; }  // late blocks the system counted
  // Key to sound, and input to output (`inputs`: the stream records too), in ms.
  [[nodiscard]] virtual double outputMs(unsigned rate) const = 0;
  [[nodiscard]] virtual double throughMs(unsigned rate, bool inputs) const = 0;
};

// Through RtAudio: Core Audio, ASIO, WASAPI, ALSA.
class RtStream final : public Stream {
 public:
  // `resets`: ASIO's driver resets before it opened.
  RtStream(std::unique_ptr<RtAudio> rt, bool asio, long resets, unsigned frames)
      : rt_(std::move(rt)), asio_(asio), resets_(resets), frames_(frames) {}
  ~RtStream() override {
    unwatch();
    std::unique_lock<std::mutex> asioLock;
    if (asio_) asioLock = rt::asioLock();
    // Aborted, not stopped: stopStream waits (with no time limit) for the callback to play out
    // what it holds, and a device that went away never calls back again, so it would hang the
    // app. Closing has nothing left to play anyway.
    if (rt_->isStreamRunning()) rt_->abortStream();
    if (rt_->isStreamOpen()) rt_->closeStream();
    if (asio_) rt::asioClosed();
  }
  RtStream(const RtStream&) = delete;
  RtStream& operator=(const RtStream&) = delete;

  RtAudio& rt() { return *rt_; }
  void setLatency(const Latency& l) { latency_ = l; }

  // Through ASIO: gone when the driver asked to be reset since it opened (switched off, rate
  // changed). Through WASAPI: RtAudio's thread stops on the device's error, so a stream that is
  // open but no longer running is gone too (Tormix never stops one it keeps).
  [[nodiscard]] bool running() const override {
    return rt_->isStreamOpen() && rt_->isStreamRunning() && !lost_.load(std::memory_order_acquire) &&
           !(asio_ && rt::asioResets() != resets_);
  }
  [[nodiscard]] unsigned frames() const override { return frames_; }
  [[nodiscard]] double outputMs(unsigned rate) const override {
    return latency_.outputMs > 0 ? latency_.outputMs : roughMs(rate);
  }
  [[nodiscard]] double throughMs(unsigned rate, bool) const override {
    return latency_.throughMs() > 0 ? latency_.throughMs() : roughMs(rate);
  }

  // Core Audio tells when the device goes; elsewhere running() finds out.
  void watch([[maybe_unused]] std::uint32_t id) {
#ifdef __APPLE__
    unwatch();
    if (id == 0) return;
    AudioObjectPropertyAddress a{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectAddPropertyListener(id, &a, &RtStream::alive, this) == noErr) watched_ = id;
#endif
  }

 private:
  // Without the driver's figures: the buffer, or what RtAudio reports if more.
  [[nodiscard]] double roughMs(unsigned rate) const {
    const long reported = rt_->getStreamLatency();  // frames, both sides' device latency
    return 1000.0 * static_cast<double>(std::max<long>(reported, frames_)) / rate;
  }
  void unwatch() {
#ifdef __APPLE__
    if (watched_ == 0) return;
    AudioObjectPropertyAddress a{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectRemovePropertyListener(watched_, &a, &RtStream::alive, this);
    watched_ = 0;
#endif
  }
#ifdef __APPLE__
  static OSStatus alive(AudioObjectID id, UInt32 n, const AudioObjectPropertyAddress*, void* data) {
    UInt32 v = 1, size = sizeof(v);
    AudioObjectPropertyAddress a{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (n > 0 && (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &v) != noErr || v == 0))
      static_cast<RtStream*>(data)->lost_.store(true, std::memory_order_release);
    return noErr;
  }
  std::uint32_t watched_ = 0;  // the device listened to
#endif

  std::unique_ptr<RtAudio> rt_;  // for the API of the device it opened
  bool asio_ = false;            // counted in rt::asioOpened()
  long resets_ = 0;              // ASIO's driver resets when it opened: a new one means gone
  unsigned frames_ = 0;
  Latency latency_;  // as the driver tells it, at open
  // Set by Core Audio's thread when the device went away (RtAudio is patched not to close it).
  std::atomic<bool> lost_{false};
};

#if defined(__linux__)
// Through PipeWire: Tormix's own JACK stream (jack_stream.hpp), any block size; the latency is
// the block now plus what PipeWire adds on each side.
class PipeWireStream final : public Stream {
 public:
  PipeWireStream(std::unique_ptr<rt::JackStream> jack, unsigned extraPlay, unsigned extraRecord)
      : jack_(std::move(jack)), extraPlay_(extraPlay), extraRecord_(extraRecord) {}
  ~PipeWireStream() override { jack_->close(); }
  PipeWireStream(const PipeWireStream&) = delete;
  PipeWireStream& operator=(const PipeWireStream&) = delete;

  [[nodiscard]] bool running() const override { return jack_->running(); }
  [[nodiscard]] unsigned frames() const override { return jack_->frames(); }
  [[nodiscard]] std::uint64_t xruns() const override { return jack_->xruns(); }
  [[nodiscard]] double outputMs(unsigned rate) const override { return 1000.0 * (frames() + extraPlay_) / rate; }
  [[nodiscard]] double throughMs(unsigned rate, bool inputs) const override {
    return outputMs(rate) + (inputs ? 1000.0 * (frames() + extraRecord_) / rate : 0.0);
  }

 private:
  std::unique_ptr<rt::JackStream> jack_;
  unsigned extraPlay_ = 0, extraRecord_ = 0;  // frames
};
#endif

}  // namespace

struct Output::Impl {
  std::unique_ptr<Stream> stream;
  Render render;
  std::string device;
  unsigned rate = 0;
  int channels = 0, inChannels = 0;
  std::atomic<std::uint64_t> underruns{0};
  std::atomic<unsigned> blockRate{0};  // the rate, for the audio thread
  std::atomic<float> load{0.0f}, peakLoad{0.0f};
  std::array<std::atomic<float>, kMaxPeakChannels> peaks{};  // per output channel, since taken

  // Ready for a stream of `outputs` and `inputs` channels at `rate`, before it starts.
  void begin(Render r, int outputs, int inputs, unsigned at) {
    render = std::move(r);
    channels = outputs;
    inChannels = inputs;
    underruns = 0;
    load = 0.0f;
    peakLoad = 0.0f;
    blockRate = at;
  }

  static int callback(void* out, void* in, unsigned frames, double, RtAudioStreamStatus status, void* data) {
    block(static_cast<Impl*>(data), static_cast<const float*>(in), static_cast<float*>(out), frames, (status & RTAUDIO_OUTPUT_UNDERFLOW) != 0);
    return 0;
  }
  static void pipeWireProcess(const float* in, float* out, unsigned frames, void* data) {
    block(static_cast<Impl*>(data), in, out, frames, false);
  }

  // One block: `out` (interleaved, `channels`) from `in` (interleaved, `inChannels`, or nullptr).
  static void block(Impl* self, const float* in, float* buf, unsigned frames, bool underflow) {
    const DenormalsOff denormals;
    const auto start = std::chrono::steady_clock::now();
    if (underflow) self->underruns.fetch_add(1, std::memory_order_relaxed);
    if (buf) std::memset(buf, 0, sizeof(float) * frames * static_cast<unsigned>(self->channels));
    if (self->render) self->render(in, in ? self->inChannels : 0, buf, self->channels, static_cast<int>(frames));
    if (buf) {
      const int n = std::min(self->channels, kMaxPeakChannels);
      for (int ch = 0; ch < n; ++ch) {
        float p = 0.0f;
        for (unsigned f = 0; f < frames; ++f) p = std::max(p, std::abs(buf[f * static_cast<unsigned>(self->channels) + static_cast<unsigned>(ch)]));
        auto& slot = self->peaks[static_cast<std::size_t>(ch)];
        if (p > slot.load(std::memory_order_relaxed)) slot.store(p, std::memory_order_relaxed);
      }
    }
    // The block's share of its own time; late when over all of it (and the device didn't say so).
    const unsigned rate = self->blockRate.load(std::memory_order_relaxed);
    if (rate > 0 && frames > 0) {
      const double spent = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      const double lasts = static_cast<double>(frames) / rate;
      const auto l = static_cast<float>(spent / lasts);
      if (l > 1.0f && !underflow) self->underruns.fetch_add(1, std::memory_order_relaxed);
      const float a = std::min(1.0f, static_cast<float>(lasts));  // follows over about a second
      self->load.store(self->load.load(std::memory_order_relaxed) * (1.0f - a) + l * a, std::memory_order_relaxed);
      if (l > self->peakLoad.load(std::memory_order_relaxed)) self->peakLoad.store(l, std::memory_order_relaxed);
    }
  }
};

Output::Output() : impl_(std::make_unique<Impl>()) {}
Output::~Output() { close(); }

std::expected<void, std::string> Output::open(const Settings& settings, Render render) {
  close();
  // By its full name ("Fender: Quantum HD 8"), else by part of it ("Quantum"); on Windows
  // ASIO's devices before WASAPI's (rt_devices.hpp), and the next match when one won't open
  // (an ASIO driver another program holds).
  struct Candidate {
    RtAudio::Api api;
    std::string name;
  };
  std::vector<Candidate> candidates;
  const auto all = rt::devices();
  for (const bool exact : {true, false}) {
    for (const auto& [api, i] : all) {
      // A device with inputs only (a USB microphone) opens only for its inputs.
      if (i.outputChannels == 0 && !(settings.inputs && !settings.device.empty() && i.inputChannels > 0)) continue;
      if (api == RtAudio::WINDOWS_ASIO && !rt::asioHere()) continue;
      const bool match = settings.device.empty() ? i.isDefaultOutput
                         : exact                 ? i.name == settings.device
                                                 : matchDevice(i.name, settings.device);
      const bool listed = std::ranges::any_of(candidates, [&](const Candidate& c) { return c.api == api && c.name == i.name; });
      if (match && !listed) candidates.push_back({api, i.name});
    }
  }
  if (candidates.empty())
    return std::unexpected(settings.device.empty() ? std::string("no audio output") : std::format("no audio device \"{}\"", settings.device));
  std::string firstError;
  for (const auto& c : candidates) {
    auto opened = openOne(c.api, c.name, settings, render);
    if (opened) return {};
    if (firstError.empty()) firstError = std::move(opened.error());
  }
  return std::unexpected(firstError);
}

std::expected<void, std::string> Output::openOne(int apiNumber, const std::string& name, const Settings& settings, const Render& render) {
  const auto api = static_cast<RtAudio::Api>(apiNumber);
#if defined(__linux__)
  if (api == RtAudio::UNIX_JACK) {
    const auto card = rt::jackCard(name);
    if (!card) return std::unexpected(std::format("no audio device \"{}\"", name));
    const bool withInputs = settings.inputs && card->inputs > 0;
    if (card->outputs == 0 && !withInputs) return std::unexpected(std::format("{} has no outputs", name));
    impl_->begin(render, static_cast<int>(card->outputs), withInputs ? static_cast<int>(card->inputs) : 0, card->rate);
    auto jack = std::make_unique<rt::JackStream>();
    if (auto r = jack->open(name, *card, impl_->channels, impl_->inChannels, settings.bufferFrames, &Impl::pipeWireProcess, impl_.get()); !r)
      return std::unexpected(std::format("can't open {}: {}", name, r.error()));
    impl_->device = name;
    impl_->rate = jack->rate();
    impl_->blockRate = impl_->rate;
    const auto extra = rt::jackExtra(name);
    impl_->stream = std::make_unique<PipeWireStream>(std::move(jack), extra ? extra->play : 0, extra ? extra->record : 0);
    return {};
  }
#endif
  const bool asio = api == RtAudio::WINDOWS_ASIO;
  std::unique_lock<std::mutex> asioLock;
  if (asio) asioLock = rt::asioLock();
  auto rtAudio = rt::make(api);
  auto& rt = *rtAudio;
  // ID numbers are the RtAudio object's own: found again by name.
  unsigned id = 0;
  RtAudio::DeviceInfo info;
  for (auto& [d, i] : rt::namedDevices(rt)) {  // twins by their numbered names
    if (i.name == name) {
      id = d;
      info = std::move(i);
      break;
    }
  }
  if (id == 0) return std::unexpected(std::format("no audio device \"{}\"", name));
  // Its rate now: opening at another rate would switch the interface (and whatever else plays on it).
  const unsigned rate = info.currentSampleRate ? info.currentSampleRate : info.preferredSampleRate;
  RtAudio::StreamParameters params;
  params.deviceId = id;
  params.nChannels = info.outputChannels;
  params.firstChannel = 0;
  RtAudio::StreamOptions options;
  options.flags = RTAUDIO_SCHEDULE_REALTIME;
  options.streamName = "Tormix";
  // Its inputs too, for the recorder (the same device, so one clock).
  RtAudio::StreamParameters inParams;
  inParams.deviceId = id;
  inParams.nChannels = info.inputChannels;
  inParams.firstChannel = 0;
  // Through ASIO the driver's own buffer wins when this one isn't among its sizes.
  unsigned frames = settings.bufferFrames;
  const bool withInputs = settings.inputs && info.inputChannels > 0;
  if (info.outputChannels == 0 && !withInputs) return std::unexpected(std::format("{} has no outputs", info.name));
  impl_->begin(render, static_cast<int>(info.outputChannels), withInputs ? static_cast<int>(info.inputChannels) : 0, rate);
  const long resets = rt::asioResets();
  if (rt.openStream(info.outputChannels > 0 ? &params : nullptr, withInputs ? &inParams : nullptr, RTAUDIO_FLOAT32, rate, &frames, &Impl::callback, impl_.get(), &options) != RTAUDIO_NO_ERROR)
    return std::unexpected(std::format("can't open {}: {}", info.name, rt.getErrorText()));
  if (rt.startStream() != RTAUDIO_NO_ERROR) {
    const auto error = rt.getErrorText();
    rt.closeStream();
    return std::unexpected(std::format("can't start {}: {}", info.name, error));
  }
  if (asio) rt::asioOpened(info);
  impl_->device = info.name;
  impl_->rate = rt.getStreamSampleRate();
  auto stream = std::make_unique<RtStream>(std::move(rtAudio), asio, resets, frames);
  auto latency = latencyOf(info.name, frames);
  if (latency.outputMs <= 0 && impl_->rate > 0) {
    // The system can't be asked (Windows): the stream's own figures, which an ASIO driver
    // gives (its buffer included); at least a block each way.
    const double msPerFrame = 1000.0 / impl_->rate;
    latency.outputMs = static_cast<double>(std::max<long>(rt.getStreamLatency(0), frames)) * msPerFrame;
    if (withInputs) latency.inputMs = static_cast<double>(std::max<long>(rt.getStreamLatency(1), frames)) * msPerFrame;
  }
  stream->setLatency(latency);
  stream->watch(coreAudioId(info.name));
  asioLock = {};  // let go first: closing a stream takes it too
  impl_->stream = std::move(stream);
  return {};
}

void Output::close() {
  impl_->stream.reset();  // stopped and closed by its destructor
  impl_->render = nullptr;
}

// A stream whose device went away counts as closed: its owner closes it (and opens again).
bool Output::isOpen() const { return impl_->stream && impl_->stream->running(); }
const std::string& Output::device() const { return impl_->device; }
unsigned Output::rate() const { return impl_->rate; }
unsigned Output::bufferFrames() const { return impl_->stream ? impl_->stream->frames() : 0; }
int Output::channels() const { return impl_->channels; }
int Output::inputChannels() const { return isOpen() ? impl_->inChannels : 0; }

std::vector<int> inputsFor(const std::vector<std::string>& names, std::string_view label) {
  auto lower = [](std::string_view t) {  // and without '/'
    std::string s = platform::lower(t);
    std::erase(s, '/');
    return s;
  };
  // An input by the very name the system gives it ("Mic", "Line In L"): that one.
  for (std::size_t k = 0; k < names.size(); ++k)
    if (!names[k].empty() && lower(names[k]) == lower(label)) return {static_cast<int>(k)};
  // The label's kind and numbers: "In 5/6" -> in, {5, 6}; "S/PDIF L" -> spdif, {1}.
  std::string kind;
  std::vector<int> numbers;
  {
    const std::string l = lower(label);
    std::size_t i = 0;
    while (i < l.size() && !std::isdigit(static_cast<unsigned char>(l[i]))) ++i;
    kind = l.substr(0, i);
    while (!kind.empty() && kind.back() == ' ') kind.pop_back();
    if (kind.starts_with("spdif") && i < l.size()) {
      kind = "spdif";  // "S/PDIF 1": its numbers, read below
    }
    if (kind == "spdif" && i < l.size()) {
      std::string_view rest = label.substr(std::min(label.size(), i));
      int n = 0;
      bool inNumber = false;
      for (const char c : rest) {
        if (std::isdigit(static_cast<unsigned char>(c))) n = n * 10 + (c - '0'), inNumber = true;
        else if (inNumber) numbers.push_back(n), n = 0, inNumber = false;
      }
      if (inNumber) numbers.push_back(n);
    } else if (kind.starts_with("spdif")) {
      numbers = l.ends_with(" r") || l.ends_with("right") ? std::vector{2} : l.ends_with(" l") || l.ends_with("left") ? std::vector{1} : std::vector{1, 2};
      kind = "spdif";
    } else {
      // In "in 56" (from "In 5/6") the numbers were split by the slash: read them from the label.
      std::string_view rest = label.substr(std::min(label.size(), i));
      int n = 0;
      bool inNumber = false;
      for (const char c : rest) {
        if (std::isdigit(static_cast<unsigned char>(c))) n = n * 10 + (c - '0'), inNumber = true;
        else if (inNumber) numbers.push_back(n), n = 0, inNumber = false;
      }
      if (inNumber) numbers.push_back(n);
    }
  }
  std::vector<int> out;
  for (const int n : numbers) {
    int found = -1;
    for (std::size_t k = 0; k < names.size() && found < 0; ++k) {
      const std::string name = lower(names[k]);
      // The input's own number: the last one in its name ("mic line 3"); left/right count as 1/2.
      int last = -1;
      {
        int v = 0;
        bool in = false;
        for (const char c : name) {
          if (std::isdigit(static_cast<unsigned char>(c))) v = v * 10 + (c - '0'), in = true;
          else if (in) last = v, v = 0, in = false;
        }
        if (in) last = v;
      }
      const bool left = name.ends_with("left") || name.ends_with(" l"), right = name.ends_with("right") || name.ends_with(" r");
      if (kind == "spdif") {
        if (name.contains("spdif") && ((n == 1 && left) || (n == 2 && right) || (!left && !right && last == n))) found = static_cast<int>(k);
      } else if (kind == "adat") {
        if (name.contains("adat") && last == n) found = static_cast<int>(k);
      } else if (kind == "in" || kind == "input" || kind == "analog") {
        const bool other = name.contains("adat") || name.contains("spdif") || name.contains("loopback");
        if (!other && last == n) found = static_cast<int>(k);
      } else if (name.starts_with(kind) && last == n) {
        found = static_cast<int>(k);
        // A stereo input named once with left and right ("Loopback 1 Left/Right"): both.
        if ((left || name.ends_with(" l")) && k + 1 < names.size() && numbers.size() == 1) {
          const std::string next = lower(names[k + 1]);
          if (next.starts_with(kind) && (next.ends_with("right") || next.ends_with(" r"))) out.push_back(found), found = static_cast<int>(k + 1);
        }
      }
    }
    if (found < 0 && names.empty() && (kind == "in" || kind == "input")) found = n - 1;  // unnamed: in order
    if (found < 0) return {};
    out.push_back(found);
  }
  return out;
}
std::uint64_t Output::underruns() const {
  return impl_->underruns.load(std::memory_order_relaxed) + (impl_->stream ? impl_->stream->xruns() : 0);
}
float Output::load() const { return impl_->load.load(std::memory_order_relaxed); }
float Output::takePeakLoad() { return impl_->peakLoad.exchange(0.0f, std::memory_order_relaxed); }
std::vector<float> Output::takeChannelPeaks() const {
  const int n = std::min(isOpen() ? impl_->channels : 0, kMaxPeakChannels);
  std::vector<float> out(static_cast<std::size_t>(std::max(0, n)));
  for (std::size_t ch = 0; ch < out.size(); ++ch) out[ch] = impl_->peaks[ch].exchange(0.0f, std::memory_order_relaxed);
  return out;
}

double Output::latencyMs() const { return isOpen() && impl_->rate > 0 ? impl_->stream->outputMs(impl_->rate) : 0.0; }

double Output::throughMs() const {
  return isOpen() && impl_->rate > 0 ? impl_->stream->throughMs(impl_->rate, impl_->inChannels > 0) : 0.0;
}

}  // namespace tormix::audio
