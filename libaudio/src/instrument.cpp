#include "tormix/audio/instrument.hpp"
#if defined(__linux__)
#include <poll.h>
#endif
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <vector>

#include "pluginterfaces/base/smartpointer.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstunits.h"
#include "pluginterfaces/vst/vstpresetkeys.h"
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
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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
constexpr int kParams = 128;     // parameters changed per block (room made up front: no allocation)
constexpr int kEditParams = 96;  // ... of which an editor's edits may take (the rest: MIDI CCs)

using platform::lower;

#if defined(__linux__)
// The host's run loop a Linux plug-in asks its frame for (VST3's Linux::IRunLoop): it hands
// over the file descriptors it waits on (its X connection) and its timers, and the host calls
// them back from the UI thread. Tormix runs it from its main loop (runLoop()).
class RunLoop : public Linux::IRunLoop {
 public:
  tresult PLUGIN_API registerEventHandler(Linux::IEventHandler* handler, Linux::FileDescriptor fd) override {
    if (!handler || fd < 0) return kInvalidArgument;
    fds_.push_back({handler, fd});
    return kResultTrue;
  }
  tresult PLUGIN_API unregisterEventHandler(Linux::IEventHandler* handler) override {
    std::erase_if(fds_, [&](const Fd& f) { return f.handler == handler; });
    return kResultTrue;
  }
  tresult PLUGIN_API registerTimer(Linux::ITimerHandler* handler, Linux::TimerInterval ms) override {
    if (!handler) return kInvalidArgument;
    const auto every = std::chrono::milliseconds(std::max<Linux::TimerInterval>(ms, 1));
    timers_.push_back({handler, every, std::chrono::steady_clock::now() + every});
    return kResultTrue;
  }
  tresult PLUGIN_API unregisterTimer(Linux::ITimerHandler* handler) override {
    std::erase_if(timers_, [&](const Timer& t) { return t.handler == handler; });
    return kResultTrue;
  }
  tresult PLUGIN_API queryInterface(const TUID want, void** obj) override {
    if (FUnknownPrivate::iidEqual(want, Linux::IRunLoop::iid) || FUnknownPrivate::iidEqual(want, FUnknown::iid)) {
      *obj = this;
      return kResultTrue;
    }
    *obj = nullptr;
    return kNoInterface;
  }
  uint32 PLUGIN_API addRef() override { return 1; }  // one for the whole program
  uint32 PLUGIN_API release() override { return 1; }

  // Waits up to `ms` for a descriptor, then calls what is due. A handler may unregister
  // itself (or another) while called: each is looked up again before its call.
  void run(int ms) {
    const auto now = std::chrono::steady_clock::now();
    for (const auto& t : timers_)
      ms = std::min<int>(ms, static_cast<int>(std::max<long long>(
                                 0, std::chrono::duration_cast<std::chrono::milliseconds>(t.next - now).count())));
    std::vector<pollfd> polls;
    for (const auto& f : fds_) polls.push_back({f.fd, POLLIN, 0});
    if (!polls.empty()) ::poll(polls.data(), polls.size(), ms);
    else if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    const auto fds = fds_;
    for (std::size_t i = 0; i < polls.size() && i < fds.size(); ++i)
      if (polls[i].revents && std::ranges::any_of(fds_, [&](const Fd& f) { return f.handler == fds[i].handler; }))
        fds[i].handler->onFDIsSet(fds[i].fd);
    const auto later = std::chrono::steady_clock::now();
    const auto timers = timers_;
    for (const auto& t : timers) {
      if (later < t.next) continue;
      auto it = std::ranges::find(timers_, t.handler, &Timer::handler);
      if (it == timers_.end()) continue;
      it->next = later + it->every;
      t.handler->onTimer();
    }
  }

 private:
  struct Fd {
    Linux::IEventHandler* handler;
    int fd;
  };
  struct Timer {
    Linux::ITimerHandler* handler;
    std::chrono::milliseconds every;
    std::chrono::steady_clock::time_point next;
  };
  std::vector<Fd> fds_;
  std::vector<Timer> timers_;
};

