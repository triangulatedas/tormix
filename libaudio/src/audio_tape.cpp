#include "tormix/audio/audio_tape.hpp"
#include "tormix/platform/bytes.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/files.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <numbers>
#include <optional>
#include <span>
#include <utility>

#include "wav.hpp"

namespace tormix::audio {

namespace {

// A file's left and right at `seconds` into it; false outside it. At the stream's rate the
// sample at or before that point (as recorded); a file of another rate is read between its
// samples (linear), so playback and the export both play it at its own speed.
bool frameAt(const Sound& snd, double seconds, double rate, float& l, float& r) {
  const auto frames = static_cast<std::int64_t>(snd.frames());
  const double pos = seconds * snd.rate;
  auto at = [&](std::int64_t i, float& a, float& b) {
    const float* s = &snd.samples[static_cast<std::size_t>(i * snd.channels)];
    a = s[0];
    b = snd.channels > 1 ? s[1] : s[0];
  };
  const auto i = static_cast<std::int64_t>(std::floor(pos));
  if (i < 0 || i >= frames) return false;
  at(i, l, r);
  if (snd.rate == rate || i + 1 >= frames) return true;
  const auto f = static_cast<float>(pos - static_cast<double>(i));
  float l2 = 0, r2 = 0;
  at(i + 1, l2, r2);
  l += (l2 - l) * f;
  r += (r2 - r) * f;
  return true;
}


// The recorder's files: 32-bit float WAV (RF64 past 4 GiB); the sizes are filled in when the
// file closes. Whether all of it reached the file.
bool writeHeader(std::FILE* f, int channels, unsigned rate, std::uint64_t dataBytes) {
  const auto h = detail::wavHeader(detail::WavFormat::Float, channels, rate, 32, dataBytes);
  return std::fseek(f, 0, SEEK_SET) == 0 && std::fwrite(h.data(), 1, h.size(), f) == h.size();
}

// A WAV file's layout, from its first `bytes` (all of it, or only its start) and its full size.
struct WavLayout {
  int format = 0, channels = 0, bits = 0;
  unsigned rate = 0;
  std::size_t dataOffset = 0;
  std::uint64_t dataSize = 0;  // as far as the file goes: one cut short reads what's there
};

std::optional<WavLayout> scanWav(std::span<const unsigned char> bytes, std::uint64_t fileSize) {
  if (bytes.size() < 12 || (std::memcmp(bytes.data(), "RIFF", 4) != 0 && std::memcmp(bytes.data(), "RF64", 4) != 0) ||
      std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
    return std::nullopt;
  WavLayout w;
  bool hasData = false;
  std::uint64_t ds64Data = 0;  // RF64: the data chunk's real size
  for (std::size_t at = 12; at + 8 <= bytes.size();) {
    std::uint64_t size = bytes::readLe32(bytes, at + 4);
    const std::size_t body = at + 8;  // the end itself when the chunk is empty
    const std::uint64_t room = fileSize - at - 8;
    const std::size_t inHand = bytes.size() - at - 8;
    const bool isData = std::memcmp(&bytes[at], "data", 4) == 0;
    // A data chunk sized 0xFFFFFFFF is RF64's (the size is in ds64); one sized 0 or still
    // 0xFFFFFFFF without it was never closed (a crash while recording): it runs to the end.
    if (isData && size == 0xFFFFFFFFull && ds64Data > 0) size = ds64Data;
    else if (isData && (size == 0 || size == 0xFFFFFFFFull)) size = room;
    const std::uint64_t have = std::min(size, room);
    if (std::memcmp(&bytes[at], "ds64", 4) == 0 && have >= 16 && inHand >= 16) {
      ds64Data = bytes::readLe64(bytes, body + 8);
    } else if (std::memcmp(&bytes[at], "fmt ", 4) == 0 && have >= 16 && inHand >= 16) {
      w.format = bytes::readLe16(bytes, body);
      w.channels = bytes::readLe16(bytes, body + 2);
      w.rate = bytes::readLe32(bytes, body + 4);
      w.bits = bytes::readLe16(bytes, body + 14);
      if (w.format == 0xFFFE && have >= 26 && inHand >= 26) w.format = bytes::readLe16(bytes, body + 24);  // extensible: its sub-format
    } else if (isData) {
      hasData = true;
      w.dataOffset = at + 8;
      w.dataSize = have;
    }
    if (size >= room) break;
    const std::uint64_t next = at + 8 + size + (size & 1);
    if (next > bytes.size()) break;
    at = static_cast<std::size_t>(next);
  }
  if (!hasData || w.channels <= 0 || w.rate == 0) return std::nullopt;
  return w;
}

}  // namespace

std::shared_ptr<const Sound> loadWav(const std::filesystem::path& file) {
  const auto read = platform::readFile(file);
  if (!read) return nullptr;
  const auto bytes = platform::asBytes(*read);
  const auto layout = scanWav(bytes, bytes.size());
  if (!layout) return nullptr;
  const auto [format, channels, bits, rate, dataOffset, dataBytes] = *layout;
  const unsigned char* data = bytes.data() + dataOffset;
  const auto dataSize = static_cast<std::size_t>(dataBytes);
  auto sound = std::make_shared<Sound>();
  sound->channels = channels;
  sound->rate = rate;
  const int bytesPer = bits / 8;
  if (bytesPer <= 0) return nullptr;
  const std::size_t n = dataSize / static_cast<std::size_t>(bytesPer);
  sound->samples.resize(n - n % static_cast<std::size_t>(channels));
  for (std::size_t i = 0; i < sound->samples.size(); ++i) {
    const unsigned char* p = data + i * static_cast<std::size_t>(bytesPer);
    float v = 0;
    if (format == 3 && bits == 32) {
      std::memcpy(&v, p, 4);
    } else if (format == 1 && bits == 16) {
      v = static_cast<float>(static_cast<std::int16_t>(bytes::readLe16({p, 2}, 0))) / 32768.0f;
    } else if (format == 1 && bits == 24) {
      std::int32_t s = p[0] | (p[1] << 8) | (p[2] << 16);
      if (s & 0x800000) s -= 0x1000000;
      v = static_cast<float>(s) / 8388608.0f;
    } else if (format == 1 && bits == 32) {
      v = static_cast<float>(static_cast<std::int32_t>(bytes::readLe32({p, 4}, 0))) / 2147483648.0f;
    } else {
      return nullptr;
    }
    sound->samples[i] = v;
  }
  return sound;
}

std::optional<WavInfo> wavInfo(const std::filesystem::path& file) {
  // The chunks before the audio are small; 1 MiB covers any header worth reading.
  constexpr std::size_t kHead = 1 << 20;
  std::error_code ec;
  const auto fileSize = std::filesystem::file_size(file, ec);
  if (ec) return std::nullopt;
  std::ifstream in(file, std::ios::binary);
  std::vector<unsigned char> head(static_cast<std::size_t>(std::min<std::uint64_t>(fileSize, kHead)));
  if (!in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()))) return std::nullopt;
  const auto w = scanWav(head, fileSize);
  if (!w || w->bits < 8) return std::nullopt;
  const auto frameBytes = static_cast<std::uint64_t>(w->channels) * static_cast<std::uint64_t>(w->bits / 8);
  return WavInfo{w->channels, w->rate, w->dataSize / frameBytes};
}

