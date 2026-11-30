#include "tormix/audio/instrument.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <format>
#include <vector>

#include "pluginterfaces/base/smartpointer.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "public.sdk/source/vst/vstpresetfile.h"

#include "tormix/audio/midi_queue.hpp"

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#else
#include <chrono>
#include <thread>
#endif

namespace tormix::audio {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

// What plug-ins see as their host.
class Host : public HostApplication {
 public:
  tresult PLUGIN_API getName(String128 name) override {
    return Steinberg::Vst::StringConvert::convert("Tormix", name) ? kResultTrue : kInternalError;
  }
};

Host& host() {
  static Host* h = [] {
    auto* p = new Host();  // lives as long as the process: plug-ins may keep it
    PluginContextFactory::instance().setPluginContext(p);
    return p;
  }();
  return *h;
}

constexpr ParamID kNoParam = 0xFFFFFFFF;
constexpr int kEvents = 512;     // per block
constexpr int kParams = 64;      // parameters changed per block

std::string lower(std::string_view s) {
  std::string out(s);
  for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

}  // namespace

struct Instrument::Impl {
  // Destroyed in reverse: the plug-in before its module.
  VST3::Hosting::Module::Ptr module;
  IPtr<PlugProvider> provider;
  IPtr<IComponent> component;
  IPtr<IEditController> controller;
  FUnknownPtr<IAudioProcessor> processor;
  std::string name, vendor;
  FUID classId;
  int maxFrames = 0;
  int outChannels = 0;
  bool active = false;

  HostProcessData data;
  EventList events{kEvents};
  ParameterChanges changes{kParams};
  ProcessContext context{};
  // MIDI controller -> parameter, per channel (IMidiMapping); kNoParam = not mapped.
  std::array<std::array<ParamID, kCountCtrlNumber>, 16> mapping{};

  MidiQueue<1024> queue;
  std::atomic<bool> panicRequested{false};
  std::atomic<std::uint64_t> dropped{0}, failed{0}, notes{0};
  std::atomic<float> peak{0.0f};
  // Audio thread only: notes it has started, per channel (to release on panic).
  std::array<std::bitset<128>, 16> held{};
  std::bitset<16> pedal{};