RunLoop& runLoopHere() {
  static RunLoop loop;
  return loop;
}
#endif

// Where a plug-in's editor asks for another size.
class Frame : public IPlugFrame {
 public:
  std::function<void(Instrument::Size)> resize;
  tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* r) override {
    if (!view || !r) return kInvalidArgument;
    if (resize) resize({r->getWidth(), r->getHeight()});
    view->onSize(r);
    return kResultTrue;
  }
  tresult PLUGIN_API queryInterface(const TUID want, void** obj) override {
    if (FUnknownPrivate::iidEqual(want, IPlugFrame::iid) || FUnknownPrivate::iidEqual(want, FUnknown::iid)) {
      *obj = this;
      addRef();
      return kResultTrue;
    }
#if defined(__linux__)
    if (FUnknownPrivate::iidEqual(want, Linux::IRunLoop::iid)) return runLoopHere().queryInterface(want, obj);
#endif
    *obj = nullptr;
    return kNoInterface;
  }
  uint32 PLUGIN_API addRef() override { return ++refs_; }
  uint32 PLUGIN_API release() override { return --refs_; }  // owned by the instrument, not by counts

 private:
  std::atomic<uint32> refs_{1};
};

// A parameter change between the threads.
struct ParamChange {
  ParamID id = 0;
  ParamValue value = 0.0;
};

// The host side of the plug-in's editor: what the user turns there reaches the audio side
// (performEdit), and the plug-in says when its program lists change (IUnitHandler). Without
// it, a plug-in whose editor and audio parts talk only through the host would not hear its
// own knobs.
class Handler : public IComponentHandler, public IUnitHandler {
 public:
  std::function<void(ParamID, ParamValue)> edit;
  std::atomic<bool> listsChanged{false};

  tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override {
    if (edit) edit(id, value);
    return kResultOk;
  }
  tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API restartComponent(int32 flags) override {
    if (flags & kParamTitlesChanged) listsChanged = true;  // its program names may be among them
    return kResultOk;
  }
  tresult PLUGIN_API notifyUnitSelection(UnitID) override { return kResultOk; }
  tresult PLUGIN_API notifyProgramListChange(ProgramListID, int32) override {
    listsChanged = true;
    return kResultOk;
  }
  tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
    if (FUnknownPrivate::iidEqual(iid, IComponentHandler::iid) || FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
      *obj = static_cast<IComponentHandler*>(this);
    } else if (FUnknownPrivate::iidEqual(iid, IUnitHandler::iid)) {
      *obj = static_cast<IUnitHandler*>(this);
    } else {
      *obj = nullptr;
      return kNoInterface;
    }
    addRef();
    return kResultTrue;
  }
  uint32 PLUGIN_API addRef() override { return ++refs_; }
  uint32 PLUGIN_API release() override { return --refs_; }  // owned by the instrument

 private:
  std::atomic<uint32> refs_{1};
};

std::string utf8(const String128 s) { return Steinberg::Vst::StringConvert::convert(s); }

#if defined(__APPLE__)
const FIDString kPlatformView = kPlatformTypeNSView;
#elif defined(_WIN32)
const FIDString kPlatformView = kPlatformTypeHWND;
#else
const FIDString kPlatformView = kPlatformTypeX11EmbedWindowID;
#endif

}  // namespace

