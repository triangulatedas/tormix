#include "tormix/audio/find_notes.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <complex>
#include <functional>
#include <numbers>
#include <numeric>
#include <thread>

namespace tormix::audio {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr int kLowKey = 21, kHighKey = 108;  // a piano's
constexpr int kKeys = kHighKey - kLowKey + 1;
constexpr double kHop = 0.01;  // seconds between frames

double keyHz(double key) { return 440.0 * std::exp2((key - 69.0) / 12.0); }
double hzKey(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }

// ---- the sound as the finders read it: mono, at 16-32 kHz ----

struct Mono {
  std::vector<float> x;
  double rate = 16000;
  [[nodiscard]] int frames() const { return static_cast<int>(static_cast<double>(x.size()) / rate / kHop) + 1; }
  [[nodiscard]] std::ptrdiff_t at(int frame) const { return std::lround(frame * kHop * rate); }
};

Mono toMono(const Sound& s, double from, double to) {
  Mono m;
  if (s.channels < 1 || s.rate == 0) return m;
  const auto total = static_cast<double>(s.frames());
  const auto a = static_cast<std::ptrdiff_t>(std::clamp(from * s.rate, 0.0, total));
  const auto b = static_cast<std::ptrdiff_t>(std::clamp(to * s.rate, 0.0, total));
  if (b <= a) return m;
  std::vector<float> mix(static_cast<std::size_t>(b - a));
  for (std::ptrdiff_t i = a; i < b; ++i) {
    float sum = 0;
    for (int c = 0; c < s.channels; ++c) sum += s.samples[static_cast<std::size_t>(i * s.channels + c)];
    mix[static_cast<std::size_t>(i - a)] = std::isfinite(sum) ? sum / static_cast<float>(s.channels) : 0.0f;
  }
  const int by = std::max(1, static_cast<int>(s.rate / 16000));
  m.rate = static_cast<double>(s.rate) / by;
  if (by == 1) {
    m.x = std::move(mix);
    return m;
  }
  // Every `by`-th sample, through a windowed-sinc low-pass just under the new Nyquist.
  const int half = 16 * by;
  std::vector<float> h(static_cast<std::size_t>(2 * half + 1));
  const double cut = 0.45 / by;
  for (int i = -half; i <= half; ++i) {
    const double sinc = i == 0 ? 2 * cut : std::sin(2 * kPi * cut * i) / (kPi * i);
    h[static_cast<std::size_t>(i + half)] = static_cast<float>(sinc * (0.5 + 0.5 * std::cos(kPi * i / (half + 1))));
  }
  const auto n = static_cast<std::ptrdiff_t>(mix.size());
  m.x.resize(static_cast<std::size_t>((n + by - 1) / by));
  for (std::size_t k = 0; k < m.x.size(); ++k) {
    const auto mid = static_cast<std::ptrdiff_t>(k) * by;
    float sum = 0;
    for (auto i = std::max<std::ptrdiff_t>(-half, -mid); i <= std::min<std::ptrdiff_t>(half, n - 1 - mid); ++i)
      sum += mix[static_cast<std::size_t>(mid + i)] * h[static_cast<std::size_t>(i + half)];
    m.x[k] = sum;
  }
  return m;
}

// ---- helpers ----

// A radix-2 FFT of one size.
class Fft {
 public:
  explicit Fft(std::size_t n) : n_(n), turn_(n / 2) {
    for (std::size_t i = 0; i < n / 2; ++i)
      turn_[i] = std::polar(1.0f, static_cast<float>(-2 * kPi * static_cast<double>(i) / static_cast<double>(n)));
  }
  void run(std::vector<std::complex<float>>& v) const {
    for (std::size_t i = 1, j = 0; i < n_; ++i) {
      std::size_t bit = n_ >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(v[i], v[j]);
    }
    for (std::size_t len = 2; len <= n_; len <<= 1) {
      const std::size_t half = len / 2, step = n_ / len;
      for (std::size_t i = 0; i < n_; i += len)
        for (std::size_t k = 0; k < half; ++k) {
          const auto w = turn_[k * step], b = v[i + k + half];
          const std::complex<float> t{b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real()};
          v[i + k + half] = v[i + k] - t;
          v[i + k] += t;
        }
    }
  }
  [[nodiscard]] std::size_t size() const { return n_; }

 private:
  std::size_t n_;
  std::vector<std::complex<float>> turn_;
};

// f(begin, end) over 0..n in blocks, on every core. Blocks don't depend on the core count, so
// neither does the answer.
void inBlocks(int n, const std::stop_token& stop, const std::function<void(int, int)>& f) {
  constexpr int kBlock = 128;
  std::atomic<int> next{0};
  auto work = [&] {
    for (int a = next.fetch_add(kBlock); a < n && !stop.stop_requested(); a = next.fetch_add(kBlock))
      f(a, std::min(n, a + kBlock));
  };
  const int cores = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 16);
  std::vector<std::jthread> others;
  for (int i = 1; i < std::min(cores, n / kBlock + 1); ++i) others.emplace_back(work);
  work();
}

