#include "tormix/audio/output.hpp"
#include "tormix/audio/devices.hpp"

#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#endif

#include <RtAudio.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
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
  std::vector<std::string> out;
#ifdef __APPLE__
  auto text = [](AudioObjectID id, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, UInt32 element) {
    AudioObjectPropertyAddress a{sel, scope, element};
    CFStringRef s = nullptr;
    UInt32 size = sizeof(s);
    std::string r;
    if (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &s) == noErr && s) {
      char buf[256];
      if (CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8)) r = buf;
      CFRelease(s);
    }
    return r;
  };
  AudioObjectPropertyAddress all{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &all, 0, nullptr, &size) != noErr) return out;
  std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, nullptr, &size, ids.data()) != noErr) return out;
  auto lower = [](std::string t) {
    for (auto& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
  };
  for (const auto id : ids) {
    const std::string name = text(id, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, 0);
    // RtAudio names a device "<maker>: <name>"; Settings may hold either, or part of it.
    if (device.empty() || !(lower(std::string(device)).contains(lower(name)) || lower(name).contains(lower(std::string(device))))) continue;
    AudioObjectPropertyAddress cfg{kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeInput, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyDataSize(id, &cfg, 0, nullptr, &size) != noErr || size == 0) continue;
    std::vector<std::byte> raw(size);
    auto* list = reinterpret_cast<AudioBufferList*>(raw.data());
    if (AudioObjectGetPropertyData(id, &cfg, 0, nullptr, &size, list) != noErr) continue;
    UInt32 n = 0;
    for (UInt32 b = 0; b < list->mNumberBuffers; ++b) n += list->mBuffers[b].mNumberChannels;
    if (n == 0) continue;
    for (UInt32 ch = 1; ch <= n; ++ch) out.push_back(text(id, kAudioObjectPropertyElementName, kAudioDevicePropertyScopeInput, ch));
    if (std::ranges::all_of(out, &std::string::empty)) out.clear();
    break;
  }
#else
  (void)device;
#endif
  return out;
}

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
  int channels = 0, inChannels = 0;
  std::atomic<std::uint64_t> underruns{0};
  std::atomic<unsigned> blockRate{0};  // the rate, for the audio thread
  std::atomic<float> load{0.0f}, peakLoad{0.0f};
  Latency latency;  // as the driver tells it, at open
  // The device went away (unplugged, switched off): set by Core Audio's thread; the owner
  // sees the stream as closed and closes it on its own thread (RtAudio is patched not to).
  std::atomic<bool> lost{false};
  std::uint32_t watched = 0;  // the device listened to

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
    auto* self = static_cast<Impl*>(data);
    const DenormalsOff denormals;
    const auto start = std::chrono::steady_clock::now();
    const bool underflow = (status & RTAUDIO_OUTPUT_UNDERFLOW) != 0;
    if (underflow) self->underruns.fetch_add(1, std::memory_order_relaxed);
    auto* buf = static_cast<float*>(out);
    if (buf) std::memset(buf, 0, sizeof(float) * frames * static_cast<unsigned>(self->channels));
    if (self->render)
      self->render(static_cast<const float*>(in), in ? self->inChannels : 0, buf, self->channels, static_cast<int>(frames));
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
      // A device with inputs only (a USB microphone) opens only for its inputs.
      if (i.outputChannels == 0 && !(settings.inputs && !settings.device.empty() && i.inputChannels > 0)) continue;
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
  // Its inputs too, for the recorder (the same device, so one clock).
  RtAudio::StreamParameters inParams;
  inParams.deviceId = id;
  inParams.nChannels = info.inputChannels;
  inParams.firstChannel = 0;
  unsigned frames = settings.bufferFrames;
  impl_->render = std::move(render);
  impl_->channels = static_cast<int>(info.outputChannels);
  const bool withInputs = settings.inputs && info.inputChannels > 0;
  impl_->inChannels = withInputs ? static_cast<int>(info.inputChannels) : 0;
  impl_->underruns = 0;
  impl_->load = 0.0f;
  impl_->peakLoad = 0.0f;
  impl_->blockRate = rate;
  if (info.outputChannels == 0 && !withInputs) return std::unexpected(std::format("{} has no outputs", info.name));
  if (rt.openStream(info.outputChannels > 0 ? &params : nullptr, withInputs ? &inParams : nullptr, RTAUDIO_FLOAT32, rate, &frames, &Impl::callback, impl_.get(), &options) != RTAUDIO_NO_ERROR)
    return std::unexpected(std::format("can't open {}: {}", info.name, rt.getErrorText()));
  if (rt.startStream() != RTAUDIO_NO_ERROR) {
    const auto error = rt.getErrorText();
    rt.closeStream();
    return std::unexpected(std::format("can't start {}: {}", info.name, error));
  }
  impl_->device = info.name;
  impl_->rate = rt.getStreamSampleRate();
  impl_->frames = frames;
  impl_->latency = latencyOf(info.name, frames);
  impl_->lost = false;
  impl_->watch(coreAudioId(info.name));
  return {};
}

void Output::close() {
  impl_->unwatch();
  auto& rt = impl_->rt;
  if (rt.isStreamRunning()) rt.stopStream();
  if (rt.isStreamOpen()) rt.closeStream();
  impl_->render = nullptr;
}

// A stream whose device went away counts as closed: its owner closes it (and opens again).
bool Output::isOpen() const { return impl_->rt.isStreamOpen() && !impl_->lost.load(std::memory_order_acquire); }
const std::string& Output::device() const { return impl_->device; }
unsigned Output::rate() const { return impl_->rate; }
unsigned Output::bufferFrames() const { return impl_->frames; }
int Output::channels() const { return impl_->channels; }
int Output::inputChannels() const { return isOpen() ? impl_->inChannels : 0; }

std::vector<int> inputsFor(const std::vector<std::string>& names, std::string_view label) {
  auto lower = [](std::string_view t) {
    std::string s(t);
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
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
std::uint64_t Output::underruns() const { return impl_->underruns.load(std::memory_order_relaxed); }
float Output::load() const { return impl_->load.load(std::memory_order_relaxed); }
float Output::takePeakLoad() { return impl_->peakLoad.exchange(0.0f, std::memory_order_relaxed); }

// Without the driver's figures (other systems): the buffer, or what RtAudio reports if more.
static double roughMs(RtAudio& rt, unsigned frames, unsigned rate) {
  const long reported = rt.getStreamLatency();  // frames, both sides' device latency
  return 1000.0 * static_cast<double>(std::max<long>(reported, frames)) / rate;
}

double Output::latencyMs() const {
  if (!isOpen() || impl_->rate == 0) return 0.0;
  if (impl_->latency.outputMs > 0) return impl_->latency.outputMs;
  return roughMs(impl_->rt, impl_->frames, impl_->rate);
}

double Output::throughMs() const {
  if (!isOpen() || impl_->rate == 0) return 0.0;
  if (impl_->latency.throughMs() > 0) return impl_->latency.throughMs();
  return roughMs(impl_->rt, impl_->frames, impl_->rate);
}

}  // namespace tormix::audio
