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

struct Output::Impl {
  std::unique_ptr<RtAudio> rt;  // for the API of the device it opened
  bool asio = false;            // through ASIO (Windows): counted in rt::asioOpened()
  long resets = 0;              // ASIO's driver resets when it opened: a new one means gone
  Render render;
  std::string device;
  unsigned rate = 0;
  unsigned frames = 0;
  int channels = 0, inChannels = 0;
  std::atomic<std::uint64_t> underruns{0};
  std::atomic<unsigned> blockRate{0};  // the rate, for the audio thread
  std::atomic<float> load{0.0f}, peakLoad{0.0f};
  std::array<std::atomic<float>, kMaxPeakChannels> peaks{};  // per output channel, since taken
  Latency latency;  // as the driver tells it, at open
  // The device went away (unplugged, switched off): set by Core Audio's thread; the owner
  // sees the stream as closed and closes it on its own thread (RtAudio is patched not to).
  std::atomic<bool> lost{false};
  std::uint32_t watched = 0;  // the device listened to
#if defined(__linux__)
  std::unique_ptr<rt::JackStream> jack;  // through PipeWire, instead of `rt`
  unsigned extraPlay = 0, extraRecord = 0;  // what PipeWire adds beyond a block, each side (frames)
  static void jackProcess(const float* in, float* out, unsigned frames, void* data) {
    block(static_cast<Impl*>(data), in, out, frames, false);
  }
#endif

#ifdef __APPLE__
  static OSStatus alive(AudioObjectID id, UInt32 n, const AudioObjectPropertyAddress*, void* data) {
    UInt32 v = 1, size = sizeof(v);
    AudioObjectPropertyAddress a{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (n > 0 && (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &v) != noErr || v == 0))
      static_cast<Impl*>(data)->lost.store(true, std::memory_order_release);
    return noErr;
  }
  void watch(std::uint32_t id) {
    unwatch();
    if (id == 0) return;
    AudioObjectPropertyAddress a{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectAddPropertyListener(id, &a, &Impl::alive, this) == noErr) watched = id;
  }
  void unwatch() {
    if (watched == 0) return;
    AudioObjectPropertyAddress a{kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectRemovePropertyListener(watched, &a, &Impl::alive, this);
    watched = 0;
  }
#else
  void watch(std::uint32_t) {}
  void unwatch() {}
#endif

  static int callback(void* out, void* in, unsigned frames, double, RtAudioStreamStatus status, void* data) {
    block(static_cast<Impl*>(data), static_cast<const float*>(in), static_cast<float*>(out), frames, (status & RTAUDIO_OUTPUT_UNDERFLOW) != 0);
    return 0;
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
    // Through PipeWire: Tormix's own JACK stream (jack_stream.hpp), any block size.
    const auto card = rt::jackCard(name);
    if (!card) return std::unexpected(std::format("no audio device \"{}\"", name));
    const bool withInputs = settings.inputs && card->inputs > 0;
    if (card->outputs == 0 && !withInputs) return std::unexpected(std::format("{} has no outputs", name));
    impl_->render = render;
    impl_->channels = static_cast<int>(card->outputs);
    impl_->inChannels = withInputs ? static_cast<int>(card->inputs) : 0;
    impl_->underruns = 0;
    impl_->load = 0.0f;
    impl_->peakLoad = 0.0f;
    impl_->blockRate = card->rate;
    auto stream = std::make_unique<rt::JackStream>();
    if (auto r = stream->open(name, *card, impl_->channels, impl_->inChannels, settings.bufferFrames, &Impl::jackProcess, impl_.get()); !r)
      return std::unexpected(std::format("can't open {}: {}", name, r.error()));
    impl_->jack = std::move(stream);
    impl_->device = name;
    impl_->rate = impl_->jack->rate();
    impl_->blockRate = impl_->rate;
    impl_->frames = impl_->jack->frames();
    const auto extra = rt::jackExtra(name);
    impl_->extraPlay = extra ? extra->play : 0;
    impl_->extraRecord = extra ? extra->record : 0;
    impl_->lost = false;
    return {};
  }
#endif
  const bool asio = api == RtAudio::WINDOWS_ASIO;
  std::unique_lock<std::mutex> asioLock;
  if (asio) asioLock = rt::asioLock();
  impl_->rt = rt::make(api);
  auto& rt = *impl_->rt;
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
  impl_->render = render;
  impl_->channels = static_cast<int>(info.outputChannels);
  const bool withInputs = settings.inputs && info.inputChannels > 0;
  impl_->inChannels = withInputs ? static_cast<int>(info.inputChannels) : 0;
  impl_->underruns = 0;
  impl_->load = 0.0f;
  impl_->peakLoad = 0.0f;
  impl_->blockRate = rate;
  if (info.outputChannels == 0 && !withInputs) return std::unexpected(std::format("{} has no outputs", info.name));
  impl_->resets = rt::asioResets();
  if (rt.openStream(info.outputChannels > 0 ? &params : nullptr, withInputs ? &inParams : nullptr, RTAUDIO_FLOAT32, rate, &frames, &Impl::callback, impl_.get(), &options) != RTAUDIO_NO_ERROR)
    return std::unexpected(std::format("can't open {}: {}", info.name, rt.getErrorText()));
  if (rt.startStream() != RTAUDIO_NO_ERROR) {
    const auto error = rt.getErrorText();
    rt.closeStream();
    return std::unexpected(std::format("can't start {}: {}", info.name, error));
  }
  if (asio) rt::asioOpened(info);
  impl_->asio = asio;
  impl_->device = info.name;
  impl_->rate = rt.getStreamSampleRate();
  impl_->frames = frames;
  impl_->latency = latencyOf(info.name, frames);
  if (impl_->latency.outputMs <= 0 && impl_->rate > 0) {
    // The system can't be asked (Windows): the stream's own figures, which an ASIO driver
    // gives (its buffer included); at least a block each way.
    const double msPerFrame = 1000.0 / impl_->rate;
    impl_->latency.outputMs = static_cast<double>(std::max<long>(rt.getStreamLatency(0), frames)) * msPerFrame;
    if (withInputs) impl_->latency.inputMs = static_cast<double>(std::max<long>(rt.getStreamLatency(1), frames)) * msPerFrame;
  }
  impl_->lost = false;
  impl_->watch(coreAudioId(info.name));
  return {};
}

void Output::close() {
  impl_->unwatch();
#if defined(__linux__)
  if (impl_->jack) impl_->jack->close();
  impl_->jack.reset();
#endif
  if (impl_->rt) {
    std::unique_lock<std::mutex> asioLock;
    if (impl_->asio) asioLock = rt::asioLock();
    auto& rt = *impl_->rt;
    // Aborted, not stopped: stopStream waits (with no time limit) for the callback to play out
    // what it holds, and a device that went away (switched off, unplugged) never calls back
    // again, so it would hang the app. Closing has nothing left to play anyway.
    if (rt.isStreamRunning()) rt.abortStream();
    if (rt.isStreamOpen()) rt.closeStream();
    if (impl_->asio) rt::asioClosed();
    impl_->asio = false;
  }
  impl_->render = nullptr;
}

// A stream whose device went away counts as closed: its owner closes it (and opens again).
// Through ASIO: when a driver asked to be reset since it opened (switched off, rate changed).
// Through WASAPI: RtAudio's thread stops on the device's error (unplugged, switched off), so
// a stream that is open but no longer running is gone too (Tormix never stops one it keeps).
bool Output::isOpen() const {
#if defined(__linux__)
  if (impl_->jack) return impl_->jack->running();
#endif
  return impl_->rt && impl_->rt->isStreamOpen() && impl_->rt->isStreamRunning() &&
         !impl_->lost.load(std::memory_order_acquire) && !(impl_->asio && rt::asioResets() != impl_->resets);
}
const std::string& Output::device() const { return impl_->device; }
unsigned Output::rate() const { return impl_->rate; }
unsigned Output::bufferFrames() const {
#if defined(__linux__)
  if (impl_->jack) return impl_->jack->frames();  // the graph's block now
#endif
  return impl_->frames;
}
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
#if defined(__linux__)
  if (impl_->jack) return impl_->underruns.load(std::memory_order_relaxed) + impl_->jack->xruns();
#endif
  return impl_->underruns.load(std::memory_order_relaxed);
}
float Output::load() const { return impl_->load.load(std::memory_order_relaxed); }
float Output::takePeakLoad() { return impl_->peakLoad.exchange(0.0f, std::memory_order_relaxed); }
std::vector<float> Output::takeChannelPeaks() const {
  const int n = std::min(isOpen() ? impl_->channels : 0, kMaxPeakChannels);
  std::vector<float> out(static_cast<std::size_t>(std::max(0, n)));
  for (std::size_t ch = 0; ch < out.size(); ++ch) out[ch] = impl_->peaks[ch].exchange(0.0f, std::memory_order_relaxed);
  return out;
}