float percentile(std::vector<float> v, double p) {
  if (v.empty()) return 0;
  const auto k = static_cast<std::ptrdiff_t>(std::lround(p * static_cast<double>(v.size() - 1)));
  std::ranges::nth_element(v, v.begin() + k);
  return v[static_cast<std::size_t>(k)];
}

// The same of the frames where something sounds (within 40 dB of the loudest): how loud a take is
// doesn't depend on how long it is silent.
float percentileSounding(std::vector<float> v, double p) {
  if (v.empty()) return 0;
  const float least = 0.01f * *std::ranges::max_element(v);
  std::erase_if(v, [&](float x) { return x < least; });
  return percentile(std::move(v), p);
}

// The level (RMS over 2 x `half` seconds) around each frame.
std::vector<float> levels(const Mono& m, double half) {
  std::vector<double> sum(m.x.size() + 1, 0.0);
  for (std::size_t i = 0; i < m.x.size(); ++i) sum[i + 1] = sum[i] + static_cast<double>(m.x[i]) * m.x[i];
  const auto n = static_cast<std::ptrdiff_t>(m.x.size()), h = std::max<std::ptrdiff_t>(1, std::lround(half * m.rate));
  std::vector<float> out(static_cast<std::size_t>(m.frames()));
  for (int t = 0; t < m.frames(); ++t) {
    const auto a = std::clamp<std::ptrdiff_t>(m.at(t) - h, 0, n), b = std::clamp<std::ptrdiff_t>(m.at(t) + h, 0, n);
    out[static_cast<std::size_t>(t)] =
        static_cast<float>(std::sqrt(std::max(0.0, sum[static_cast<std::size_t>(b)] - sum[static_cast<std::size_t>(a)]) / (2.0 * static_cast<double>(h))));
  }
  return out;
}

// Velocities from the notes' levels: a synth's level goes about with the velocity squared, and
// the loud notes of a take are around 110.
void setVelocities(std::vector<FoundNote>& notes, const std::vector<float>& level) {
  const float loud = std::max(1e-9f, percentile(level, 0.95));
  for (std::size_t i = 0; i < notes.size(); ++i)
    notes[i].velocity = std::clamp(static_cast<int>(std::lround(110.0 * std::sqrt(level[i] / loud))), 10, 127);
}

constexpr float kSilent = 1e-4f;  // -80 dBFS: a take that never gets louder holds nothing

// ---- one note at a time ----

struct Candidate {
  float key = 0, weight = 0;
};

// The likely pitches of each frame: dips of YIN's normalised difference function, each weighted
// by how many of a range of thresholds would choose it (as pYIN does).
std::vector<std::vector<Candidate>> pitches(const Mono& m, const std::stop_token& stop) {
  const int longest = static_cast<int>(m.rate / 30.0), shortest = std::max(2, static_cast<int>(m.rate / 2200.0));
  const int window = longest;  // at least one period of the lowest note
  const Fft fft(std::bit_ceil(static_cast<std::size_t>(window + 2 * longest)));
  std::vector<std::vector<Candidate>> out(static_cast<std::size_t>(m.frames()));
  inBlocks(m.frames(), stop, [&](int from, int to) {
    std::vector<std::complex<float>> a(fft.size());
    std::vector<float> x(static_cast<std::size_t>(window + longest));
    std::vector<double> d(static_cast<std::size_t>(longest + 1));
    const auto n = static_cast<std::ptrdiff_t>(m.x.size());
    for (int t = from; t < to; ++t) {
      const auto begin = m.at(t) - window / 2 - longest / 8;
      for (std::size_t i = 0; i < x.size(); ++i) {
        const auto at = begin + static_cast<std::ptrdiff_t>(i);
        x[i] = at >= 0 && at < n ? m.x[static_cast<std::size_t>(at)] : 0.0f;
      }
      // The first `window` samples against the whole stretch, moved by each lag: two real
      // signals in one FFT, their product back by another.
      std::ranges::fill(a, std::complex<float>{});
      for (std::size_t i = 0; i < x.size(); ++i) a[i] = {x[i], i < static_cast<std::size_t>(window) ? x[i] : 0.0f};
      fft.run(a);
      const auto size = fft.size();
      std::vector<std::complex<float>> c(size);
      for (std::size_t k = 0; k < size; ++k) {
        const auto p = a[k], q = std::conj(a[(size - k) % size]);
        const auto whole = (p + q) * 0.5f, head = (p - q) * std::complex<float>{0.0f, -0.5f};
        c[k] = std::conj(whole * std::conj(head));  // conjugated: a forward FFT then goes back
      }
      fft.run(c);
      double head = 0, moved = 0;
      for (int i = 0; i < window; ++i) head += static_cast<double>(x[static_cast<std::size_t>(i)]) * x[static_cast<std::size_t>(i)];
      moved = head;
      if (head < 1e-9) continue;
      double sum = 0;
      d[0] = 1;
      for (int lag = 1; lag <= longest; ++lag) {
        const double out0 = x[static_cast<std::size_t>(lag - 1)], in = x[static_cast<std::size_t>(lag + window - 1)];
        moved += in * in - out0 * out0;
        const double diff = std::max(0.0, head + moved - 2.0 * c[static_cast<std::size_t>(lag)].real() / static_cast<double>(size));
        sum += diff;
        d[static_cast<std::size_t>(lag)] = sum > 0 ? diff * lag / sum : 1.0;
      }
      // Each threshold takes the first dip under it; low thresholds count most.
      constexpr int kThresholds = 40;
      double best = 1e9;  // the lowest dip so far: a threshold at or above it is already taken
      for (int lag = shortest; lag < longest; ++lag) {
        const auto l = static_cast<std::size_t>(lag);
        if (!(d[l] < d[l - 1] && d[l] <= d[l + 1]) || d[l] >= best) continue;
        double weight = 0;
        for (int i = 1; i <= kThresholds; ++i) {
          const double th = 0.6 * i / kThresholds;
          if (th > d[l] && th <= best) weight += std::pow(1.0 - th, 6.0) * 6.0;
        }
        best = d[l];
        if (weight <= 0) continue;
        const double bend = d[l - 1] - 2 * d[l] + d[l + 1];
        const double exact = lag + (bend > 0 ? 0.5 * (d[l - 1] - d[l + 1]) / bend : 0.0);
        out[static_cast<std::size_t>(t)].push_back({static_cast<float>(hzKey(m.rate / exact)), static_cast<float>(weight / kThresholds)});
      }
    }
  });
  return out;
}

