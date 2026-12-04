#include "tormix/audio/loudness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <deque>
#include <numbers>
#include <vector>

namespace tormix::audio {

namespace {

struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  double z1 = 0, z2 = 0;
  double operator()(double x) {  // transposed direct form II
    const double y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

// BS.1770's K-weighting at any rate, from its analog prototypes (at 48 kHz these are the
// standard's own coefficients): a high shelf (+4 dB above about 1.7 kHz), then a high pass.
std::array<Biquad, 2> kWeighting(double rate) {
  std::array<Biquad, 2> f;
  {
    const double f0 = 1681.974450955533, gain = 3.999843853973347, q = 0.7071752369554196;
    const double k = std::tan(std::numbers::pi * f0 / rate);
    const double vh = std::pow(10.0, gain / 20.0), vb = std::pow(vh, 0.4996667741545416);
    const double a0 = 1.0 + k / q + k * k;
    f[0].b0 = (vh + vb * k / q + k * k) / a0;
    f[0].b1 = 2.0 * (k * k - vh) / a0;
    f[0].b2 = (vh - vb * k / q + k * k) / a0;
    f[0].a1 = 2.0 * (k * k - 1.0) / a0;
    f[0].a2 = (1.0 - k / q + k * k) / a0;
  }
  {
    const double f0 = 38.13547087602444, q = 0.5003270373238773;
    const double k = std::tan(std::numbers::pi * f0 / rate);
    const double a0 = 1.0 + k / q + k * k;
    f[1].b0 = 1.0;
    f[1].b1 = -2.0;
    f[1].b2 = 1.0;
    f[1].a1 = 2.0 * (k * k - 1.0) / a0;
    f[1].a2 = (1.0 - k / q + k * k) / a0;
  }
  return f;
}

double lufs(double power) { return -0.691 + 10.0 * std::log10(power); }

// 4x oversampling for the true peak: the three points between two samples, each from the 12
// samples around it (a Kaiser-windowed sinc, normalised to pass DC unchanged).
constexpr int kTaps = 12, kBefore = 5;  // samples n-5 .. n+6
using Phases = std::array<std::array<double, kTaps>, 3>;

double besselI0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 30; ++k) {
    term *= (x / (2.0 * k)) * (x / (2.0 * k));
    sum += term;
  }
  return sum;
}

const Phases& phases() {
  static const Phases table = [] {
    Phases p{};
    constexpr double beta = 5.0, half = 6.5;
    for (int ph = 0; ph < 3; ++ph) {
      const double frac = (ph + 1) / 4.0;
      double sum = 0;
      for (int k = 0; k < kTaps; ++k) {
        const double d = frac - (k - kBefore);  // distance from sample n+k-5
        const double sinc = d == 0 ? 1.0 : std::sin(std::numbers::pi * d) / (std::numbers::pi * d);
        const double r = d / half;
        const double win = std::abs(r) >= 1 ? 0.0 : besselI0(beta * std::sqrt(1.0 - r * r)) / besselI0(beta);
        p[ph][k] = sinc * win;
        sum += p[ph][k];
      }
      for (auto& w : p[ph]) w /= sum;
    }
    return p;
  }();
  return table;
}

// The true peak at each sample: the loudest of every channel at the sample and the three
// points after it.
std::vector<float> truePeaks(const Sound& s) {
  const auto frames = static_cast<std::ptrdiff_t>(s.frames());
  const int ch = std::max(1, s.channels);
  std::vector<float> out(static_cast<std::size_t>(frames), 0.0f);
  const auto& ph = phases();
  for (int c = 0; c < ch; ++c) {
    auto at = [&](std::ptrdiff_t i) -> double {
      return i < 0 || i >= frames ? 0.0 : s.samples[static_cast<std::size_t>(i * ch + c)];
    };
    for (std::ptrdiff_t n = 0; n < frames; ++n) {
      double peak = std::fabs(at(n));
      for (const auto& w : ph) {
        double v = 0;
        for (int k = 0; k < kTaps; ++k) v += w[k] * at(n + k - kBefore);
        peak = std::max(peak, std::fabs(v));
      }
      auto& o = out[static_cast<std::size_t>(n)];
      o = std::max(o, static_cast<float>(peak));
    }
  }
  return out;
}

double toDb(double v) { return v > 0 ? 20.0 * std::log10(v) : -120.0; }

// A look-ahead limiter: wherever the true peak would pass `ceiling`, the gain comes down over
// the look-ahead before it (so it is never over) and back up slowly after. False when nothing
// was over.
bool limit(Sound& s, double ceiling) {
  const auto peaks = truePeaks(s);
  const std::size_t n = peaks.size();
  std::vector<float> need(n);
  bool any = false;
  for (std::size_t i = 0; i < n; ++i) {
    need[i] = peaks[i] > ceiling ? static_cast<float>(ceiling / peaks[i]) : 1.0f;
    any |= need[i] < 1.0f;
  }
  if (!any) return false;
  const auto look = static_cast<std::size_t>(std::max(1.0, std::round(0.003 * s.rate)));  // 3 ms
  // The least gain needed in the next `look` samples ...
  std::vector<float> least(n);
  std::deque<std::size_t> window;  // indices, their gains rising
  for (std::size_t i = n; i-- > 0;) {
    while (!window.empty() && need[window.back()] >= need[i]) window.pop_back();
    window.push_back(i);
    while (window.front() >= i + look) window.pop_front();
    least[i] = need[window.front()];
  }
  // ... averaged over the look-ahead (each average covers the sample itself, so it is never
  // above what that sample needs), and let back up with a 100 ms release.
  const double release = 1.0 - std::exp(-1.0 / (0.1 * s.rate));
  const int ch = std::max(1, s.channels);
  double sum = static_cast<double>(look), g = 1;  // before the start: gain 1
  for (std::size_t i = 0; i < n; ++i) {
    sum += least[i] - (i >= look ? least[i - look] : 1.0);
    g = std::min(sum / static_cast<double>(look), g + (1.0 - g) * release);
    for (int c = 0; c < ch; ++c) s.samples[i * static_cast<std::size_t>(ch) + static_cast<std::size_t>(c)] *= static_cast<float>(g);
  }
  return true;
}

void scale(Sound& s, double gainDb) {
  const auto g = static_cast<float>(std::pow(10.0, gainDb / 20.0));
  for (auto& v : s.samples) v *= g;
}

}  // namespace