struct Instrument::Impl {
  // Destroyed in reverse: the plug-in before its module.
  VST3::Hosting::Module::Ptr module;
  IPtr<PlugProvider> provider;
  IPtr<IComponent> component;
  IPtr<IEditController> controller;
  IPtr<IPlugView> view;  // the open editor
  Frame frame;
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
  Handler handler;
  // Program changes, per channel: the program-change parameter of the part (unit) that plays
  // it, and its last step (programs - 1).
  struct ProgramSlot {
    ParamID param = kNoParam;
    int32 steps = 0;
  };
  std::array<ProgramSlot, 16> slots{};  // main thread
  // The same for the audio thread (parameter << 32 | steps): the plug-in may change its
  // lists while it plays.
  std::array<std::atomic<std::uint64_t>, 16> audioSlots{};
  void publishSlots() {
    for (std::size_t ch = 0; ch < 16; ++ch)
      audioSlots[ch].store(static_cast<std::uint64_t>(slots[ch].param) << 32 | static_cast<std::uint32_t>(slots[ch].steps),
                           std::memory_order_relaxed);
  }
  std::map<ParamID, Programs> lists;  // by program-change parameter; main thread
  Programs none;
  std::atomic<std::uint64_t> programsVersion{0};
  std::array<std::uint8_t, 16> bank{};  // CC 0 last seen, per channel; audio thread
  std::mutex editMutex;                  // writers of `edits` (editors may call from any thread)
  Ring<ParamChange, 256> edits;          // the editor -> the audio thread
  // Edits the ring had no room for (the instrument isn't processed: the instruments are off), each
  // parameter's last: they follow once there is room. Under editMutex.
  std::map<ParamID, ParamValue> waiting;
  void edited(ParamID id, ParamValue v) {
    std::lock_guard lock(editMutex);
    sendWaiting();
    if (!waiting.empty() || !edits.push({id, v})) waiting[id] = v;
  }
  void sendWaiting() {
    while (!waiting.empty() && edits.push({waiting.begin()->first, waiting.begin()->second})) waiting.erase(waiting.begin());
  }
  Ring<ParamChange, 64> applied;         // the audio thread -> the editor (program changes)
  std::atomic<bool> panicRequested{false};
  std::atomic<std::uint64_t> dropped{0}, failed{0}, notes{0};
  std::atomic<float> peak{0.0f};
  // Audio thread only: notes it has started, per channel (to release on panic).
  std::array<std::bitset<128>, 16> held{};
  std::bitset<16> pedal{};
  // Volume (CC 7) and pan (CC 10) for plug-ins that don't map them: Tormix applies them to
  // the output. Audio thread only. Gains ramp over a block (no zipper noise).
  float gainL = 1.0f, gainR = 1.0f;          // now
  float targetL = 1.0f, targetR = 1.0f;      // wanted
  int volume = 100, pan = 64;                // last CC 7 / CC 10 seen (while one channel plays it)
  // CC 7 / CC 10 last seen on each channel (-1: none), kept while Tormix applies them itself,
  // so they can be handed to the plug-in when a second channel starts playing.
  std::array<int, 16> channelVolume = filled(-1), channelPan = filled(-1);
  static std::array<int, 16> filled(int v) {
    std::array<int, 16> a{};
    a.fill(v);
    return a;
  }
  // Channels notes came on. Played on two or more (a multitimbral plug-in, one part per
  // track), one track's volume must not move the others: CC 7 / 10 then go to the plug-in on
  // their channel, and Tormix's own level goes back to unity.
  std::bitset<16> noteChannels{};
  [[nodiscard]] bool multi() const { return noteChannels.count() > 1; }
  void hostLevels() {
    if (multi()) {
      targetL = targetR = 1.0f;
      return;
    }
    // General MIDI: 40 log10(volume / 127) dB; 100 (the usual default) is about -4.7 dB, so
    // 100 plays at unity here: the plug-in sounds as it does elsewhere at the default volume.
    const float v = volume <= 0 ? 0.0f : std::pow(static_cast<float>(volume) / 100.0f, 2.0f);
    // Balance: the far side goes down, the near side stays.
    const float p = std::clamp((static_cast<float>(pan) - 64.0f) / 63.0f, -1.0f, 1.0f);
    targetL = v * (p > 0 ? 1.0f - p : 1.0f);
    targetR = v * (p < 0 ? 1.0f + p : 1.0f);
  }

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
  // A parameter's value for this block (the last one set wins). Within the room made up front
  // only: past it the SDK would allocate on the audio thread, so it's dropped (false).
  bool setParam(ParamID id, double value) {
    const bool known = std::ranges::any_of(std::views::iota(0, changes.getParameterCount()), [&](int32 i) {
      return changes.getParameterData(i)->getParameterId() == id;
    });
    if (!known && changes.getParameterCount() >= kParams) return false;
    int32 index = 0;
    auto* q = changes.addParameterData(id, index);
    if (!q) return false;
    if (q->getPointCount() > 0) static_cast<ParameterValueQueue*>(q)->clear();  // keeps its room
    int32 point = 0;
    q->addPoint(0, value, point);
    return true;
  }
  void param(int ch, int ctrl, double value) {
    if (const ParamID id = mapping[ch][ctrl]; id != kNoParam) setParam(id, value);
  }
  // Not processed this block (the instruments are off, or its output isn't in the stream): its
  // MIDI goes, and what it held is let go when it plays again.
  void skip() {
    ShortMessage m;
    bool any = false;
    while (queue.pop(m)) any = true;
    if (any || pedal.any() || std::ranges::any_of(held, [](const auto& b) { return b.any(); }))
      panicRequested.store(true, std::memory_order_release);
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
          if (!noteChannels.test(static_cast<std::size_t>(ch))) {
            const bool wasMulti = multi();
            noteChannels.set(static_cast<std::size_t>(ch));
            hostLevels();  // a second channel: unity from now on
            // The levels Tormix applied until now go to the plug-in, each on its channel, so
            // the faders keep their place instead of jumping to the plug-in's own default.
            if (multi() && !wasMulti)
              for (int c = 0; c < 16; ++c) {
                if (channelVolume[c] >= 0) param(c, 7, channelVolume[c] / 127.0);
                if (channelPan[c] >= 0) param(c, 10, channelPan[c] / 127.0);
              }
          }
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
        if (m.data1 == 0) bank[ch] = m.data2;
        if (m.data1 == kCtrlAllNotesOff || m.data1 == kCtrlAllSoundsOff) {
          for (int p = 0; p < 128; ++p)
            if (held[ch].test(p)) noteOff(ch, p, 0.0f);
        }
        // Volume and pan are the host's, like a DAW's channel fader: applied to the output,
        // not passed on (plug-ins that "map" CC 7 often map it to nothing audible).
        if ((m.data1 == 7 || m.data1 == 10) && !multi()) {
          (m.data1 == 7 ? volume : pan) = m.data2;
          (m.data1 == 7 ? channelVolume : channelPan)[ch] = m.data2;
          hostLevels();
          break;
        }
        param(ch, m.data1, m.data2 / 127.0);
        break;
      case 0xC0: program(ch, bank[ch] * 128 + m.data1); break;
      case 0xD0: param(ch, kAfterTouch, m.data1 / 127.0); break;
      case 0xE0: param(ch, kPitchBend, ((m.data2 << 7) | m.data1) / 16383.0); break;
      default: break;
    }
  }
  void program(int ch, int index) {
    const auto bits = audioSlots[static_cast<std::size_t>(ch)].load(std::memory_order_relaxed);
    const auto id = static_cast<ParamID>(bits >> 32);
    const auto steps = static_cast<int32>(bits & 0xFFFFFFFF);
    if (id == kNoParam || index > steps) return;
    const ParamValue v = steps > 0 ? static_cast<double>(index) / steps : 0.0;
    if (!setParam(id, v)) return;
    applied.push({id, v});  // its editor side learns it in idle()
  }

  // Which parameter switches programs for each channel, and their names. Main thread.
  void readPrograms();
};