// How far the recording's tuning is from A = 440 (keys, -0.5..0.5): the mean of the weighted
// offsets from the nearest key, as angles.
template <typename Each>
double tuningOf(const Each& each) {
  std::complex<double> sum;
  double total = 0;
  each([&](double key, double weight) {
    sum += std::polar(weight, 2 * kPi * key);
    total += weight;
  });
  // Without a clear answer (slides, wide vibrato), 440.
  return total > 0 && std::abs(sum) > 0.15 * total ? std::arg(sum) / (2 * kPi) : 0.0;
}

// Each pitch as the average of the ones near it (within kNear keys) a tenth of a second each
// way: a voice that scoops into a note or swings around it reads as the note.
std::vector<std::vector<Candidate>> steady(const std::vector<std::vector<Candidate>>& found) {
  constexpr std::ptrdiff_t kReach = 10;  // frames
  constexpr float kNear = 0.5f;          // keys; more would blur fast semitone trills
  auto out = found;
  const auto frames = std::ssize(found);
  for (std::ptrdiff_t t = 0; t < frames; ++t)
    for (auto& c : out[static_cast<std::size_t>(t)]) {
      const float middle = c.key;
      float sum = 0, weight = 0;
      for (auto i = std::max<std::ptrdiff_t>(0, t - kReach); i <= std::min(frames - 1, t + kReach); ++i)
        for (const auto& o : found[static_cast<std::size_t>(i)])
          if (std::abs(o.key - middle) < kNear) sum += o.key * o.weight, weight += o.weight;
      if (weight > 0) c.key = sum / weight;
    }
  return out;
}

// Each note's pitch as it moved, from the pitches as they were heard (not steadied).
void addBends(std::vector<FoundNote>& notes, const std::vector<std::vector<Candidate>>& heard, double tuning) {
  constexpr float kFar = 2.5f;     // keys: farther is an octave or a partial, not this note
  constexpr float kSure = 0.3f;    // a candidate's weight
  // Frames at a note's ends whose window reaches out of it, where the pitch reads wrong.
  constexpr std::size_t kIn = 2, kOut = 4;
  constexpr double kStep = 0.02;   // keys: smaller moves aren't heard, and only fill the wire
  for (auto& n : notes) {
    const auto from = static_cast<std::size_t>(std::lround(n.start / kHop));
    const auto to = std::min(heard.size(), static_cast<std::size_t>(std::lround(n.end / kHop)));
    std::vector<std::pair<std::size_t, float>> line;  // frame, keys from the note's
    for (std::size_t t = from + kIn; t + kOut < to; ++t) {
      const Candidate* best = nullptr;
      for (const auto& c : heard[t])
        if (std::abs(c.key - static_cast<float>(tuning) - static_cast<float>(n.key)) < kFar && c.weight > kSure && (!best || c.weight > best->weight)) best = &c;
      if (best) line.emplace_back(t, best->key - static_cast<float>(tuning) - static_cast<float>(n.key));
    }
    for (std::size_t i = 0; i < line.size(); ++i) {
      // The median of the 5 around it: no single-frame slips.
      std::array<float, 5> near{};
      for (std::size_t j = 0; j < near.size(); ++j) near[j] = line[std::min(line.size() - 1, std::max<std::size_t>(i + j, 2) - 2)].second;
      std::ranges::nth_element(near, near.begin() + 2);
      const double keys = near[2];
      if (n.bend.empty()) n.bend.push_back({n.start, keys});  // before it is sure: as it first is
      else if (std::abs(keys - n.bend.back().keys) >= kStep) n.bend.push_back({static_cast<double>(line[i].first) * kHop, keys});
    }
  }
}