std::optional<double> integratedLufs(const Sound& sound) {
  const int ch = std::max(1, sound.channels);
  const std::size_t frames = sound.frames();
  const auto step = static_cast<std::size_t>(std::round(0.1 * sound.rate));  // blocks overlap by 75%
  if (step == 0 || frames < 4 * step) return std::nullopt;
  // The K-weighted energy of every 100 ms, all channels summed (their weights are 1).
  const std::size_t steps = frames / step;
  std::vector<double> energy(steps, 0.0);
  for (int c = 0; c < ch; ++c) {
    auto f = kWeighting(sound.rate);
    for (std::size_t i = 0; i < steps * step; ++i) {
      const double y = f[1](f[0](sound.samples[i * static_cast<std::size_t>(ch) + static_cast<std::size_t>(c)]));
      energy[i / step] += y * y;
    }
  }
  std::vector<double> blocks;  // mean square power of each 400 ms block
  for (std::size_t j = 0; j + 4 <= steps; ++j)
    blocks.push_back((energy[j] + energy[j + 1] + energy[j + 2] + energy[j + 3]) / static_cast<double>(4 * step));
  auto gated = [&](double gate) {
    double sum = 0;
    std::size_t count = 0;
    for (const double z : blocks)
      if (z > 0 && lufs(z) > gate) sum += z, ++count;
    return count > 0 ? std::optional<double>(sum / static_cast<double>(count)) : std::nullopt;
  };
  const auto absolute = gated(-70.0);
  if (!absolute) return std::nullopt;
  // Both gates hold (BS.1770): for quiet material the relative one can fall below -70.
  const auto relative = gated(std::max(-70.0, lufs(*absolute) - 10.0));
  return relative ? std::optional<double>(lufs(*relative)) : std::nullopt;
}

double truePeakDb(const Sound& sound) {
  const auto peaks = truePeaks(sound);
  float top = 0;
  for (const float v : peaks) top = std::max(top, v);
  return toDb(top);
}

LoudnessResult measureLoudness(const Sound& sound) {
  LoudnessResult r;
  r.before = r.after = integratedLufs(sound);
  r.peakDb = truePeakDb(sound);
  return r;
}

LoudnessResult toLoudness(Sound& sound, double targetLufs, double ceilingDbtp) {
  LoudnessResult r;
  r.before = integratedLufs(sound);
  if (!r.before) {
    r.peakDb = truePeakDb(sound);
    return r;
  }
  // The limiter aims a little under the ceiling: limiting the samples' gain moves the points
  // between them a little.
  const double ceiling = std::pow(10.0, (ceilingDbtp - 0.1) / 20.0);
  // A gain, then the limiter; what the limiter takes off is made up again, a few times (it
  // costs a little loudness), but never more than 3 dB over the plain gain.
  const double plain = targetLufs - *r.before;
  double gain = plain;
  Sound work;
  for (int pass = 0; pass < 4; ++pass) {
    work = sound;
    scale(work, gain);
    r.limited = limit(work, ceiling);
    r.after = integratedLufs(work);
    if (!r.limited || !r.after || std::fabs(*r.after - targetLufs) < 0.05) break;
    const double next = std::min(gain + (targetLufs - *r.after), plain + 3.0);
    if (next <= gain + 0.01) break;
    gain = next;
  }
  r.gainDb = gain;
  // Whatever still passes the ceiling (very little): the whole sound down by that much.
  r.peakDb = truePeakDb(work);
  if (r.peakDb > ceilingDbtp) {
    scale(work, ceilingDbtp - r.peakDb);
    r.after = integratedLufs(work);
    r.peakDb = truePeakDb(work);
  }
  sound = std::move(work);
  return r;
}

}  // namespace tormix::audio