  void addEvent(Event e) {
    e.busIndex = 0;
    e.sampleOffset = 0;
    e.ppqPosition = 0;
    e.flags = Event::kIsLive;
    events.addEvent(e);
  }
  void noteOff(int ch, int pitch, float velocity) {
    Event e{};
    e.type = Event::kNoteOffEvent;
    e.noteOff = {static_cast<int16>(ch), static_cast<int16>(pitch), velocity, -1, 0.0f};
    addEvent(e);
    held[ch].reset(pitch);
  }
  void param(int ch, int ctrl, double value) {
    const ParamID id = mapping[ch][ctrl];
    if (id == kNoParam) return;
    int32 index = 0;
    if (auto* q = changes.addParameterData(id, index)) {
      int32 point = 0;
      q->addPoint(0, value, point);
    }
  }
  void take(const ShortMessage& m) {
    const int ch = m.status & 0x0F;
    switch (m.status & 0xF0) {
      case 0x90:
        if (m.data2 > 0) {
          Event e{};
          e.type = Event::kNoteOnEvent;
          e.noteOn = {static_cast<int16>(ch), static_cast<int16>(m.data1), 0.0f, m.data2 / 127.0f, 0, -1};
          addEvent(e);
          held[ch].set(m.data1);
          notes.fetch_add(1, std::memory_order_relaxed);
          break;
        }
        [[fallthrough]];
      case 0x80: noteOff(ch, m.data1, m.data2 / 127.0f); break;
      case 0xA0: {
        Event e{};
        e.type = Event::kPolyPressureEvent;
        e.polyPressure = {static_cast<int16>(ch), static_cast<int16>(m.data1), m.data2 / 127.0f, -1};
        addEvent(e);
        break;
      }
      case 0xB0:
        if (m.data1 == 64) pedal.set(ch, m.data2 >= 64);
        if (m.data1 == kCtrlAllNotesOff || m.data1 == kCtrlAllSoundsOff) {
          for (int p = 0; p < 128; ++p)
            if (held[ch].test(p)) noteOff(ch, p, 0.0f);
        }
        param(ch, m.data1, m.data2 / 127.0);
        break;
      case 0xD0: param(ch, kAfterTouch, m.data1 / 127.0); break;
      case 0xE0: param(ch, kPitchBend, ((m.data2 << 7) | m.data1) / 16383.0); break;
      default: break;  // program changes: later (sound lists, step 6)
    }
  }
};

Instrument::Instrument() : impl_(std::make_unique<Impl>()) {}

Instrument::~Instrument() {
  auto& d = *impl_;
  if (d.active) {
    d.processor->setProcessing(false);
    d.component->setActive(false);
  }
  d.data.unprepare();
  d.processor = nullptr;
  d.controller = nullptr;
  d.component = nullptr;
  d.provider = nullptr;
  d.module = nullptr;
}

std::expected<std::unique_ptr<Instrument>, std::string> Instrument::load(const std::filesystem::path& file,
                                                                         std::string_view classId, double rate,
                                                                         int maxFrames) {
  host();
  std::unique_ptr<Instrument> inst(new Instrument());
  auto& d = *inst->impl_;
  std::string error;
  d.module = VST3::Hosting::Module::create(file.string(), error);
  if (!d.module) return std::unexpected(std::format("can't load {}: {}", file.filename().string(), error));
  const auto wanted = lower(classId);
  std::optional<VST3::Hosting::ClassInfo> info;
  for (const auto& c : d.module->getFactory().classInfos()) {
    if (c.category() != kVstAudioEffectClass) continue;
    const bool match = wanted.empty() ? c.subCategoriesString().contains("Instrument") : lower(c.ID().toString()) == wanted;
    if (match) {
      info = c;
      break;
    }
  }
  if (!info) return std::unexpected(std::format("{} holds no such instrument", file.filename().string()));
  d.name = info->name();
  d.vendor = info->vendor();
  d.classId = FUID::fromTUID(info->ID().data());
  d.provider = owned(new PlugProvider(d.module->getFactory(), *info, true));
  if (!d.provider->initialize()) return std::unexpected(std::format("{} didn't start", d.name));
  d.component = d.provider->getComponentPtr();
  d.controller = d.provider->getControllerPtr();
  d.processor = FUnknownPtr<IAudioProcessor>(d.component);
  if (!d.component || !d.processor) return std::unexpected(std::format("{} has no audio part", d.name));

  // Its main output in stereo when it can (its other outputs as they are).
  const int32 ins = d.component->getBusCount(kAudio, kInput), outs = d.component->getBusCount(kAudio, kOutput);
  if (outs < 1) return std::unexpected(std::format("{} has no audio output", d.name));
  {
    std::vector<SpeakerArrangement> in(static_cast<std::size_t>(ins)), out(static_cast<std::size_t>(outs));
    for (int32 i = 0; i < ins; ++i) d.processor->getBusArrangement(kInput, i, in[static_cast<std::size_t>(i)]);
    for (int32 i = 0; i < outs; ++i) d.processor->getBusArrangement(kOutput, i, out[static_cast<std::size_t>(i)]);
    out[0] = SpeakerArr::kStereo;
    d.processor->setBusArrangements(in.data(), ins, out.data(), outs);  // may refuse: then as it is
  }
  ProcessSetup setup{kRealtime, kSample32, maxFrames, rate};
  if (d.processor->setupProcessing(setup) != kResultOk) return std::unexpected(std::format("{} can't run at {} Hz", d.name, rate));
  d.component->activateBus(kAudio, kOutput, 0, true);
  for (int32 i = 1; i < outs; ++i) d.component->activateBus(kAudio, kOutput, i, false);
  for (int32 i = 0; i < ins; ++i) d.component->activateBus(kAudio, kInput, i, false);
  if (d.component->getBusCount(kEvent, kInput) > 0) d.component->activateBus(kEvent, kInput, 0, true);
  if (!d.data.prepare(*d.component, maxFrames, kSample32)) return std::unexpected(std::format("{}: no audio buffers", d.name));
  d.maxFrames = maxFrames;
  d.outChannels = d.data.numOutputs > 0 ? d.data.outputs[0].numChannels : 0;

  for (auto& ch : d.mapping) ch.fill(kNoParam);
  if (FUnknownPtr<IMidiMapping> mm(d.controller); mm) {
    for (int ch = 0; ch < 16; ++ch)
      for (int c = 0; c < kCountCtrlNumber; ++c) {
        ParamID id = kNoParam;
        if (mm->getMidiControllerAssignment(0, static_cast<int16>(ch), static_cast<CtrlNumber>(c), id) == kResultTrue)
          d.mapping[static_cast<std::size_t>(ch)][static_cast<std::size_t>(c)] = id;
      }
  }

  d.context.sampleRate = rate;
  d.context.tempo = 120.0;
  d.context.timeSigNumerator = 4;
  d.context.timeSigDenominator = 4;
  d.context.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid;
  d.data.processContext = &d.context;
  d.data.inputEvents = &d.events;
  d.data.inputParameterChanges = &d.changes;
  d.data.processMode = kRealtime;
  d.data.symbolicSampleSize = kSample32;

  if (d.component->setActive(true) != kResultOk) return std::unexpected(std::format("{} didn't switch on", d.name));
  d.processor->setProcessing(true);
  d.active = true;
  return inst;
}

const std::string& Instrument::name() const { return impl_->name; }
const std::string& Instrument::vendor() const { return impl_->vendor; }

std::expected<void, std::string> Instrument::loadPreset(const std::filesystem::path& file) {
  auto& d = *impl_;
  IPtr<IBStream> stream = owned(FileStream::open(file.string().c_str(), "rb"));
  if (!stream) return std::unexpected(std::format("can't open {}", file.filename().string()));
  if (!PresetFile::loadPreset(stream, d.classId, d.component, d.controller))
    return std::unexpected(std::format("{} didn't take {}", d.name, file.stem().string()));
  return {};
}

std::expected<void, std::string> Instrument::savePreset(const std::filesystem::path& file) const {
  auto& d = *impl_;
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  // Written next to it, then moved over it: a crash while writing keeps the old one.
  const auto tmp = std::filesystem::path(file.string() + ".tmp");
  {
    IPtr<IBStream> stream = owned(FileStream::open(tmp.string().c_str(), "wb"));
    if (!stream) return std::unexpected(std::format("can't write {}", tmp.string()));
    if (!PresetFile::savePreset(stream, d.classId, d.component, d.controller))
      return std::unexpected(std::format("{} didn't give its settings", d.name));
  }
  std::filesystem::rename(tmp, file, ec);
  if (ec) return std::unexpected(std::format("can't write {}: {}", file.string(), ec.message()));
  return {};
}

std::vector<std::filesystem::path> Instrument::presets() const {
  std::vector<std::filesystem::path> roots;
#if defined(__APPLE__)
  roots.emplace_back("/Library/Audio/Presets");
  if (const char* home = std::getenv("HOME")) roots.push_back(std::filesystem::path(home) / "Library/Audio/Presets");
#endif
  std::vector<std::filesystem::path> out;
  for (const auto& root : roots) {
    std::error_code ec;
    const auto dir = root / impl_->vendor / impl_->name;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec))
      if (it->path().extension() == ".vstpreset") out.push_back(it->path());
  }
  std::ranges::sort(out);
  return out;
}
int Instrument::outputChannels() const { return impl_->outChannels; }
std::uint64_t Instrument::dropped() const { return impl_->dropped.load(std::memory_order_relaxed); }
std::uint64_t Instrument::failed() const { return impl_->failed.load(std::memory_order_relaxed); }
std::uint64_t Instrument::notesIn() const { return impl_->notes.load(std::memory_order_relaxed); }
float Instrument::takePeak() { return impl_->peak.exchange(0.0f, std::memory_order_relaxed); }