std::vector<FoundNote> findOne(const Mono& m, const std::stop_token& stop) {
  const auto heard = pitches(m, stop);
  const auto found = steady(heard);
  if (stop.stop_requested()) return {};
  const auto level = levels(m, 0.02);
  const float loud = percentileSounding(level, 0.98);
  if (loud < kSilent) return {};
  const double tuning = tuningOf([&](const auto& add) {
    for (std::size_t t = 0; t < found.size(); ++t)
      for (const auto& c : found[t])
        if (level[t] > loud * 0.05f) add(c.key, c.weight * level[t]);
  });

  // The likeliest run of notes (Viterbi): a state per key and one for no note. Changing costs,
  // so a wobble around a note stays in it.
  constexpr int kStates = kKeys + 1, kNone = kKeys;
  constexpr float kChange = 9.0f, kStart = 5.0f, kEnd = 3.0f;
  const auto frames = found.size();
  std::vector<std::array<std::uint8_t, kStates>> came(frames);
  std::array<float, kStates> score{}, next{};
  score.fill(-1e9f);
  score[kNone] = 0;
  for (std::size_t t = 0; t < frames; ++t) {
    std::array<float, kStates> fit{};
    float voiced = 0;
    if (level[t] > 0.03f * loud)  // 30 dB under the loud notes: soft ones count, what rings on doesn't
      for (const auto& c : found[t]) {
        voiced += c.weight;
        const double key = c.key - tuning - kLowKey;
        for (int k = std::max(0, static_cast<int>(key) - 1); k <= std::min(kKeys - 1, static_cast<int>(key) + 2); ++k) {
          const double off = (key - k) / 0.45;
          fit[static_cast<std::size_t>(k)] += c.weight * static_cast<float>(std::exp(-0.5 * off * off));
        }
      }
    fit[kNone] = 0.55f * std::max(0.0f, 1.0f - voiced) + 0.02f;
    const auto bestKey = static_cast<std::size_t>(std::max_element(score.begin(), score.begin() + kKeys) - score.begin());
    for (std::size_t s = 0; s < kStates; ++s) {
      std::size_t from = s;
      float best = score[s];
      auto consider = [&](std::size_t f, float cost) {
        if (score[f] - cost > best) best = score[f] - cost, from = f;
      };
      if (s == kNone) consider(bestKey, kEnd);
      else {
        consider(bestKey, kChange);
        consider(kNone, kStart);
      }
      next[s] = best + std::log(fit[s] + 1e-3f);
      came[t][s] = static_cast<std::uint8_t>(from);
    }
    score = next;
  }
  std::vector<int> path(frames);
  auto s = static_cast<std::size_t>(std::ranges::max_element(score) - score.begin());
  for (std::size_t t = frames; t-- > 0;) {
    path[t] = static_cast<int>(s);
    s = came[t][s];
  }

  constexpr std::size_t kShortest = 5;  // frames
  // The same key again without a gap: the level jumps up within the note.
  const auto fine = levels(m, 0.008);
  auto struck = [&](std::size_t t) {
    if (t < 4 || t + 4 >= frames) return false;
    const float before = std::min({fine[t - 4], fine[t - 3], fine[t - 2]}), after = std::max({fine[t + 1], fine[t + 2], fine[t + 3]});
    return after > before * 2.5f && after > loud * 0.08f;
  };
  std::vector<FoundNote> notes;
  std::vector<float> loudness;
  for (std::size_t a = 0; a < frames;) {
    std::size_t b = a + 1;
    while (b < frames && path[b] == path[a]) ++b;
    if (path[a] != kNone) {
      std::vector<std::size_t> starts{a};
      for (std::size_t t = a + 8; t + 5 < b; ++t)
        if (struck(t) && t - starts.back() >= 8) {
          while (t + 5 < b && struck(t + 1) && fine[t + 1] - fine[t] > fine[t] - fine[t - 1]) ++t;  // its steepest place
          starts.push_back(t);
        }
      // The pitch is sure only a little into a note: it starts where the level rose to it.
      {
        const std::size_t back = a >= 9 ? a - 9 : 0;
        std::size_t steepest = a;
        float most = 0;
        for (std::size_t t = back; t <= std::min(a + 1, frames - 3); ++t) {
          const float up = fine[t + 2] - (t >= 2 ? fine[t - 2] : 0.0f);
          if (up > most) most = up, steepest = t;
        }
        if (most > 0.25f * level[std::min(a + 4, frames - 1)]) {
          const float full = level[std::min(a + 8, frames - 1)];
          while (steepest > (a > 14 ? a - 14 : 0) && fine[steepest - 1] < fine[steepest] && fine[steepest] > 0.5f * full) --steepest;
          starts[0] = steepest;
        }
        else starts[0] = a >= 2 ? a - 2 : 0;  // a change of pitch without a new attack
        if (!notes.empty()) {
          // The note before ends there, but keeps the shortest a note can be.
          auto& before = notes.back();
          starts[0] = std::max(starts[0], static_cast<std::size_t>(std::lround(before.start / kHop)) + kShortest);
          before.end = std::min(before.end, static_cast<double>(starts[0]) * kHop);
        }
      }
      for (std::size_t i = 0; i < starts.size(); ++i) {
        const auto from = starts[i], to = i + 1 < starts.size() ? starts[i + 1] : b;
        if (to < from + kShortest) continue;
        notes.push_back({static_cast<double>(from) * kHop, static_cast<double>(to) * kHop, path[a] + kLowKey, 100, {}});
        loudness.push_back(*std::max_element(level.begin() + static_cast<std::ptrdiff_t>(from),
                                             level.begin() + static_cast<std::ptrdiff_t>(std::min(to, from + 20))));
      }
    }
    a = b;
  }
  setVelocities(notes, loudness);
  addBends(notes, heard, tuning);
  return notes;
}