void Instrument::Impl::readPrograms() {
  slots.fill({});
  lists.clear();
  programsVersion.fetch_add(1, std::memory_order_relaxed);
  if (!controller) return;
  // The program-change parameters, by the unit (part) they belong to.
  struct Found {
    ParamID id;
    int32 steps;
  };
  std::map<UnitID, Found> byUnit;
  const int32 count = controller->getParameterCount();
  for (int32 i = 0; i < count; ++i) {
    ParameterInfo info{};
    if (controller->getParameterInfo(i, info) != kResultOk || !(info.flags & ParameterInfo::kIsProgramChange)) continue;
    if (info.stepCount > 0) byUnit.try_emplace(info.unitId, Found{info.id, info.stepCount});
  }
  if (byUnit.empty()) return;
  FUnknownPtr<IUnitInfo> units(controller);
  std::map<UnitID, UnitInfo> unitInfo;
  if (units)
    for (int32 i = 0, n = units->getUnitCount(); i < n; ++i) {
      UnitInfo u{};
      if (units->getUnitInfo(i, u) == kResultOk) unitInfo[u.id] = u;
    }
  // A channel's part, else the part it sits in, else the main one; a plug-in with only one
  // program-change parameter uses it for every channel.
  auto forUnit = [&](UnitID u) -> std::optional<std::pair<UnitID, Found>> {
    for (int depth = 0; depth < 16; ++depth) {
      if (auto f = byUnit.find(u); f != byUnit.end()) return *f;
      auto it = unitInfo.find(u);
      if (it == unitInfo.end() || it->second.parentUnitId == kNoParentUnitId || it->second.parentUnitId == u) break;
      u = it->second.parentUnitId;
    }
    return std::nullopt;
  };
  for (int ch = 0; ch < 16; ++ch) {
    UnitID u = kRootUnitId;
    if (!units || units->getUnitByBus(kEvent, kInput, 0, ch, u) != kResultTrue) u = kRootUnitId;
    auto f = forUnit(u);
    if (!f) f = forUnit(kRootUnitId);
    if (!f && byUnit.size() == 1) f = *byUnit.begin();
    if (!f) continue;
    auto& slot = slots[static_cast<std::size_t>(ch)];
    slot.param = f->second.id;
    slot.steps = f->second.steps;
    if (lists.contains(slot.param)) continue;
    ProgramListID listId = kNoProgramListId;
    if (auto it = unitInfo.find(f->first); it != unitInfo.end()) listId = it->second.programListId;
    // Its names: from the unit's program list when it has one per step (Steinberg's own
    // plug-ins tie one-entry lists such as "MIDI Channel 1" to their parts: not names), else
    // from the parameter's own value texts.
    Programs p;
    const int32 n = std::min<int32>(slot.steps + 1, 128 * 128);
    if (units && listId != kNoProgramListId)
      for (int32 i = 0, lc = units->getProgramListCount(); i < lc; ++i) {
        ProgramListInfo li{};
        if (units->getProgramListInfo(i, li) != kResultOk || li.id != listId) continue;
        if (li.programCount != n) break;
        p.list = utf8(li.name);
        for (int32 k = 0; k < n; ++k) {
          String128 text{};
          if (units->getProgramName(listId, k, text) != kResultOk) break;
          Program prog{utf8(text), {}};
          String128 cat{};
          if (units->getProgramInfo(listId, k, PresetAttributes::kInstrument, cat) == kResultOk) prog.category = utf8(cat);
          p.programs.push_back(std::move(prog));
        }
        break;
      }
    if (!namesTellApart(p.programs)) {
      p.programs.clear();
      for (int32 i = 0; i < n; ++i) {
        String128 text{};
        const ParamValue v = slot.steps > 0 ? static_cast<double>(i) / slot.steps : 0.0;
        if (controller->getParamStringByValue(slot.param, v, text) != kResultOk) break;
        p.programs.push_back({utf8(text), {}});
      }
    }
    if (!namesTellApart(p.programs)) p.programs.clear();
    lists[slot.param] = std::move(p);
  }
}