std::expected<void, std::string> saveWav(const std::filesystem::path& file, const Sound& sound) {
  std::FILE* f = std::fopen(file.string().c_str(), "wb");
  if (!f) return std::unexpected(std::format("can't create {}", file.string()));
  bool ok = writeHeader(f, sound.channels, sound.rate, static_cast<std::uint64_t>(sound.samples.size()) * 4);
  // Little-endian hosts only.
  ok = std::fwrite(sound.samples.data(), 4, sound.samples.size(), f) == sound.samples.size() && ok;
  if (std::fclose(f) != 0 || !ok) return std::unexpected(std::format("can't write {}", file.string()));
  return {};
}

std::vector<float> peaks(const Sound& sound, double perSecond) {
  std::vector<float> out;
  if (perSecond <= 0 || sound.frames() == 0) return out;
  const auto step = std::max<std::size_t>(1, static_cast<std::size_t>(sound.rate / perSecond));
  const auto ch = static_cast<std::size_t>(sound.channels);
  out.reserve(sound.frames() / step + 1);
  for (std::size_t f = 0; f < sound.frames(); f += step) {
    float m = 0;
    const std::size_t end = std::min(sound.frames(), f + step);
    for (std::size_t i = f * ch; i < end * ch; ++i) m = std::max(m, std::fabs(sound.samples[i]));
    out.push_back(std::min(m, 1.0f));
  }
  return out;
}

// ---------------------------------------------------------------------------------------------

