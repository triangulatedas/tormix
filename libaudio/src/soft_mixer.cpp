#include "tormix/audio/soft_mixer.hpp"
#include "tormix/audio/devices.hpp"
#include "tormix/platform/text.hpp"
#include "computer_block.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

namespace tormix::audio {

thread_local detail::ComputerBlock detail::computerBlock;

namespace {
// The largest block a stream hands over (RtAudio may give more than asked for).
constexpr int kMaxFrames = 8192;

void peakInto(std::atomic<float>& p, float v) {
  if (v > p.load(std::memory_order_relaxed)) p.store(v, std::memory_order_relaxed);
}
}  // namespace

SoftMixer::SoftMixer(int inputs, int outputs)
    : inputs_(std::max(0, inputs)),
      outputs_(std::max(0, outputs)),
      mixes_(std::max(1, (outputs_ + 1) / 2)),
      target_(static_cast<std::size_t>(mixes_) * static_cast<std::size_t>(inputs_ + outputs_) * 2),
      current_(target_.size(), 0.0f),
      mixTarget_(static_cast<std::size_t>(mixes_)),
      mixCurrent_(static_cast<std::size_t>(mixes_), 1.0f),
      channelPeak_(static_cast<std::size_t>(inputs_ + outputs_)),
      mixPeak_(static_cast<std::size_t>(mixes_) * 2),
      scratch_(static_cast<std::size_t>(kMaxFrames) * 2, 0.0f),
      playWithComputer_(static_cast<std::size_t>(kMaxFrames) * static_cast<std::size_t>(std::max(outputs_, 2)), 0.0f) {
  for (auto& g : target_) g.store(0.0f);
  for (auto& g : mixTarget_) g.store(1.0f);
  for (auto& p : channelPeak_) p.store(0.0f);
  for (auto& p : mixPeak_) p.store(0.0f);
}

void SoftMixer::setGain(int mix, int channel, float left, float right) {
  if (mix < 0 || mix >= mixes_ || channel < 0 || channel >= channels()) return;
  target_[at(mix, channel, 0)].store(left, std::memory_order_relaxed);
  target_[at(mix, channel, 1)].store(right, std::memory_order_relaxed);
}

void SoftMixer::setMixGain(int mix, float gain) {
  if (mix >= 0 && mix < mixes_) mixTarget_[static_cast<std::size_t>(mix)].store(gain, std::memory_order_relaxed);
}

float SoftMixer::takeChannelPeak(int channel) {
  if (channel < 0 || channel >= channels()) return 0.0f;
  return channelPeak_[static_cast<std::size_t>(channel)].exchange(0.0f, std::memory_order_relaxed);
}

float SoftMixer::takeMixPeak(int mix, int side) {
  if (mix < 0 || mix >= mixes_ || side < 0 || side > 1) return 0.0f;
  return mixPeak_[static_cast<std::size_t>(mix * 2 + side)].exchange(0.0f, std::memory_order_relaxed);
}

bool SoftMixer::process(const float* in, int inChannels, const float* play, float* out, int outChannels, int frames) {
  if (busy_.exchange(true, std::memory_order_acquire)) return false;
  frames_.store(frames, std::memory_order_relaxed);
  const auto f = static_cast<std::size_t>(frames);
  const auto oc = static_cast<std::size_t>(outChannels);
  // The other programs' sound (Linux, computer_sound.hpp) plays on Play 1/2, with what Tormix plays there.
  if (const auto& pc = detail::computerBlock; pc.data && pc.frames == static_cast<unsigned>(frames) && outChannels >= 2 &&
                                              f * oc <= playWithComputer_.size()) {
    if (play) std::memcpy(playWithComputer_.data(), play, sizeof(float) * f * oc);
    else std::memset(playWithComputer_.data(), 0, sizeof(float) * f * oc);
    for (std::size_t i = 0; i < f; ++i) {
      playWithComputer_[i * oc] += pc.data[i * 2];
      playWithComputer_[i * oc + 1] += pc.data[i * 2 + 1];
    }
    play = playWithComputer_.data();
  }
  // The strips' levels, before anything else.
  const int ins = in ? std::min(inChannels, inputs_) : 0;
  for (int c = 0; c < ins; ++c) {
    float peak = 0.0f;
    for (std::size_t i = 0; i < f; ++i) peak = std::max(peak, std::abs(in[i * static_cast<std::size_t>(inChannels) + static_cast<std::size_t>(c)]));
    peakInto(channelPeak_[static_cast<std::size_t>(c)], peak);
  }
  const int plays = play ? std::min(outChannels, outputs_) : 0;
  for (int c = 0; c < plays; ++c) {
    float peak = 0.0f;
    for (std::size_t i = 0; i < f; ++i) peak = std::max(peak, std::abs(play[i * oc + static_cast<std::size_t>(c)]));
    peakInto(channelPeak_[static_cast<std::size_t>(inputs_ + c)], peak);
  }

  std::memset(out, 0, sizeof(float) * f * oc);
  if (!mixing_.load(std::memory_order_relaxed) || frames > kMaxFrames) {
    // No mixer: what Tormix plays goes out as it is.
    if (play) std::memcpy(out, play, sizeof(float) * f * oc);
    // The ramped gains stay where they were: when mixing comes back, it ramps on from them.
    busy_.store(false, std::memory_order_release);
    return true;
  }
  const bool monitor = monitor_.load(std::memory_order_relaxed);
  const float step = 1.0f / static_cast<float>(std::max(1, frames));
  for (int m = 0; m < mixes_; ++m) {
    const int l = 2 * m, r = 2 * m + 1;
    if (l >= outChannels) break;
    std::fill_n(scratch_.begin(), f * 2, 0.0f);
    bool any = false;
    for (int c = 0; c < channels(); ++c) {
      const bool isInput = c < inputs_;
      const float* src = isInput ? (c < ins ? in : nullptr) : (c - inputs_ < plays ? play : nullptr);
      const std::size_t stride = isInput ? static_cast<std::size_t>(inChannels) : oc;
      const std::size_t offset = static_cast<std::size_t>(isInput ? c : c - inputs_);
      for (int side = 0; side < 2; ++side) {
        const auto k = at(m, c, side);
        float target = target_[k].load(std::memory_order_relaxed);
        if (isInput && !monitor) target = 0.0f;
        float g = current_[k];
        if (g == 0.0f && target == 0.0f) continue;
        current_[k] = target;
        if (!src) continue;
        any = true;
        const float dg = (target - g) * step;
        float* dst = scratch_.data() + side;
        for (std::size_t i = 0; i < f; ++i, g += dg) dst[i * 2] += src[i * stride + offset] * g;
      }
    }
    // The mix's own level.
    const auto mi = static_cast<std::size_t>(m);
    const float target = mixTarget_[mi].load(std::memory_order_relaxed);
    float g = mixCurrent_[mi];
    mixCurrent_[mi] = target;
    float peakL = 0.0f, peakR = 0.0f;
    if (any) {
      const float dg = (target - g) * step;
      for (std::size_t i = 0; i < f; ++i, g += dg) {
        const float a = scratch_[i * 2] * g, b = scratch_[i * 2 + 1] * g;
        if (r < outChannels) {
          out[i * oc + static_cast<std::size_t>(l)] = a;
          peakL = std::max(peakL, std::abs(a));
          out[i * oc + static_cast<std::size_t>(r)] = b;
          peakR = std::max(peakR, std::abs(b));
        } else {
          // A mono last output: both sides, and its meter reads what is written.
          const float mono = 0.5f * (a + b);
          out[i * oc + static_cast<std::size_t>(l)] = mono;
          peakL = std::max(peakL, std::abs(mono));
        }
      }
    }
    peakInto(mixPeak_[mi * 2], peakL);
    peakInto(mixPeak_[mi * 2 + 1], r < outChannels ? peakR : peakL);
  }
  busy_.store(false, std::memory_order_release);
  return true;
}

namespace mixers {
namespace {
struct Entry {
  std::shared_ptr<SoftMixer> mixer;
  bool isDefault = false;
};
std::mutex mutex;
std::map<std::string, Entry, std::less<>> entries;
std::atomic<unsigned> gen{0};
std::atomic<double> limit{20.0};
std::atomic<unsigned> frames{128};
std::vector<std::string> anyway;

}  // namespace

void attach(const std::string& device, std::shared_ptr<SoftMixer> mixer, bool isDefaultOutput) {
  std::lock_guard lock(mutex);
  entries[device] = {std::move(mixer), isDefaultOutput};
  gen.fetch_add(1);
}

void detach(const std::string& device) {
  std::lock_guard lock(mutex);
  if (entries.erase(device)) gen.fetch_add(1);
}

std::shared_ptr<SoftMixer> find(std::string_view device) {
  std::lock_guard lock(mutex);
  auto it = entries.find(device);
  return it == entries.end() ? nullptr : it->second.mixer;
}

bool wantsInputs(std::string_view setting) {
  std::lock_guard lock(mutex);
  const auto mixing = [](const auto& entry) { return entry.second.mixer && entry.second.mixer->mixing(); };
  // As Output::open() picks: the system output, the exact name, or part of it.
  if (const auto exact = entries.find(setting); exact != entries.end()) return mixing(*exact);
  return std::ranges::any_of(entries, [&](const auto& entry) {
    return mixing(entry) && (setting.empty() ? entry.second.isDefault : matchDevice(entry.first, setting));
  });
}

unsigned generation() { return gen.load(); }

void setLatencyLimit(double ms) { limit.store(ms); }
double latencyLimit() { return limit.load(); }
void setPlayAnyway(std::vector<std::string> devices) {
  std::lock_guard lock(mutex);
  anyway = std::move(devices);
}
bool playAnyway(std::string_view device) {
  std::lock_guard lock(mutex);
  return std::ranges::contains(anyway, device);
}
void setBufferFrames(unsigned f) { frames.store(f); }
unsigned bufferFrames() { return frames.load(); }
}  // namespace mixers

}  // namespace tormix::audio