Instrument::Instrument() : impl_(std::make_unique<Impl>()) {}

Instrument::~Instrument() {
  closeEditor();
  auto& d = *impl_;
  if (d.active) {
    d.processor->setProcessing(false);
    d.component->setActive(false);
  }
  d.data.unprepare();
  if (d.controller) d.controller->setComponentHandler(nullptr);
  d.processor = nullptr;
  d.controller = nullptr;
  d.component = nullptr;
  d.provider = nullptr;
  d.module = nullptr;
}

std::expected<std::unique_ptr<Instrument>, std::string> Instrument::load(const std::filesystem::path& file,
                                                                         std::string_view classId, double rate,
                                                                         int maxFrames, bool offline) {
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
  if (d.controller) {
    d.handler.edit = [&d](ParamID id, ParamValue v) { d.edited(id, v); };
    d.controller->setComponentHandler(&d.handler);
  }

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
  ProcessSetup setup{offline ? kOffline : kRealtime, kSample32, maxFrames, rate};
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

  d.readPrograms();
  d.publishSlots();

  d.context.sampleRate = rate;
  d.context.tempo = 120.0;
  d.context.timeSigNumerator = 4;
  d.context.timeSigDenominator = 4;
  d.context.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid;
  d.data.processContext = &d.context;
  d.data.inputEvents = &d.events;
  d.data.inputParameterChanges = &d.changes;
  d.data.processMode = offline ? kOffline : kRealtime;
  d.data.symbolicSampleSize = kSample32;

  if (d.component->setActive(true) != kResultOk) return std::unexpected(std::format("{} didn't switch on", d.name));
  d.processor->setProcessing(true);
  d.active = true;
  return inst;
}

