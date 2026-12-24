#include "tormix/audio/rack.hpp"
#include "tormix/platform/levels.hpp"
#include "computer_block.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <thread>

namespace tormix::audio {

Rack::Rack() = default;

Rack::~Rack() {
  output_.close();
  parked_.clear();
  {
    std::lock_guard lock(sendMutex_);
    entries_.clear();
  }
  delete snapshot_.exchange(nullptr);
}

std::expected<void, std::string> Rack::open(const Output::Settings& settings) {
  close();
  // Room for the largest block a stream may hand over, on every output.
  play_.assign(8192u * 64u, 0.0f);
  auto r = output_.open(settings, [this](const float* in, int inChannels, float* out, int channels, int frames) {
    render(in, inChannels, out, channels, frames);
  });
  if (r) syncMixer();
  return r;
}

void Rack::close() {
  mixerRt_.store(nullptr, std::memory_order_release);
  output_.close();  // no block runs after this: what it used can go
  parked_.clear();
  if (mixer_) mixer_->hostedByRack = false;
  mixer_.reset();
  mixerGen_ = ~0u;
}

std::optional<std::uint64_t> Rack::waitBlocks() {
  if (!output_.hasStream()) return std::nullopt;
  const auto seen = blocks_.load(std::memory_order_acquire);
  if (!output_.isOpen()) return seen + 2;  // its device went away: until close(), or two more blocks after all
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
  while (blocks_.load(std::memory_order_acquire) < seen + 2) {
    if (std::chrono::steady_clock::now() >= until) return seen + 2;  // the stream stalls
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return std::nullopt;
}

void Rack::syncMixer() {
  if (!output_.isOpen()) return;
  const unsigned gen = mixers::generation();
  if (gen == mixerGen_) return;
  mixerGen_ = gen;
  auto next = mixers::find(output_.device());
  if (next == mixer_) return;
  if (next && next->outputs() != output_.channels()) next.reset();  // not the device as it is now
  mixerRt_.store(nullptr, std::memory_order_release);
  if (mixer_) mixer_->hostedByRack = false;
  if (const auto after = waitBlocks()) parked_.push_back({.after = *after, .mixer = mixer_});  // a stalled block may still use it
  mixer_ = std::move(next);
  if (mixer_) {
    mixer_->hostedByRack = true;
    mixerRt_.store(mixer_.get(), std::memory_order_release);
  }
}

void Rack::render(const float* in, int inChannels, float* out, int channels, int frames) {
  const std::size_t n = static_cast<std::size_t>(channels) * static_cast<std::size_t>(frames);
  // With a mixer, what Tormix plays goes into its playback channels first.
  SoftMixer* mixer = mixerRt_.load(std::memory_order_acquire);
  if (n > play_.size()) mixer = nullptr;
  float* dst = mixer ? play_.data() : out;
  if (mixer) std::fill_n(dst, n, 0.0f);
  if (const auto* s = snapshot_.load(std::memory_order_acquire)) {
    const bool on = instrumentsOn_.load(std::memory_order_relaxed);
    for (const auto& [inst, pair] : s->list) {
      if (on) inst->process(dst, channels, frames, pair->load(std::memory_order_relaxed));
      else inst->skip();
    }
  }
  // The instruments' level: `dst` holds only their sum here (cleared first).
  if (const float g = gain_.load(std::memory_order_relaxed); g != 1.0f)
    for (std::size_t i = 0; i < n; ++i) dst[i] *= g;
  // The other programs' sound (Linux, computer_sound.hpp) on Play 1/2, with the instruments
  // there: the recorder takes it from there too, and the mixer mustn't add it again.
  if (auto& pc = detail::computerBlock; pc.data && pc.frames == static_cast<unsigned>(frames) && channels >= 2) {
    for (std::size_t i = 0; i < static_cast<std::size_t>(frames); ++i) {
      dst[i * static_cast<std::size_t>(channels)] += pc.data[i * 2];
      dst[i * static_cast<std::size_t>(channels) + 1] += pc.data[i * 2 + 1];
    }
    pc = {};
  }
  // The recorder: it takes the inputs and the instruments' sound, and plays the tape into `dst`.
  if (auto* tap = tap_.load(std::memory_order_acquire)) tap->process(in, inChannels, dst, channels, frames);
  if (mixer && !mixer->process(in, inChannels, dst, out, channels, frames)) std::copy_n(dst, n, out);
  blocks_.fetch_add(1, std::memory_order_release);
}

float Rack::gainOf(double db) { return db >= 0.0 ? 1.0f : static_cast<float>(platform::dbToGain(db)); }

void Rack::setLevelDb(double db) { gain_.store(gainOf(db), std::memory_order_relaxed); }

void Rack::setTap(AudioTape* tap) {
  if (tap_.exchange(tap, std::memory_order_acq_rel) == tap) return;
  // Until the audio thread is past the old one (the tape outlives the stream regardless).
  (void)waitBlocks();
}

void Rack::publish(std::unique_ptr<Entry> gone) {
  auto* next = new Snapshot;
  for (const auto& [id, e] : entries_) next->list.emplace_back(e->instrument.get(), &e->pair);
  std::unique_ptr<Snapshot> old(snapshot_.exchange(next, std::memory_order_acq_rel));
  // The audio thread may still be inside a block that started with the old snapshot: the old
  // one, and whatever left the list with it, go once it has finished one that started after
  // the exchange (two more blocks). A stream that stalls: they wait in parked_ (idle()).
  if (const auto after = waitBlocks()) parked_.push_back({.after = *after, .snapshot = std::move(old), .entry = std::move(gone)});
}

std::expected<void, std::string> Rack::add(const Spec& spec) {
  if (!output_.isOpen()) return std::unexpected("the audio output isn't open");
  auto inst = Instrument::load(spec.file, spec.classId, output_.rate(), static_cast<int>(output_.bufferFrames()));
  if (!inst) return std::unexpected(inst.error());
  // Its sound: what Tormix saved, else the preset chosen, else its first preset.
  std::error_code ec;
  std::expected<void, std::string> loaded{};
  std::filesystem::path preset;
  if (!spec.state.empty() && std::filesystem::exists(spec.state, ec)) {
    loaded = (*inst)->loadPreset(spec.state);
  } else if (!spec.preset.empty() && std::filesystem::exists(spec.preset, ec)) {
    loaded = (*inst)->loadPreset(spec.preset);
    preset = spec.preset;
  } else if (const auto presets = (*inst)->presets(); !presets.empty()) {
    loaded = (*inst)->loadPreset(presets.front());
    preset = presets.front();
  }
  // A preset that doesn't load still leaves a working (maybe silent) instrument.
  remove(spec.id);
  auto e = std::make_unique<Entry>();
  e->instrument = std::move(*inst);
  e->pair = spec.pair;
  if (loaded) e->preset = preset;
  {
    std::lock_guard lock(sendMutex_);
    entries_[spec.id] = std::move(e);
  }
  publish();
  if (!loaded) return std::unexpected(loaded.error());
  return {};
}

void Rack::remove(const std::string& id) {
  std::unique_ptr<Entry> gone;
  {
    std::lock_guard lock(sendMutex_);
    auto it = entries_.find(id);
    if (it == entries_.end()) return;
    gone = std::move(it->second);
    entries_.erase(it);
  }
  publish(std::move(gone));  // freed on the main thread once the audio thread no longer uses it
}

void Rack::setPair(const std::string& id, int pair) {
  if (auto it = entries_.find(id); it != entries_.end()) it->second->pair.store(pair, std::memory_order_relaxed);
}

bool Rack::has(const std::string& id) const { return entries_.contains(id); }

std::vector<std::string> Rack::ids() const {
  std::vector<std::string> out;
  for (const auto& [id, e] : entries_) out.push_back(id);
  return out;
}

std::filesystem::path Rack::loadedPreset(const std::string& id) const {
  auto it = entries_.find(id);
  return it == entries_.end() ? std::filesystem::path{} : it->second->preset;
}

Instrument* Rack::instrument(const std::string& id) {
  auto it = entries_.find(id);
  return it == entries_.end() ? nullptr : it->second->instrument.get();
}

const Instrument* Rack::instrument(const std::string& id) const {
  auto it = entries_.find(id);
  return it == entries_.end() ? nullptr : it->second->instrument.get();
}

std::expected<void, std::string> Rack::saveState(const std::string& id, const std::filesystem::path& file) {
  auto* inst = instrument(id);
  if (!inst) return std::unexpected(std::format("no instrument {}", id));
  return inst->savePreset(file);
}

void Rack::idle() {
  for (auto& [id, e] : entries_) e->instrument->idle();
  const auto blocks = blocks_.load(std::memory_order_acquire);
  std::erase_if(parked_, [&](const Parked& p) { return blocks >= p.after; });
}

void Rack::send(const std::string& id, std::span<const std::uint8_t> bytes) {
  std::lock_guard lock(sendMutex_);
  if (auto it = entries_.find(id); it != entries_.end()) it->second->instrument->send(bytes);
}

void Rack::panic() {
  std::lock_guard lock(sendMutex_);
  for (auto& [id, e] : entries_) e->instrument->panic();
}

}  // namespace tormix::audio