// ---- chords ----

// The spectrum on a scale of keys, kPerKey bins to a key: long windows for low pitches (their
// partials are close together), short ones for high.
class Spectrum {
 public:
  static constexpr int kPerKey = 3;
  explicit Spectrum(double rate) : rate_(rate) {
    for (const double seconds : {0.256, 0.128, 0.064}) {
      const auto length = static_cast<std::size_t>(std::lround(seconds * rate)) | 1;
      Window w{{}, Fft(std::bit_ceil(length * 2))};
      w.shape.resize(length);
      double sum = 0;
      for (std::size_t i = 0; i < length; ++i) {
        w.shape[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(length)));
        sum += w.shape[i];
      }
      for (auto& v : w.shape) v *= static_cast<float>(2 / sum);  // a sine of level 1 reads 1
      windows_.push_back(std::move(w));
    }
    for (int i = -kPerKey; ; ++i) {
      const double hz = keyHz(kLowKey + static_cast<double>(i) / kPerKey);
      if (hz > std::min(7500.0, rate * 0.45)) break;
      const std::size_t w = hz < 400 ? 0 : hz < 1600 ? 1 : 2;
      const auto size = static_cast<double>(windows_[w].fft.size());
      const auto k = static_cast<std::size_t>(std::lround(hz / rate * size));
      bins_.push_back({w, k, static_cast<double>(k) * rate / size});
    }
  }
  [[nodiscard]] std::size_t size() const { return bins_.size(); }
  [[nodiscard]] double hz(std::size_t bin) const { return bins_[bin].hz; }
  // What a bin reads of a sine of level 1 at `hz`: its window's transform (Hann).
  [[nodiscard]] double reads(std::size_t bin, double hz) const {
    const auto& b = bins_[bin];
    const double x = std::abs(hz - b.hz) * static_cast<double>(windows_[b.window].shape.size()) / rate_;
    if (x < 1e-6) return 1;
    if (std::abs(x - 1) < 1e-6) return 0.5;
    if (x > 6) return 0;
    return std::abs(std::sin(kPi * x) / (kPi * x) / (1 - x * x));
  }
  void read(const Mono& m, int frame, float* out, std::vector<std::complex<float>>& v) const {
    const auto n = static_cast<std::ptrdiff_t>(m.x.size());
    for (std::size_t w = 0; w < windows_.size(); ++w) {
      const auto& win = windows_[w];
      v.assign(win.fft.size(), {});
      const auto begin = m.at(frame) - static_cast<std::ptrdiff_t>(win.shape.size() / 2);
      for (std::size_t i = 0; i < win.shape.size(); ++i)
        if (const auto at = begin + static_cast<std::ptrdiff_t>(i); at >= 0 && at < n) v[i] = m.x[static_cast<std::size_t>(at)] * win.shape[i];
      win.fft.run(v);
      for (std::size_t b = 0; b < bins_.size(); ++b)
        if (bins_[b].window == w) out[b] = std::abs(v[bins_[b].k]);
    }
  }

 private:
  struct Window {
    std::vector<float> shape;
    Fft fft;
  };
  struct Bin {
    std::size_t window, k;
    double hz;
  };
  double rate_;
  std::vector<Window> windows_;
  std::vector<Bin> bins_;
};

// The spectrogram is explained as notes (non-negative matrix factorisation, beta-divergence
// with beta 0.5, so quiet partials count too). A note's spectrum is a sum of kGroups groups of
// neighbouring partials; how strong each group is, is learned from the recording. A few broad
// bands of noise take the hammers, picks and breath.
constexpr std::size_t kGroups = 6, kNoise = 8, kParts = kKeys + kNoise;

struct Model {
  std::size_t bins = 0;
  std::vector<float> groups;                        // [key][group][bin]
  std::vector<std::array<float, kGroups>> strength;  // [key][group]
  std::vector<float> parts;                         // [part][bin]: the notes, then the noise
  std::array<float, kKeys> weight{};                 // a note's whole spectrum, summed

  float* group(std::size_t key, std::size_t g) { return groups.data() + (key * kGroups + g) * bins; }
  float* part(std::size_t p) { return parts.data() + p * bins; }
  [[nodiscard]] const float* part(std::size_t p) const { return parts.data() + p * bins; }

  void mix() {
    for (std::size_t k = 0; k < kKeys; ++k) {
      float* out = part(k);
      std::fill_n(out, bins, 1e-7f);
      for (std::size_t g = 0; g < kGroups; ++g) {
        const float* in = group(k, g);
        const float s = strength[k][g];
        for (std::size_t b = 0; b < bins; ++b) out[b] += s * in[b];
      }
      weight[k] = std::accumulate(out, out + bins, 0.0f);
    }
  }
};

constexpr std::array<float, kGroups> kUsual{1.0f, 0.6f, 0.35f, 0.18f, 0.07f, 0.02f};