const std::string& Instrument::name() const { return impl_->name; }
const std::string& Instrument::vendor() const { return impl_->vendor; }
std::vector<std::string> Instrument::unitReport() const {
  std::vector<std::string> out;
  auto& d = *impl_;
  if (!d.controller) return out;
  FUnknownPtr<IUnitInfo> units(d.controller);
  if (!units) out.emplace_back("no IUnitInfo");
  if (units) {
    for (int32 i = 0, n = units->getUnitCount(); i < n; ++i) {
      UnitInfo u{};
      if (units->getUnitInfo(i, u) != kResultOk) continue;
      out.push_back(std::format("unit {} \"{}\" parent {} programList {}", u.id, utf8(u.name), u.parentUnitId, u.programListId));
    }
    for (int32 i = 0, n = units->getProgramListCount(); i < n; ++i) {
      ProgramListInfo li{};
      if (units->getProgramListInfo(i, li) != kResultOk) continue;
      out.push_back(std::format("list {} \"{}\" ({} programs)", li.id, utf8(li.name), li.programCount));
      for (int32 k = 0; k < li.programCount && k < 8; ++k) {
        String128 text{};
        if (units->getProgramName(li.id, k, text) == kResultOk) out.push_back(std::format("  {}: {}", k, utf8(text)));
      }
    }
    for (int ch = 0; ch < 4; ++ch) {
      UnitID u = kRootUnitId;
      const bool by = units->getUnitByBus(kEvent, kInput, 0, ch, u) == kResultTrue;
      out.push_back(std::format("channel {} -> unit {}{}", ch + 1, by ? u : kRootUnitId, by ? "" : " (not said)"));
    }
  }
  for (int32 i = 0, n = d.controller->getParameterCount(); i < n; ++i) {
    ParameterInfo info{};
    if (d.controller->getParameterInfo(i, info) != kResultOk || !(info.flags & ParameterInfo::kIsProgramChange)) continue;
    String128 text{};
    d.controller->getParamStringByValue(info.id, d.controller->getParamNormalized(info.id), text);
    out.push_back(std::format("program param {} \"{}\" unit {} steps {} now \"{}\"", info.id, utf8(info.title), info.unitId, info.stepCount, utf8(text)));
  }
  return out;
}

std::vector<Instrument::Parameter> Instrument::parameters() const {
  std::vector<Parameter> out;
  auto& d = *impl_;
  if (!d.controller) return out;
  const int32 n = d.controller->getParameterCount();
  for (int32 i = 0; i < n; ++i) {
    ParameterInfo info{};
    if (d.controller->getParameterInfo(i, info) != kResultOk) continue;
    String128 text{};
    d.controller->getParamStringByValue(info.id, d.controller->getParamNormalized(info.id), text);
    out.push_back({info.id, Steinberg::Vst::StringConvert::convert(info.title), Steinberg::Vst::StringConvert::convert(text), info.stepCount, info.flags});
  }
  return out;
}