// One producer (the audio thread), one consumer (the writer thread). What is missing (no room
// for it, or the stream was interrupted) keeps its place: silence of that length goes there.
struct AudioTape::Ring {
  explicit Ring(std::size_t size) : buf(size) {}
  struct Gap {
    std::size_t at = 0;         // before the sample with this number
    std::uint64_t samples = 0;  // of silence
  };
  std::vector<float> buf;
  std::atomic<std::size_t> head{0}, tail{0};  // written, read (never wrap: they only grow)
  std::array<Gap, 64> gaps;
  std::atomic<std::size_t> gapHead{0}, gapTail{0};  // as head and tail
  std::atomic<std::uint64_t> missing{0};  // samples missing after head, not yet in `gaps`
  std::atomic<std::uint64_t> dropped{0}, interrupted{0};  // in all: no room, no stream
  void push(const float* v, std::size_t n) {
    const auto h = head.load(std::memory_order_relaxed);
    const auto lost = missing.load(std::memory_order_relaxed);
    const auto g = gapHead.load(std::memory_order_relaxed);
    if (h - tail.load(std::memory_order_acquire) + n > buf.size() ||
        (lost > 0 && g - gapTail.load(std::memory_order_acquire) == gaps.size())) {
      dropped.fetch_add(n, std::memory_order_relaxed);
      missing.store(lost + n, std::memory_order_release);
      return;
    }
    if (lost > 0) {  // the gap first: a reader that sees what follows it sees the gap
      gaps[g % gaps.size()] = {h, lost};
      gapHead.store(g + 1, std::memory_order_release);
      missing.store(0, std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < n; ++i) buf[(h + i) % buf.size()] = v[i];
    head.store(h + n, std::memory_order_release);
  }
  void interrupt(std::uint64_t n) {
    interrupted.fetch_add(n, std::memory_order_relaxed);
    missing.fetch_add(n, std::memory_order_release);
  }
};

// ARMED's buffer of one source: the last seconds of its input, written by the audio thread
// only, and its level every 10 ms (for where the sound starts).
struct AudioTape::PreBuffer {
  PreBuffer(int ch, unsigned r, double length)
      : channels(ch),
        rate(r),
        frames(static_cast<std::size_t>(std::ceil(length * r))),
        buf(frames * static_cast<std::size_t>(ch), 0.0f),
        slotFrames(std::max<std::size_t>(1, r / 100)),
        slots(frames / slotFrames + 2),
        level(std::make_unique<std::atomic<float>[]>(slots)) {
    for (std::size_t i = 0; i < slots; ++i) level[i].store(0);
  }
  int channels;
  unsigned rate;
  std::size_t frames;       // room, in frames
  std::vector<float> buf;   // interleaved, frame g at g % frames
  std::size_t slotFrames, slots;
  std::unique_ptr<std::atomic<float>[]> level;  // the peak of frames g .. by g / slotFrames % slots
  std::atomic<std::uint64_t> head{0};           // frames written so far
  std::atomic<double> headWall{0};              // steady-clock time the frame at head was heard
  double seconds = 0;                           // what it was made for (room = this)
};
// What of a PreBuffer a reader may take: the frames this far behind its head (the rest of its
// room is time for the writer thread to copy them before the audio thread comes round).
constexpr double kPreMargin = 10.0;

struct AudioTape::Writer {
  std::string track;
  std::filesystem::path path;
  int channels = 1;
  unsigned rate = 48000;
  std::atomic<double> firstPos{NAN};  // the tape time of its first sample (the audio thread)
  Ring ring;
  // The audio thread's: where its first block was on the tape, the frames since then (at the
  // file's rate), and when its last block ended.
  double tapeFrom = 0, lastWall = 0;
  std::uint64_t taken = 0;
  // The stream's rate changed: read between its frames, so the file keeps its own rate.
  double between = 0;
  std::array<float, 2> before{};
  std::atomic<bool> rateChanged{false};
  std::FILE* file = nullptr;          // the writer thread's
  std::uint64_t written = 0;          // samples
  std::string error;                  // the writer thread's: what went wrong with the file
  std::atomic<bool> closing{false};
  std::uint64_t closeAfter = 0;       // blocks: the audio thread has left it by then
  double closeBy = 0;                 // ... or the stream has stopped
  std::atomic<bool> done{false};
  // ARMED: what was caught before the start goes first. The audio thread says which frames of
  // `pre` (preFrom..preTo) when it first sees the recording; the writer thread copies them.
  std::shared_ptr<PreBuffer> pre;
  double caughtFrom = NAN;
  std::uint64_t preFrom = 0, preTo = 0;
  std::atomic<bool> preReady{false};
  bool preDone = false;  // the writer thread's
  explicit Writer(std::size_t ringSize) : ring(ringSize) {}
};

AudioTape::AudioTape() : thread_([this](std::stop_token stop) { writerLoop(stop); }) {}

AudioTape::~AudioTape() {
  stop();
  thread_.request_stop();  // wakes its wait
  thread_.join();
  delete sources_.exchange(nullptr);
  delete clickMap_.exchange(nullptr);
  delete playback_.exchange(nullptr);
  delete recording_.exchange(nullptr);
}

template <class T>
void AudioTape::publish(std::atomic<T*>& slot, std::unique_ptr<T> next, std::vector<Retired<T>>& retired) {
  std::unique_ptr<T> old(slot.exchange(next.release(), std::memory_order_acq_rel));
  if (old) retired.push_back({std::move(old), blocks_.load(std::memory_order_acquire) + 2, now_.load()() + 1.0});
}

namespace {
int channelsOf(const AudioTape::Source& src) {
  return src.instrumentsPair >= 0 ? 2 : std::clamp(static_cast<int>(src.inputs.size()), 1, 2);
}
}  // namespace

void AudioTape::setSources(std::vector<Source> sources) {
  std::lock_guard lock(mutex_);
  if (sources == sourceList_) return;
  sourceList_ = std::move(sources);
  publishSources();
}

void AudioTape::setArmed(std::vector<std::string> tracks, double seconds) {
  std::lock_guard lock(mutex_);
  const auto rate = rate_.load(std::memory_order_relaxed);
  if (tracks.empty()) seconds = 0;
  if (tracks == armedTracks_ && seconds == armedSeconds_ && rate == armedRate_) return;
  armedTracks_ = std::move(tracks);
  armedSeconds_ = seconds;
  armedRate_ = rate;
  publishSources();
}

void AudioTape::publishSources() {
  // An ARMED track's buffer is kept while it fits (the same channels, rate and seconds), so
  // what it caught survives other tracks coming and going.
  std::map<std::string, std::shared_ptr<PreBuffer>> keep;
  const auto rate = rate_.load(std::memory_order_relaxed);
  const double room = armedSeconds_ + kPreMargin;
  auto next = std::make_unique<Sources>();
  next->peaks = std::make_unique<std::atomic<float>[]>(sourceList_.size());
  for (const auto& src : sourceList_) {
    next->peaks[next->pre.size()].store(0);
    std::shared_ptr<PreBuffer> pre;
    if (armedSeconds_ > 0 && std::ranges::contains(armedTracks_, src.track)) {
      const int ch = channelsOf(src);
      if (auto it = preBuffers_.find(src.track);
          it != preBuffers_.end() && it->second->channels == ch && it->second->rate == rate && it->second->seconds == room)
        pre = it->second;
      else {
        pre = std::make_shared<PreBuffer>(ch, rate, room);
        pre->seconds = room;
      }
      keep[src.track] = pre;
    }
    next->pre.push_back(std::move(pre));
  }
  preBuffers_ = std::move(keep);
  next->list = sourceList_;
  publish(sources_, std::move(next), retiredSources_);
}

std::vector<std::pair<double, double>> AudioTape::armedSound(const std::vector<std::string>& tracks, double since) const {
  std::vector<std::pair<double, double>> spans;
  std::lock_guard lock(mutex_);
  for (const auto& track : tracks) {
    auto it = preBuffers_.find(track);
    if (it == preBuffers_.end()) continue;
    const auto& p = *it->second;
    const auto head = p.head.load(std::memory_order_acquire);
    const double wall = p.headWall.load(std::memory_order_relaxed);
    const auto keep = static_cast<std::uint64_t>((p.seconds - kPreMargin) * p.rate);
    const std::uint64_t first = head > keep ? head - keep : 0;
    const double slot = static_cast<double>(p.slotFrames) / p.rate;
    bool loud = false;
    for (std::uint64_t g = first - first % p.slotFrames; g < head; g += p.slotFrames) {
      const double at = wall - static_cast<double>(head - g) / p.rate;
      if (at + slot < since) continue;
      const bool over = p.level[(g / p.slotFrames) % p.slots].load(std::memory_order_relaxed) >= kArmedThreshold;
      if (over && loud) spans.back().second = at + slot;
      else if (over) spans.emplace_back(std::max(at, since), at + slot);
      loud = over;
    }
  }
  return spans;
}

void AudioTape::setFolder(std::filesystem::path folder) {
  std::lock_guard lock(mutex_);
  folder_ = std::move(folder);
}

void AudioTape::setClock(bool playing, double position, double wall) {
  clockPos_.store(position, std::memory_order_relaxed);
  clockWall_.store(wall, std::memory_order_relaxed);
  playing_.store(playing, std::memory_order_relaxed);
  clockSeq_.fetch_add(1, std::memory_order_release);
}

void AudioTape::setPlayback(std::vector<Clip> clips, int pair, std::vector<std::string> meters) {
  std::lock_guard lock(mutex_);
  auto next = std::make_unique<Playback>();
  next->clips = std::move(clips);
  next->pair = pair;
  next->meters = std::make_unique<std::atomic<float>[]>(meters.size());
  for (std::size_t i = 0; i < meters.size(); ++i) next->meters[i].store(0);
  next->meterNames = std::move(meters);
  for (auto& c : next->clips)
    if (c.meter >= static_cast<int>(next->meterNames.size())) c.meter = -1;
  publish(playback_, std::move(next), retiredPlayback_);
}

float AudioTape::takePlayLevel(const std::string& meter) {
  const auto* p = playback_.load(std::memory_order_acquire);  // freed only by this thread (idle)
  if (!p) return 0;
  for (std::size_t i = 0; i < p->meterNames.size(); ++i)
    if (p->meterNames[i] == meter) return p->meters[i].exchange(0, std::memory_order_relaxed);
  return 0;
}

void AudioTape::setStream(unsigned rate, double latency) {
  if (rate > 0) rate_.store(rate, std::memory_order_relaxed);
  latency_.store(std::max(0.0, latency), std::memory_order_relaxed);
}

float AudioTape::takeLevel(const std::string& track) {
  // The snapshot can't go while this runs: only this (main) thread frees them, in idle().
  const auto* s = sources_.load(std::memory_order_acquire);
  if (!s) return 0;
  for (std::size_t i = 0; i < s->list.size(); ++i)
    if (s->list[i].track == track) return s->peaks[i].exchange(0, std::memory_order_relaxed);
  return 0;
}

std::vector<AudioTape::Finished> AudioTape::takeFinished() {
  std::lock_guard lock(mutex_);
  return std::exchange(finished_, {});
}

void AudioTape::idle() {
  std::lock_guard lock(mutex_);
  const auto blocks = blocks_.load(std::memory_order_acquire);
  const auto now = now_.load()();
  auto sweep = [&](auto& retired) {
    std::erase_if(retired, [&](const auto& r) { return blocks >= r.after || now >= r.until; });
  };
  sweep(retiredSources_);
  sweep(retiredPlayback_);
  sweep(retiredRecordings_);
  sweep(retiredClickMaps_);
  // Writers whose files are closed and that no recording points at any more.
  if (retiredRecordings_.empty()) {
    const auto* live = recording_.load(std::memory_order_acquire);
    std::erase_if(writers_, [&](const auto& w) {
      return w->done.load() && !(live && std::ranges::find(live->writers, w.get()) != live->writers.end());
    });
  }
}

void AudioTape::start(const std::vector<std::string>& tracks, double caughtFrom) {
  std::lock_guard lock(mutex_);
  if (folder_.empty()) return;
  const auto rate = rate_.load(std::memory_order_relaxed);
  auto rec = std::make_unique<Recording>();
  std::error_code ec;
  std::filesystem::create_directories(folder_, ec);
  for (std::size_t i = 0; i < sourceList_.size(); ++i) {
    const auto& src = sourceList_[i];
    if (std::ranges::find(tracks, src.track) == tracks.end()) continue;
    const int channels = channelsOf(src);
    // 20 s of room: the writer thread empties it every few milliseconds.
    auto w = std::make_unique<Writer>(static_cast<std::size_t>(rate) * 20 * static_cast<std::size_t>(channels));
    w->track = src.track;
    w->channels = channels;
    w->rate = rate;
    if (!std::isnan(caughtFrom))
      if (auto it = preBuffers_.find(src.track); it != preBuffers_.end() && it->second->channels == channels) {
        w->pre = it->second;
        w->caughtFrom = caughtFrom;
      }
    // A file name from the track's name, numbered past the ones there.
    std::string base;
    for (char c : src.name.empty() ? src.track : src.name)
      base += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
    for (int n = 1;; ++n) {
      auto p = folder_ / (base + "-" + std::to_string(n) + ".wav");
      const bool taken = std::filesystem::exists(p, ec) ||
                         std::ranges::any_of(writers_, [&](const auto& o) { return o->path == p; });
      if (!taken) {
        w->path = std::move(p);
        break;
      }
    }
    Recording::Input input;
    if (src.instrumentsPair >= 0) input = {src.instrumentsPair, src.instrumentsPair + 1, true};
    else if (!src.inputs.empty()) input = {src.inputs[0], src.inputs.size() > 1 ? src.inputs[1] : -1, false};
    rec->writers.push_back(w.get());
    rec->input.push_back(input);
    writers_.push_back(std::move(w));
  }
  if (rec->writers.empty()) return;
  rec->seq = clockSeq_.load(std::memory_order_acquire);
  // One recording at a time: one still going is finished here (its files closed properly),
  // and what it wrote comes with the next stop().
  if (std::unique_ptr<Recording> old(recording_.exchange(nullptr, std::memory_order_acq_rel)); old) finish(std::move(old), unclaimed_);
  publish(recording_, std::move(rec), retiredRecordings_);
  wake_.notify_all();
}

std::vector<AudioTape::Written> AudioTape::stop() {
  std::lock_guard lock(mutex_);
  std::vector<Written> out = std::exchange(unclaimed_, {});
  std::unique_ptr<Recording> rec(recording_.exchange(nullptr, std::memory_order_acq_rel));
  if (rec) finish(std::move(rec), out);
  return out;
}

// The recording's files close once the audio thread is past it. Under mutex_.
void AudioTape::finish(std::unique_ptr<Recording> rec, std::vector<Written>& out) {
  const auto blocks = blocks_.load(std::memory_order_acquire);
  // Input arrives half the stream's latency late (the other half is the way out, which the
  // playback is ahead by): the take is shifted back by it.
  const double inLatency = latency_.load(std::memory_order_relaxed) / 2;
  for (auto* w : rec->writers) {
    const double first = w->firstPos.load(std::memory_order_acquire);
    // No block came since it started (the stream is closed): no take; the writer removes the file.
    if (!std::isnan(first)) out.push_back({w->track, w->path.filename().string(), first - inLatency});
    w->closeAfter = blocks + 2;
    w->closeBy = now_.load()() + 1.0;
    w->closing.store(true, std::memory_order_release);
  }
  retiredRecordings_.push_back({std::move(rec), blocks + 2, now_.load()() + 1.0});
  wake_.notify_all();
}

// Writes what the audio thread has handed `w` so far (ARMED's caught seconds first); closes the
// file once the audio thread has left it (`leaving`: the tape is going away, close it now).
// Writer thread only. Returns whether it's done.
bool AudioTape::serviceWriter(Writer& w, std::vector<float>& chunk, bool leaving) {
  auto fail = [&](std::string why) {
    if (w.error.empty()) w.error = std::format("{}: {}", w.path.filename().string(), why);
  };
  if (!w.file && w.error.empty()) {
    w.file = std::fopen(w.path.string().c_str(), "wb");
    if (!w.file) fail(std::format("cannot write it ({})", std::strerror(errno)));
    else if (!writeHeader(w.file, w.channels, w.rate, 0)) fail("cannot write it (disk full?)");
  }
  const bool left = leaving || (w.closing.load(std::memory_order_acquire) &&
                                (blocks_.load(std::memory_order_acquire) >= w.closeAfter || now_.load()() >= w.closeBy));
  auto put = [&](const float* v, std::size_t n) {
    if (w.file && std::fwrite(v, 4, n, w.file) != n) fail("cannot write it (disk full?)");
    w.written += n;
  };
  if (w.pre && !w.preDone) {
    // ARMED's caught seconds come first; until the audio thread has said which, nothing else
    // has been recorded either.
    if (w.preReady.load(std::memory_order_acquire)) {
      const auto& p = *w.pre;
      const auto ch = static_cast<std::size_t>(p.channels);
      for (std::uint64_t g = w.preFrom; g < w.preTo;) {
        const auto at = static_cast<std::size_t>(g % p.frames);
        const auto n = std::min<std::uint64_t>(w.preTo - g, p.frames - at);
        put(&p.buf[at * ch], static_cast<std::size_t>(n) * ch);
        g += n;
      }
      w.preDone = true;
    } else if (left) {
      w.preDone = true;  // it never got a block
    } else {
      return false;
    }
  }
  auto& r = w.ring;
  auto silence = [&](std::uint64_t samples) {
    std::ranges::fill(chunk, 0.0f);
    for (auto n = samples; n > 0;) {
      const auto k = std::min<std::uint64_t>(n, chunk.size());
      put(chunk.data(), static_cast<std::size_t>(k));
      n -= k;
    }
  };
  for (;;) {
    const auto tail = r.tail.load(std::memory_order_relaxed);
    auto n = std::min(r.head.load(std::memory_order_acquire) - tail, chunk.size());
    // What is missing: silence in its place, so what follows stays in time.
    if (const auto g = r.gapTail.load(std::memory_order_relaxed); g != r.gapHead.load(std::memory_order_acquire)) {
      const auto gap = r.gaps[g % r.gaps.size()];
      if (gap.at == tail) {
        silence(gap.samples);
        r.gapTail.store(g + 1, std::memory_order_release);
        continue;
      }
      n = std::min(n, gap.at - tail);
    }
    if (n == 0) break;
    for (std::size_t i = 0; i < n; ++i) chunk[i] = r.buf[(tail + i) % r.buf.size()];
    r.tail.store(tail + n, std::memory_order_release);
    put(chunk.data(), n);
  }
  if (!left || r.head.load(std::memory_order_acquire) != r.tail.load()) return false;
  silence(r.missing.exchange(0, std::memory_order_acq_rel));  // missing up to the end
  if (w.file) {
    const auto bytes = w.written * 4;
    bool ok = (bytes & 1) == 0 || std::fputc(0, w.file) != EOF;
    ok = writeHeader(w.file, w.channels, w.rate, bytes) && ok;
    ok = std::fclose(w.file) == 0 && ok;
    w.file = nullptr;
    if (!ok) fail("cannot write it (disk full?)");
    if (std::isnan(w.firstPos.load(std::memory_order_acquire))) {
      std::error_code ec;
      std::filesystem::remove(w.path, ec);
      fail("nothing recorded, no sound came in");
    }
  }
  // Written, but not as it was played: the user is told.
  if (w.error.empty()) {
    const auto seconds = [&](const std::atomic<std::uint64_t>& samples) {
      return static_cast<double>(samples.load(std::memory_order_relaxed)) / w.channels / w.rate;
    };
    if (const auto lost = seconds(r.interrupted); lost > 0) fail(std::format("{:.1f} s of silence where the audio stream was interrupted", lost));
    else if (const auto slow = seconds(r.dropped); slow > 0) fail(std::format("{:.1f} s of silence where the disk was too slow", slow));
    else if (w.rateChanged.load(std::memory_order_relaxed)) fail("the audio interface changed its sample rate while recording");
  }
  return true;
}

void AudioTape::writerLoop(std::stop_token stop) {
  std::vector<float> chunk(1 << 14);
  std::unique_lock lock(mutex_);
  for (bool leaving = false;;) {
    if (!stop.stop_requested()) wake_.wait_for(lock, stop, std::chrono::milliseconds(20), [] { return false; });
    leaving = stop.stop_requested();
    // The files are written without the lock (start() and stop() don't wait on the disk);
    // a writer is only freed (idle()) once this thread has marked it done.
    std::vector<Writer*> open;
    for (auto& w : writers_)
      if (!w->done.load()) open.push_back(w.get());
    lock.unlock();
    std::vector<Finished> closed;
    for (auto* w : open)
      if (serviceWriter(*w, chunk, leaving)) {
        closed.push_back({w->path, w->error});
        w->done = true;
      }
    lock.lock();
    for (auto& f : closed) finished_.push_back(std::move(f));
    if (leaving) break;  // everything handed over is in its file, and closed
  }
}

// Where the tape is: counted in samples, set again when the tape says something changed or
// when the two clocks drift apart by more than a block and 25 ms.
void AudioTape::followClock(bool playing, double dur) {
  if (const auto seq = clockSeq_.load(std::memory_order_acquire); seq != seenSeq_ || playing) {
    const double wallPos = clockPos_.load(std::memory_order_relaxed) +
                           (playing ? now_.load()() - clockWall_.load(std::memory_order_relaxed) : 0.0);
    if (seq != seenSeq_ || std::fabs(wallPos - audioPos_) > 0.025 + dur) audioPos_ = wallPos;
    seenSeq_ = seq;
  }
}

// A writer's first block, at `pos` on the tape.
void AudioTape::beginWriter(Writer& w, const Block& b, double pos) {
  // Its first block: with what ARMED caught since `caughtFrom` before it (what the
  // buffer still holds of that), so the file starts back then. Only a buffer still being
  // filled (up to this block) holds what was just b.heard.
  std::uint64_t caught = 0, preHead = 0;
  if (const auto* pre = w.pre.get(); pre && !std::isnan(w.caughtFrom) &&
                                           std::fabs(pre->headWall.load(std::memory_order_relaxed) - b.heard) < 2 * b.dur + 0.05) {
    preHead = pre->head.load(std::memory_order_relaxed);
    const auto want = static_cast<std::uint64_t>(std::max(0.0, (b.heard - w.caughtFrom) * b.rate));
    const auto keep = static_cast<std::uint64_t>((pre->seconds - kPreMargin) * pre->rate);
    caught = std::min({want, keep, preHead});
  }
  w.preFrom = preHead - caught;
  w.preTo = preHead;
  w.preReady.store(true, std::memory_order_release);
  w.tapeFrom = pos;
  w.firstPos.store(pos - static_cast<double>(caught) / b.rate, std::memory_order_release);
}

// Records a block: ARMED's buffers still hold what came before it.
void AudioTape::record(const Recording& rec, const Block& b, double pos) {
  for (std::size_t w = 0; w < rec.writers.size(); ++w) {
    const auto& input = rec.input[w];
    const float* buf = input.fromOutput ? b.out : b.in;
    const int stride = input.fromOutput ? b.channels : b.inChannels;
    if (!buf || input.a < 0 || input.a >= stride || input.b >= stride) continue;  // not in this stream
    auto* writer = rec.writers[w];
    if (std::isnan(writer->firstPos.load(std::memory_order_relaxed))) beginWriter(*writer, b, pos);
    // Nothing came for a while (the stream stopped and opened again, the input was gone, the
    // computer hung): that much is missing. Blocks a little late are only late, and the tape's
    // small steps to follow the clock are no gap.
    const auto ch = static_cast<std::size_t>(writer->channels);
    const double wall = now_.load()();
    if (writer->taken > 0 && wall - writer->lastWall > std::max(0.05, 5 * b.dur))
      if (const double missing = pos - writer->tapeFrom - static_cast<double>(writer->taken) / writer->rate; missing > 0.025) {
        const auto lost = static_cast<std::uint64_t>(std::llround(missing * writer->rate));
        writer->ring.interrupt(lost * ch);
        writer->taken += lost;
      }
    writer->lastWall = wall;
    const double step = b.rate / writer->rate;  // 1, unless the stream's rate changed
    if (step != 1) writer->rateChanged.store(true, std::memory_order_relaxed);
    for (int f = 0; f < b.frames; ++f) {
      std::array<float, 2> frame{buf[f * stride + input.a], 0};
      frame[1] = input.b >= 0 ? buf[f * stride + input.b] : frame[0];
      if (step == 1) {
        writer->ring.push(frame.data(), ch);
        ++writer->taken;
        continue;
      }
      for (; writer->between < 1; writer->between += step) {
        const auto t = static_cast<float>(writer->between);
        const std::array<float, 2> v{std::lerp(writer->before[0], frame[0], t), std::lerp(writer->before[1], frame[1], t)};
        writer->ring.push(v.data(), ch);
        ++writer->taken;
      }
      writer->between -= 1;
      writer->before = frame;
    }
  }
}

// The sources' meters, and what ARMED keeps of them.
void AudioTape::meterSources(const Sources& src, const Block& block) {
  for (std::size_t s = 0; s < src.list.size(); ++s) {
    const auto& source = src.list[s];
    const bool instruments = source.instrumentsPair >= 0;
    if (!instruments && source.inputs.empty()) continue;
    const float* buf = instruments ? block.out : block.in;
    const int stride = instruments ? block.channels : block.inChannels;
    const int a = instruments ? source.instrumentsPair : source.inputs[0];
    const int b = instruments ? a + 1 : source.inputs.size() > 1 ? source.inputs[1] : -1;
    if (!buf || a < 0 || a >= stride || b >= stride) continue;
    float peak = 0;
    for (int f = 0; f < block.frames; ++f) {
      peak = std::max(peak, std::fabs(buf[f * stride + a]));
      if (b >= 0) peak = std::max(peak, std::fabs(buf[f * stride + b]));
    }
    if (peak > src.peaks[s].load(std::memory_order_relaxed)) src.peaks[s].store(peak, std::memory_order_relaxed);
    if (s < src.pre.size() && src.pre[s]) keepArmed(*src.pre[s], buf, stride, a, b, block);
  }
}

void AudioTape::keepArmed(PreBuffer& pre, const float* buf, int stride, int a, int b, const Block& block) {
  const std::uint64_t preHead = pre.head.load(std::memory_order_relaxed);
  const auto ch = static_cast<std::size_t>(pre.channels);
  for (int f = 0; f < block.frames; ++f) {
    const std::uint64_t g = preHead + static_cast<std::uint64_t>(f);
    const auto at = static_cast<std::size_t>(g % pre.frames) * ch;
    const float l = buf[f * stride + a];
    const float r = b >= 0 ? buf[f * stride + b] : l;
    pre.buf[at] = l;
    if (ch == 2) pre.buf[at + 1] = r;
    auto& slot = pre.level[(g / pre.slotFrames) % pre.slots];
    const float v = std::max(std::fabs(l), std::fabs(r));
    if (g % pre.slotFrames == 0) slot.store(v, std::memory_order_relaxed);
    else if (v > slot.load(std::memory_order_relaxed)) slot.store(v, std::memory_order_relaxed);
  }
  pre.headWall.store(block.heard + block.dur, std::memory_order_relaxed);
  pre.head.store(preHead + static_cast<std::uint64_t>(block.frames), std::memory_order_release);
}

// One clip into `mix` (`n` frames from tape time `from`), with its gains' ramp and its meter.
void AudioTape::mixClip(const Playback& pb, const Clip& clip, double from, int n, double rate) {
  if (!clip.sound || clip.to <= from || clip.from >= from + n / rate) return;
  const float ramp = 1.0f - std::exp(-1.0f / (0.01f * static_cast<float>(rate)));  // about 10 ms
  float* mix = mix_.get();
  const auto& snd = *clip.sound;
  const bool ramped = clip.meter >= 0 && clip.meter < kRamped;
  float gl = clip.left, gr = clip.right;
  if (ramped && gainSet_[clip.meter]) {
    gl = gain_[clip.meter][0];
    gr = gain_[clip.meter][1];
  }
  float peak = 0;
  for (int f = 0; f < n; ++f) {
    const double t = from + f / rate;
    if (t < clip.from || t >= clip.to) continue;
    float sl = 0, sr = 0;
    if (!frameAt(snd, t - clip.fileStart, rate, sl, sr)) continue;
    gl += (clip.left - gl) * ramp;
    gr += (clip.right - gr) * ramp;
    const float env = fadeAt(clip, t);  // no clicks at the piece's ends
    const float l = sl * gl * env, r = sr * gr * env;
    mix[2 * f] += l;
    mix[2 * f + 1] += r;
    peak = std::max({peak, std::fabs(l), std::fabs(r)});
  }
  if (ramped) {
    gain_[clip.meter] = {gl, gr};
    gainSet_[clip.meter] = true;
  }
  if (clip.meter >= 0 && peak > pb.meters[clip.meter].load(std::memory_order_relaxed))
    pb.meters[clip.meter].store(peak, std::memory_order_relaxed);
}

// The tape's audio, ahead by the way out (half the latency) so it's heard where the tape is.
// Mixed on its own first (for its master level), then into the pair.
void AudioTape::play(const Playback& pb, const Block& b, double at) {
  if (pb.pair < 0 || pb.pair + 1 >= b.channels) return;
  for (int start = 0; start < b.frames; start += kMixFrames) {
    const int n = std::min(kMixFrames, b.frames - start);
    float* mix = mix_.get();
    std::fill(mix, mix + 2 * n, 0.0f);
    for (const auto& clip : pb.clips) mixClip(pb, clip, at + start / b.rate, n, b.rate);
    float master = 0;
    for (int f = 0; f < n; ++f) {
      b.out[(start + f) * b.channels + pb.pair] += mix[2 * f];
      b.out[(start + f) * b.channels + pb.pair + 1] += mix[2 * f + 1];
      master = std::max({master, std::fabs(mix[2 * f]), std::fabs(mix[2 * f + 1])});
    }
    if (master > masterPeak_.load(std::memory_order_relaxed)) masterPeak_.store(master, std::memory_order_relaxed);
  }
}

void AudioTape::process(const float* in, int inChannels, float* out, int channels, int frames) {
  const double rate = rate_.load(std::memory_order_relaxed);
  const double dur = frames / rate;
  const bool playing = playing_.load(std::memory_order_relaxed);
  followClock(playing, dur);
  const double pos = audioPos_;
  const double late = latency_.load(std::memory_order_relaxed) / 2;  // each way
  // When the first frame was heard: the block came in over the last `dur`, and the input is late.
  const Block block{in, inChannels, out, channels, frames, rate, dur, now_.load()() - late - dur};

  // Inputs: meters always, the ring buffers while recording. Recording first: ARMED's buffers
  // still hold what came before this block.
  const auto* src = sources_.load(std::memory_order_acquire);
  const auto* rec = playing ? recording_.load(std::memory_order_acquire) : nullptr;
  if (rec && seenSeq_ >= rec->seq) record(*rec, block, pos);  // else started after a clock change this block hasn't seen
  if (src) meterSources(*src, block);
  if (const auto* pb = playback_.load(std::memory_order_acquire); pb && playing) play(*pb, block, pos + late);

  // The click, after the inputs were taken: never recorded. Heard where the tape is (ahead by
  // the way out, as the tape's audio).
  if (playing && clickOn_.load(std::memory_order_relaxed)) {
    mixClick(pos + late, out, channels, frames, rate);
    previewPos_ = 0;
  } else if (!playing && clickPreview_.load(std::memory_order_relaxed)) {  // listening: its own clock, from beat 1
    if (previewPos_ == 0) clickRunning_ = false;
    mixClick(previewPos_, out, channels, frames, rate);
    previewPos_ += dur;
  } else {
    clickRunning_ = false;
    previewPos_ = 0;
  }

  if (playing) audioPos_ += dur;
  blocks_.fetch_add(1, std::memory_order_release);
}

void AudioTape::setClick(const Click& c) {
  if (c.sections != clickPublished_ || !clickMap_.load(std::memory_order_acquire)) {
    auto map = std::make_unique<ClickMap>();
    map->sections = c.sections.empty() ? std::vector<ClickSection>{ClickSection{}} : c.sections;
    for (auto& sec : map->sections) sec.beatSeconds = std::max(0.02, sec.beatSeconds), sec.beats = std::max(1, sec.beats);
    clickPublished_ = c.sections;
    publish(clickMap_, std::move(map), retiredClickMaps_);
  }
  clickGain_.store(c.gain, std::memory_order_relaxed);
  clickPair_.store(c.pair, std::memory_order_relaxed);
  clickSound1_.store(c.sound1, std::memory_order_relaxed);
  clickSound2_.store(c.sound2, std::memory_order_relaxed);
  clickPreview_.store(c.preview, std::memory_order_relaxed);
  clickOn_.store(c.on, std::memory_order_relaxed);
}

void AudioTape::mixClick(double at, float* out, int channels, int frames, double rate) {
  const int pair = clickPair_.load(std::memory_order_relaxed);
  if (!out || pair < 0 || pair + 1 >= channels) return;
  const auto* map = clickMap_.load(std::memory_order_acquire);
  if (!map || map->sections.empty()) return;
  const auto& secs = map->sections;
  const float gain = clickGain_.load(std::memory_order_relaxed);
  auto sectionAt = [&](double t) -> const ClickSection& {
    std::size_t i = 0;
    while (i + 1 < secs.size() && secs[i + 1].start <= t + 1e-9) ++i;
    return secs[i];
  };
  auto beatAt = [&](double t) {
    const auto& s = sectionAt(t);
    return s.firstBeat + static_cast<long>(std::floor((t - s.start) / s.beatSeconds + 1e-9));
  };
  // Starting (or after a jump): the beat just before where the tape started, so a start
  // exactly on a beat ticks. Not just before `at`: by the first block the tape has moved on,
  // and the click runs ahead by the way out, so beat 1 would count as already past.
  if (!clickRunning_ || std::abs(static_cast<double>(beatAt(at) - lastBeat_)) > 2) {
    const double started = clockPos_.load(std::memory_order_relaxed);
    const double from = at - started >= 0 && at - started < kClickCatchUp ? started : at;
    lastBeat_ = beatAt(from - 0.5 / rate);
    clickRunning_ = true;
  }
  for (int f = 0; f < frames; ++f) {
    const double t = at + f / rate;
    if (const long b = beatAt(t); b != lastBeat_) {
      lastBeat_ = b;
      const auto& s = sectionAt(t);
      const long rel = b - s.firstBeat;
      const bool one = ((rel % s.beats) + s.beats) % s.beats == 0;
      tickT_ = 0;
      tickSound_ = (one ? clickSound1_ : clickSound2_).load(std::memory_order_relaxed);
      tickAmp_ = one ? 1.0f : 0.7f;
    }
    if (tickT_ < 0) continue;
    const float v = gain * tickAmp_ * clickSample(tickSound_, tickT_);
    out[f * channels + pair] += v;
    out[f * channels + pair + 1] += v;
    tickT_ += 1.0 / rate;
    if (tickT_ > kClickLength) tickT_ = -1;
  }
}

std::span<const char* const> clickSoundNames() {
  static constexpr const char* kNames[] = {"High click", "Low click", "Wood block", "Low wood block",
                                           "Cowbell",    "Rim",       "Hi-hat",     "Beep"};
  return kNames;
}

namespace {

// Noise without state (the audio thread may call this anywhere): a hash of the sample number.
float noiseAt(double t) {
  auto x = static_cast<std::uint32_t>(static_cast<std::int64_t>(t * 48000.0));
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return static_cast<float>(x) / 2147483648.0f - 1.0f;
}

}  // namespace

float clickSample(int sound, double t) {
  if (t < 0 || t > kClickLength) return 0;
  constexpr double tau = 2.0 * std::numbers::pi;
  const double attack = std::min(1.0, t / 0.0005);  // no click at the click's start
  double v = 0;
  switch (sound) {
    case 0: v = std::sin(tau * 1600 * t) * std::exp(-t / 0.008); break;
    case 1: v = std::sin(tau * 1000 * t) * std::exp(-t / 0.008); break;
    case 2: v = (std::sin(tau * 1250 * t) + 0.45 * std::sin(tau * 1910 * t)) * 0.75 * std::exp(-t / 0.014); break;
    case 3: v = (std::sin(tau * 820 * t) + 0.45 * std::sin(tau * 1290 * t)) * 0.75 * std::exp(-t / 0.018); break;
    case 4: {  // two square-ish partials, a bell's ring
      const double a = std::tanh(4 * std::sin(tau * 540 * t)), b = std::tanh(4 * std::sin(tau * 800 * t));
      v = (a + b) * 0.3 * (std::exp(-t / 0.012) * 0.6 + std::exp(-t / 0.07) * 0.4);
      break;
    }
    case 5: v = (0.6 * noiseAt(t) * std::exp(-t / 0.003) + 0.7 * std::sin(tau * 1700 * t) * std::exp(-t / 0.009)); break;
    case 6: v = 0.7 * (noiseAt(t) - noiseAt(t - 1.0 / 48000.0)) * 0.5 * std::exp(-t / 0.02); break;  // bright noise
    case 7: v = std::sin(tau * 880 * t) * std::clamp((0.06 - t) / 0.004, 0.0, 1.0); break;          // 60 ms
    default: v = std::sin(tau * 1000 * t) * std::exp(-t / 0.008); break;
  }
  return static_cast<float>(v * attack);
}

std::pair<float, float> trackGains(double volumeDb, double pan, int channels, double masterDb) {
  const double gain = platform::faderGain(masterDb) * platform::faderGain(volumeDb);
  pan = std::clamp(pan, -1.0, 1.0);
  double l = 1, r = 1;
  if (channels == 1) {
    const double angle = (pan + 1.0) * std::numbers::pi / 4.0;
    l = std::cos(angle) * std::numbers::sqrt2;
    r = std::sin(angle) * std::numbers::sqrt2;
  } else {
    l = pan > 0 ? 1.0 - pan : 1.0;
    r = pan < 0 ? 1.0 + pan : 1.0;
  }
  return {static_cast<float>(gain * l), static_cast<float>(gain * r)};
}

Sound render(const std::vector<AudioTape::Clip>& clips, unsigned rate, double from, double to, int channels) {
  Sound out;
  out.rate = rate;
  out.channels = channels == 1 ? 1 : 2;
  const auto frames = static_cast<std::size_t>(std::max(0.0, std::ceil((to - from) * rate)));
  out.samples.assign(frames * static_cast<std::size_t>(out.channels), 0.0f);
  for (const auto& clip : clips) {
    if (!clip.sound || clip.to <= from || clip.from >= to) continue;
    const auto& snd = *clip.sound;
    const auto first = static_cast<std::size_t>(std::max(0.0, std::floor((clip.from - from) * rate)));
    const auto last = std::min(frames, static_cast<std::size_t>(std::ceil((clip.to - from) * rate)) + 1);
    for (std::size_t f = first; f < last; ++f) {
      const double t = from + static_cast<double>(f) / rate;
      if (t < clip.from || t >= clip.to) continue;
      float sl = 0, sr = 0;
      if (!frameAt(snd, t - clip.fileStart, rate, sl, sr)) continue;
      const float env = AudioTape::fadeAt(clip, t);
      const float l = sl * clip.left * env, r = sr * clip.right * env;
      if (out.channels == 1) {
        out.samples[f] += (l + r) / 2;
      } else {
        out.samples[2 * f] += l;
        out.samples[2 * f + 1] += r;
      }
    }
  }
  return out;
}

}  // namespace tormix::audio