bool Instrument::send(std::span<const std::uint8_t> bytes) {
  if (bytes.empty() || bytes[0] < 0x80 || bytes[0] >= 0xF0) return false;
  ShortMessage m{bytes[0], bytes.size() > 1 ? bytes[1] : std::uint8_t{0}, bytes.size() > 2 ? bytes[2] : std::uint8_t{0}};
  if (impl_->queue.push(m)) return true;
  impl_->dropped.fetch_add(1, std::memory_order_relaxed);
  return false;
}

void Instrument::panic() { impl_->panicRequested.store(true, std::memory_order_release); }

void Instrument::process(float* out, int channels, int frames, int first) {
  auto& d = *impl_;
  if (!d.active || d.outChannels < 1 || first < 0 || first + 1 >= channels) return;
  for (int done = 0; done < frames;) {
    const int n = std::min(frames - done, d.maxFrames);
    d.events.clear();
    d.changes.clearQueue();
    if (done == 0) {
      if (d.panicRequested.exchange(false, std::memory_order_acq_rel)) {
        for (int ch = 0; ch < 16; ++ch) {
          for (int p = 0; p < 128; ++p)
            if (d.held[ch].test(p)) d.noteOff(ch, p, 0.0f);
          if (d.pedal.test(ch)) d.param(ch, 64, 0.0);
        }
        d.pedal.reset();
      }
      ShortMessage m;
      while (d.events.getEventCount() < kEvents - 1 && d.queue.pop(m)) d.take(m);
    }
    d.data.numSamples = n;
    if (d.processor->process(d.data) != kResultOk) {
      d.failed.fetch_add(1, std::memory_order_relaxed);
    } else {
      const auto& bus = d.data.outputs[0];
      float* l = bus.channelBuffers32[0];
      float* r = bus.numChannels > 1 ? bus.channelBuffers32[1] : l;
      float* o = out + static_cast<std::ptrdiff_t>(done) * channels + first;
      float pk = 0.0f;
      for (int f = 0; f < n; ++f, o += channels) {
        o[0] += l[f];
        o[1] += r[f];
        pk = std::max({pk, std::abs(l[f]), std::abs(r[f])});
      }
      if (pk > d.peak.load(std::memory_order_relaxed)) d.peak.store(pk, std::memory_order_relaxed);
    }
    d.context.projectTimeSamples += n;
    d.context.continousTimeSamples += n;
    done += n;
  }
}

void runLoop(int ms) {
#if defined(__APPLE__)
  CFRunLoopRunInMode(kCFRunLoopDefaultMode, ms / 1000.0, false);
#else
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

}  // namespace tormix::audio