std::string Instrument::classId() const {
  char text[33] = {};
  impl_->classId.toString(text);
  return text;
}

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
    if (!PresetFile::savePreset(stream, d.classId, d.component, d.controller)) {
      stream = nullptr;  // closed before it is removed
      std::filesystem::remove(tmp, ec);
      return std::unexpected(std::format("{} didn't give its settings", d.name));
    }
  }
  std::filesystem::rename(tmp, file, ec);
  if (ec) {
    const auto why = ec.message();
    std::filesystem::remove(tmp, ec);
    return std::unexpected(std::format("can't write {}: {}", file.string(), why));
  }
  return {};
}

std::vector<std::filesystem::path> Instrument::presets() const { return presetsOf(impl_->vendor, impl_->name); }

std::vector<std::filesystem::path> Instrument::presetsOf(const std::string& vendor, const std::string& name) {
  if (vendor.empty() || name.empty()) return {};
  std::vector<std::filesystem::path> roots;
#if defined(__APPLE__)
  roots.emplace_back("/Library/Audio/Presets");
  if (const auto home = platform::homeDir(); !home.empty()) roots.push_back(home / "Library/Audio/Presets");
#elif defined(_WIN32)
  // The VST 3 places: the user's Documents\VST3 Presets, and the shared ProgramData one.
  if (const auto home = platform::homeDir(); !home.empty()) roots.push_back(home / "Documents" / "VST3 Presets");
  if (const char* data = std::getenv("PROGRAMDATA")) roots.push_back(std::filesystem::path(data) / "VST3 Presets");
#endif
  std::vector<std::filesystem::path> out;
  for (const auto& root : roots) {
    std::error_code ec;
    const auto dir = root / vendor / name;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec))
      if (it->path().extension() == ".vstpreset") out.push_back(it->path());
  }
  std::ranges::sort(out);
  return out;
}
int Instrument::outputChannels() const { return impl_->outChannels; }

const Instrument::Programs& Instrument::programs(int channel) const {
  const auto& d = *impl_;
  if (channel < 0 || channel > 15) return d.none;
  auto it = d.lists.find(d.slots[static_cast<std::size_t>(channel)].param);
  return it == d.lists.end() ? d.none : it->second;
}

int Instrument::programListCount() const {
  // Parts that share one list (a multi-part plug-in's 16 slots) count once.
  std::set<std::pair<std::string, std::string>> seen;
  for (const auto& [param, p] : impl_->lists)
    if (!p.empty()) seen.emplace(p.list, p.programs.front().name);
  return static_cast<int>(seen.size());
}

int Instrument::currentProgram(int channel) const {
  const auto& d = *impl_;
  if (channel < 0 || channel > 15 || !d.controller) return -1;
  const auto& slot = d.slots[static_cast<std::size_t>(channel)];
  if (slot.param == kNoParam) return -1;
  return static_cast<int>(std::lround(d.controller->getParamNormalized(slot.param) * slot.steps));
}

std::uint64_t Instrument::programsVersion() const { return impl_->programsVersion.load(std::memory_order_relaxed); }

void Instrument::idle() {
  auto& d = *impl_;
  {
    std::lock_guard lock(d.editMutex);
    d.sendWaiting();
  }
  ParamChange c;
  while (d.applied.pop(c))
    if (d.controller) d.controller->setParamNormalized(c.id, c.value);
  if (d.handler.listsChanged.exchange(false)) {
    d.readPrograms();
    d.publishSlots();
  }
}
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

std::expected<Instrument::Size, std::string> Instrument::openEditor(void* parent, std::function<void(Size)> resize,
                                                                  double scale) {
  auto& d = *impl_;
  closeEditor();
  if (!d.controller) return std::unexpected(std::format("{} has no editor", d.name));
  d.view = owned(d.controller->createView(ViewType::kEditor));
  if (!d.view || d.view->isPlatformTypeSupported(kPlatformView) != kResultTrue) {
    d.view = nullptr;
    return std::unexpected(std::format("{} has no editor Tormix can show", d.name));
  }
  d.frame.resize = std::move(resize);
  d.view->setFrame(&d.frame);
  if (d.view->attached(parent, kPlatformView) != kResultTrue) {
    d.view->setFrame(nullptr);
    d.view = nullptr;
    return std::unexpected(std::format("{}'s editor didn't open", d.name));
  }
  // Sizes are pixels (Windows, Linux): at 150 % the editor draws half as large again, if it can.
#if defined(_WIN32)
  if (scale <= 0) scale = GetDpiForWindow(static_cast<HWND>(parent)) / 96.0;
#endif
  if (scale > 0)
    if (FUnknownPtr<IPlugViewContentScaleSupport> s(d.view); s)
      s->setContentScaleFactor(static_cast<IPlugViewContentScaleSupport::ScaleFactor>(scale));
  ViewRect r;
  d.view->getSize(&r);
  return Size{r.getWidth(), r.getHeight()};
}