// Without the driver's figures (other systems): the buffer, or what RtAudio reports if more.
static double roughMs(RtAudio& rt, unsigned frames, unsigned rate) {
  const long reported = rt.getStreamLatency();  // frames, both sides' device latency
  return 1000.0 * static_cast<double>(std::max<long>(reported, frames)) / rate;
}

double Output::latencyMs() const {
  if (!isOpen() || impl_->rate == 0) return 0.0;
#if defined(__linux__)
  if (impl_->jack) return 1000.0 * (impl_->jack->frames() + impl_->extraPlay) / impl_->rate;  // with the block now
#endif
  if (impl_->latency.outputMs > 0) return impl_->latency.outputMs;
  return roughMs(*impl_->rt, impl_->frames, impl_->rate);
}

double Output::throughMs() const {
  if (!isOpen() || impl_->rate == 0) return 0.0;
#if defined(__linux__)
  if (impl_->jack)
    return latencyMs() + (impl_->inChannels > 0 ? 1000.0 * (impl_->jack->frames() + impl_->extraRecord) / impl_->rate : 0.0);
#endif
  if (impl_->latency.throughMs() > 0) return impl_->latency.throughMs();
  return roughMs(*impl_->rt, impl_->frames, impl_->rate);
}

}  // namespace tormix::audio