Model makeModel(const Spectrum& sp, double tuning) {
  Model m;
  m.bins = sp.size();
  m.groups.assign(kKeys * kGroups * m.bins, 0.0f);
  m.parts.assign(kParts * m.bins, 0.0f);
  m.strength.assign(kKeys, kUsual);
  const double top = sp.hz(m.bins - 1);
  for (std::size_t k = 0; k < kKeys; ++k) {
    const double f0 = keyHz(kLowKey + static_cast<double>(k) + tuning);
    for (int n = 1; n <= 40; ++n) {
      const double hz = f0 * n * std::sqrt(1 + 5e-5 * n * n);  // strings are a little stiff
      if (hz > top * 1.02) break;
      // Groups centred on partials 1, 2, 4, 8 ... overlapping halfway: each holds odd and even
      // partials, so a note can't be learned as the one an octave above.
      const double at = std::log2(n);
      for (std::size_t g = 0; g < kGroups; ++g) {
        const double w = 1.0 - std::abs(at - static_cast<double>(g));
        if (w <= 0) continue;
        float* out = m.group(k, g);
        for (std::size_t b = 0; b < m.bins; ++b) out[b] += static_cast<float>(w * sp.reads(b, hz));
      }
    }
  }
  for (std::size_t j = 0; j < kNoise; ++j)
    for (std::size_t b = 0; b < m.bins; ++b) {
      const double at = static_cast<double>(b) / static_cast<double>(m.bins - 1) * (kNoise - 1);
      m.part(kKeys + j)[b] = static_cast<float>(0.1 * std::max(0.0, 1 - std::abs(at - static_cast<double>(j)))) + 1e-7f;
    }
  m.mix();
  return m;
}

// Every note costs a little, so few notes are preferred over many faint ones.
constexpr float kSparse = 0.23f;

// Activations of one frame: `rounds` multiplicative updates of h against the spectrum v.
void explain(const Model& m, const float* v, float* h, int rounds, std::vector<float>& work) {
  const std::size_t n = m.bins;
  work.resize(3 * n);
  float *all = work.data(), *want = all + n, *have = want + n;
  for (int r = 0; r < rounds; ++r) {
    std::fill_n(all, n, 1e-7f);
    for (std::size_t p = 0; p < kParts; ++p) {
      const float a = h[p];
      if (a < 1e-9f) continue;
      const float* w = m.part(p);
      for (std::size_t b = 0; b < n; ++b) all[b] += a * w[b];
    }
    for (std::size_t b = 0; b < n; ++b) {
      have[b] = 1.0f / std::sqrt(all[b]);
      want[b] = v[b] * have[b] / all[b];
    }
    for (std::size_t p = 0; p < kParts; ++p) {
      if (h[p] < 1e-9f) continue;
      const float* w = m.part(p);
      float up = 0, down = 1e-12f;
      for (std::size_t b = 0; b < n; ++b) up += w[b] * want[b], down += w[b] * have[b];
      h[p] *= up / (down + (p < kKeys ? kSparse * m.weight[p] : 0.0f));
    }
  }
}

// Learns how strong the partials of this recording's notes are, from `frames` of it.
void learn(Model& m, const std::vector<float>& spectra, const std::vector<int>& frames, const std::stop_token& stop) {
  const std::size_t n = m.bins;
  std::vector<float> h(frames.size() * kParts, 0.01f);
  for (int pass = 0; pass < 5 && !stop.stop_requested(); ++pass) {
    inBlocks(static_cast<int>(frames.size()), stop, [&](int a, int b) {
      std::vector<float> work;
      for (int i = a; i < b; ++i)
        explain(m, spectra.data() + static_cast<std::size_t>(frames[static_cast<std::size_t>(i)]) * n,
                h.data() + static_cast<std::size_t>(i) * kParts, pass == 0 ? 25 : 8, work);
    });
    // The groups' strengths, from all frames at once: per key, what it is asked for and has.
    std::vector<float> want(kKeys * n, 0.0f), have(kKeys * n, 0.0f), all(n);
    std::array<float, kKeys> used{};
    for (std::size_t i = 0; i < frames.size(); ++i) {
      const float *v = spectra.data() + static_cast<std::size_t>(frames[i]) * n, *hi = h.data() + i * kParts;
      std::ranges::fill(all, 1e-7f);
      for (std::size_t p = 0; p < kParts; ++p)
        for (std::size_t b = 0; b < n; ++b) all[b] += hi[p] * m.part(p)[b];
      const float most = *std::max_element(hi, hi + kKeys);
      for (std::size_t k = 0; k < kKeys; ++k) {
        if (hi[k] < 0.02f * most) continue;
        used[k] += hi[k];
        for (std::size_t b = 0; b < n; ++b) {
          const float inv = 1.0f / std::sqrt(all[b]);
          want[k * n + b] += hi[k] * v[b] * inv / all[b];
          have[k * n + b] += hi[k] * inv;
        }
      }
    }
    auto learned = m.strength;
    for (std::size_t k = 0; k < kKeys; ++k)
      for (std::size_t g = 0; g < kGroups; ++g) {
        const float* e = m.group(k, g);
        float up = 0, down = 1e-12f;
        for (std::size_t b = 0; b < n; ++b) up += e[b] * want[k * n + b], down += e[b] * have[k * n + b];
        if (up > 0) learned[k][g] *= up / down;
      }
    // Neighbouring keys sound alike: each takes what the keys around it learned, by how much
    // they were played, and a little of the usual.
    const float total = std::accumulate(used.begin(), used.end(), 1e-9f);
    for (std::size_t k = 0; k < kKeys; ++k) {
      std::array<float, kGroups> sum{};
      float weight = 0.01f * total;
      for (std::size_t g = 0; g < kGroups; ++g) sum[g] = weight * kUsual[g];
      for (std::size_t q = 0; q < kKeys; ++q) {
        const float off = (static_cast<float>(q) - static_cast<float>(k)) / 5.0f;
        const float w = used[q] * std::exp(-0.5f * off * off);
        const float size = std::accumulate(learned[q].begin(), learned[q].end(), 1e-9f);
        for (std::size_t g = 0; g < kGroups; ++g) sum[g] += w * 2.2f * learned[q][g] / size;
        weight += w;
      }
      for (std::size_t g = 0; g < kGroups; ++g) m.strength[k][g] = sum[g] / weight;
    }
    m.mix();
  }
}