Instrument::Size Instrument::resizeEditor(Size wanted) {
  auto& d = *impl_;
  if (!d.view) return wanted;
  ViewRect r(0, 0, wanted.width, wanted.height);
  if (d.view->checkSizeConstraint(&r) != kResultTrue) d.view->getSize(&r);
  d.view->onSize(&r);
  return {r.getWidth(), r.getHeight()};
}

bool Instrument::editorResizable() const { return impl_->view && impl_->view->canResize() == kResultTrue; }

void Instrument::setEditorScale(double scale) {
#if defined(_WIN32)
  if (!impl_->view || scale <= 0) return;
  if (FUnknownPtr<IPlugViewContentScaleSupport> s(impl_->view); s)
    s->setContentScaleFactor(static_cast<IPlugViewContentScaleSupport::ScaleFactor>(scale));
#else
  (void)scale;
#endif
}

void Instrument::closeEditor() {
  auto& d = *impl_;
  if (!d.view) return;
  d.view->removed();
  d.view->setFrame(nullptr);
  d.view = nullptr;
  d.frame.resize = nullptr;
}

void Instrument::panic() { impl_->panicRequested.store(true, std::memory_order_release); }

void Instrument::skip() { impl_->skip(); }

void Instrument::process(float* out, int channels, int frames, int first) {
  auto& d = *impl_;
  if (!d.active || d.outChannels < 1 || first < 0 || first + 1 >= channels) {
    d.skip();
    return;
  }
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
      // What was turned in its editor first, then MIDI (a program change may follow it).
      // A burst of more than fits waits for the next block.
      ParamChange c;
      while (d.changes.getParameterCount() < kEditParams && d.edits.pop(c)) d.setParam(c.id, c.value);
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
      const float stepL = (d.targetL - d.gainL) / static_cast<float>(n), stepR = (d.targetR - d.gainR) / static_cast<float>(n);
      for (int f = 0; f < n; ++f, o += channels) {
        d.gainL += stepL;
        d.gainR += stepR;
        const float a = l[f] * d.gainL, b = r[f] * d.gainR;
        o[0] += a;
        o[1] += b;
        pk = std::max({pk, std::abs(a), std::abs(b)});
      }
      d.gainL = d.targetL;
      d.gainR = d.targetR;
      if (pk > d.peak.load(std::memory_order_relaxed)) d.peak.store(pk, std::memory_order_relaxed);
    }
    d.context.projectTimeSamples += n;
    d.context.continousTimeSamples += n;
    done += n;
  }
}

bool namesTellApart(const std::vector<Instrument::Program>& programs) {
  std::set<std::string_view> names;
  for (const auto& p : programs)
    if (std::ranges::any_of(p.name, [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; })) {
      names.insert(p.name);
      if (names.size() > 1) return true;
    }
  return false;
}

void runLoop(int ms) {
#if defined(__APPLE__)
  CFRunLoopRunInMode(kCFRunLoopDefaultMode, ms / 1000.0, false);
#elif defined(_WIN32)
  // The thread's messages (plug-in windows, their timers) for `ms`.
  const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(ms);
  for (;;) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= until) break;
    MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(until - now), QS_ALLINPUT);
  }
#elif defined(__linux__)
  // The plug-ins' descriptors and timers (RunLoop), for `ms` (0: what is due now).
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  do {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
    runLoopHere().run(static_cast<int>(std::max<long long>(0, left)));
  } while (std::chrono::steady_clock::now() < until);
#else
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

}  // namespace tormix::audio