std::vector<FoundNote> findMany(const Mono& m, const std::stop_token& stop) {
  const Spectrum sp(m.rate);
  const std::size_t n = sp.size();
  const int frames = m.frames();
  const auto level = levels(m, 0.03);
  const float loud = percentileSounding(level, 0.98);
  if (loud < kSilent) return {};
  std::vector<float> spectra(static_cast<std::size_t>(frames) * n);
  inBlocks(frames, stop, [&](int a, int b) {
    std::vector<std::complex<float>> v;
    for (int t = a; t < b; ++t) sp.read(m, t, spectra.data() + static_cast<std::size_t>(t) * n, v);
  });
  if (stop.stop_requested()) return {};
  for (auto& v : spectra) v /= loud;  // the model's numbers don't depend on the take's level

  // Learn from up to 1200 frames spread over what sounds.
  std::vector<int> sounding;
  for (int t = 0; t < frames; ++t)
    if (level[static_cast<std::size_t>(t)] > loud * 0.05f) sounding.push_back(t);
  std::vector<int> some;
  const std::size_t step = sounding.size() / 1200 + 1;
  for (std::size_t i = 0; i < sounding.size(); i += step) some.push_back(sounding[i]);

  // The tuning, from the spectra's peaks where bins are narrow enough to tell (over 200 Hz).
  const double tuning = tuningOf([&](const auto& add) {
    for (const int t : some) {
      const float* v = spectra.data() + static_cast<std::size_t>(t) * n;
      for (std::size_t b = 1; b + 1 < n; ++b) {
        if (sp.hz(b) < 200 || sp.hz(b) > 1500 || v[b] < v[b - 1] || v[b] <= v[b + 1] || v[b] < 0.02f) continue;
        const double l = std::log(v[b - 1] + 1e-9), c = std::log(v[b] + 1e-9), r = std::log(v[b + 1] + 1e-9);
        const double off = std::clamp(0.5 * (l - r) / std::min(-1e-9, l - 2 * c + r), -0.5, 0.5);
        const double bin = hzKey(sp.hz(b)), step2 = off >= 0 ? hzKey(sp.hz(b + 1)) - bin : bin - hzKey(sp.hz(b - 1));
        add(bin + off * step2, v[b]);
      }
    }
  });
  auto model = makeModel(sp, tuning);
  learn(model, spectra, some, stop);

  // How loud each key is, frame by frame.
  std::vector<float> act(static_cast<std::size_t>(frames) * kKeys, 0.0f);
  std::array<float, kKeys> unit{};
  for (std::size_t k = 0; k < kKeys; ++k) {
    float sum = 0;
    for (std::size_t b = 0; b < n; ++b) sum += model.part(k)[b] * model.part(k)[b];
    unit[k] = std::sqrt(sum);
  }
  inBlocks(frames, stop, [&](int a, int b) {
    std::vector<float> work;
    std::array<float, kParts> h{};
    for (int t = a; t < b; ++t) {
      if (level[static_cast<std::size_t>(t)] < loud * 0.003f) continue;
      h.fill(0.01f);
      explain(model, spectra.data() + static_cast<std::size_t>(t) * n, h.data(), 50, work);
      for (std::size_t k = 0; k < kKeys; ++k) act[static_cast<std::size_t>(t) * kKeys + k] = h[k] * unit[k];
    }
  });
  if (stop.stop_requested()) return {};

  std::vector<float> loudest(static_cast<std::size_t>(frames), 0.0f);
  for (int t = 0; t < frames; ++t)
    loudest[static_cast<std::size_t>(t)] = *std::max_element(act.begin() + t * kKeys, act.begin() + (t + 1) * kKeys);
  const float full = percentileSounding(loudest, 0.95);

  // A median of 5 over each key's frames: no single-frame spikes.
  std::vector<float> smooth(act.size());
  for (int t = 0; t < frames; ++t)
    for (std::size_t k = 0; k < kKeys; ++k) {
      std::array<float, 5> five{};
      for (int i = -2; i <= 2; ++i) five[static_cast<std::size_t>(i + 2)] = act[static_cast<std::size_t>(std::clamp(t + i, 0, frames - 1)) * kKeys + k];
      std::ranges::nth_element(five, five.begin() + 2);
      smooth[static_cast<std::size_t>(t) * kKeys + k] = five[2];
    }

  std::vector<FoundNote> notes;
  std::vector<float> loudness;
  constexpr int kReach = 4;  // frames each way a rise is measured over
  // What counts as a note starting (all measured against known notes played by many sounds):
  constexpr float kRise = 0.2f;      // it rises by this much of the take's loud notes
  constexpr float kAmong = 0.125f;   // and is this loud next to the loudest key then,
  constexpr float kFresh = 0.68f;    // most of it new;
  constexpr float kAgain = 0.62f;    // the same, for a key struck while it sounds
  constexpr float kStruck = 0.25f;   // the same, where the whole sound's level jumps too
  constexpr float kBeside = 0.8f;    // against the keys next to it
  constexpr float kUnder = 0.32f;    // against a key below whose partial it could be
  constexpr float kFaint = 0.35f;    // a slow attack starts under this much of its level
  constexpr float kGone = 0.16f;     // it ends at this much of its loudest
  constexpr int kShortest = 5;       // frames
  auto at = [&](int k, int t) { return k < 0 || k >= kKeys || t < 0 || t >= frames ? 0.0f : smooth[static_cast<std::size_t>(t * kKeys + k)]; };
  // Where the sound's level jumps: a key struck again shows there even when the gap before it
  // is shorter than the long windows of low pitches.
  const auto fine = levels(m, 0.008);
  std::vector<char> jumps(static_cast<std::size_t>(frames), 0);
  for (int t = 4; t + 4 < frames; ++t) {
    const auto i = static_cast<std::size_t>(t);
    if (std::max({fine[i + 1], fine[i + 2], fine[i + 3]}) > 1.8f * std::min({fine[i - 4], fine[i - 3], fine[i - 2]}))
      for (std::size_t j = i - 3; j <= i + 3; ++j) jumps[j] = 1;
  }
  auto held = [&](int k, int t) { return (at(k, t + 3) + at(k, t + 5) + at(k, t + 7) + at(k, t + 9)) / 4; };
  for (int k = 0; k < kKeys; ++k) {
    auto rise = [&](int t) { return at(k, t + kReach) - at(k, t - kReach); };
    int start = -1;
    float peak = 0;
    auto finish = [&](int end) {
      if (start >= 0 && end - start >= kShortest) {
        notes.push_back({start * kHop, end * kHop, k + kLowKey, 100, {}});
        loudness.push_back(peak);
      }
      start = -1;
    };
    // Whether a note of its own starts at t, not a trace of another one: next to a louder
    // key, or a partial of one below.
    auto own = [&](int t, float after) {
      float beside = 0, under = 0;
      for (const int d : {-1, 1}) beside = std::max(beside, held(k + d, t));
      for (const int d : {12, 19, 24, 28}) under = std::max(under, held(k - d, t));
      return after > kBeside * beside && after > kUnder * under;
    };
    for (int t = 0; t < frames; ++t) {
      const float r = rise(t);
      const bool top = r > rise(t - 1) && r >= rise(t + 1) && r >= rise(t - 2) && r >= rise(t + 2);
      const float after = held(k, t);
      const float among = loudest[static_cast<std::size_t>(std::min(t + 5, frames - 1))];
      if (top && r > kRise * full && after > kAmong * among && r > (start < 0 ? kFresh : jumps[static_cast<std::size_t>(t)] ? kStruck : kAgain) * after &&
          (start < 0 || t - start >= 8) && own(t, after)) {
        // A slow attack starts before its steepest rise: back to where it was still faint.
        int from = t;
        while (from > std::max(0, t - 12) && at(k, from - 1) < at(k, from) && at(k, from) > kFaint * after) --from;
        finish(from);
        start = from;
        peak = after;
      } else if (start >= 0) {
        if (t < start + 12) peak = std::max(peak, at(k, t));
        if (t > start + kReach && at(k, t) < std::max(kGone * peak, 0.01f * full)) finish(t);
      }
    }
    finish(frames);
  }
  setVelocities(notes, loudness);
  return notes;
}

}  // namespace

std::vector<FoundNote> findNotes(const Sound& sound, Voices voices, double from, double to, std::stop_token stop) {
  from = std::max(0.0, from);
  const auto m = toMono(sound, from, to);
  if (static_cast<double>(m.x.size()) < 0.05 * m.rate) return {};
  auto notes = voices == Voices::One ? findOne(m, stop) : findMany(m, stop);
  if (stop.stop_requested()) return {};
  const double length = static_cast<double>(m.x.size()) / m.rate;
  for (auto& n : notes) {
    n.start += from;
    n.end = std::min(n.end, length) + from;
    for (auto& b : n.bend) b.time += from;
  }
  std::ranges::sort(notes, [](const FoundNote& a, const FoundNote& b) { return a.start != b.start ? a.start < b.start : a.key < b.key; });
  return notes;
}

}  // namespace tormix::audio
