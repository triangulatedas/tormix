#include "tormix/midi/engine.hpp"
#include "tormix/platform/clock.hpp"

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace tormix::midi {

Engine::Engine() = default;

Engine::~Engine() {
  inputs_.clear();  // no more callbacks
  std::lock_guard lock(mutex_);
  scratch_.clear();
  router_.releaseAll(scratch_);
  sendLocked(scratch_);
  outputs_.clear();
}

bool Engine::poll(std::vector<std::string>& log) {
  if (!enabled_) return false;
  const auto now = std::chrono::steady_clock::now();
  reconnectIfNeeded(portListPartial(now), now, log);
  std::vector<PortEvent> events;
  ports_->poll(events);
  std::vector<PortRef> newOutputs;
  openPorts(events, newOutputs, log);
  if (events.empty()) return false;
  std::unique_lock lock(mutex_);
  const bool changed = resolveRig(newOutputs, log);
  // Not the sound sent again to a module that came back: nobody chose it now, and on the tape it
  // would be a take of its own, over what is there.
  const auto released = Router::released(scratch_);
  lock.unlock();
  tap(released);
  return changed;
}

bool Engine::portListPartial(std::chrono::steady_clock::time_point now) {
  // Just after starting, macOS sometimes hands a new client an incomplete port list (its MIDI
  // server was starting or stopping) and never sends the rest: an input the rig plays from
  // stays missing although it is plugged in. Connect afresh, twice at most, early on.
  if (startupChecks_ >= 2 || now - startedAt_ <= std::chrono::seconds(3)) return false;
  std::lock_guard lock(mutex_);
  std::set<std::string> listed;
  for (const auto& p : inputList_) listed.insert(p.ref.name);
  int referenced = 0;
  bool partial = false;
  auto check = [&](const PortRef& r) {
    if (r.name.empty()) return;
    ++referenced;
    partial = partial || !listed.contains(r.name);
  };
  for (const auto& g : rig_.groups)
    for (const auto& m : g.members) check(m);
  for (const auto& t : rig_.tracks)
    if (t.in.kind == Source::Kind::Port) check(t.in.port);
  if (referenced == 0) return false;  // judged once the rig names its inputs
  if (partial) {
    ++startupChecks_;
    startedAt_ = now;  // the next check, if needed, a few seconds after this one
  } else {
    startupChecks_ = 2;  // all there: no more checks
  }
  return partial;
}

void Engine::reconnectIfNeeded(bool partial, std::chrono::steady_clock::time_point now, std::vector<std::string>& log) {
  if ((!inputList_.empty() || !outputList_.empty()) && !partial) {
    reconnectAt_ = now + std::chrono::seconds(3);
    return;
  }
  if (!partial && now < reconnectAt_) return;
  if (partial) log.push_back("an input the rig uses is missing: connecting to MIDI again");
  // Nothing at all for a while (or missing inputs): connect to CoreMIDI afresh; the new
  // client reports every port as added again.
  inputs_.clear();
  inputList_.clear();
  outputList_.clear();
  std::vector<Routed> released;
  {
    std::lock_guard lock(mutex_);
    scratch_.clear();
    router_.releaseAll(scratch_);  // nothing held from inputs that are closed now
    sendLocked(scratch_);
    released = scratch_;
    outputs_.clear();
  }
  tap(released);
  ports_ = std::make_unique<Ports>();
  reconnectAt_ = now + std::chrono::seconds(3);
}

void Engine::openPorts(const std::vector<PortEvent>& events, std::vector<PortRef>& newOutputs, std::vector<std::string>& log) {
  for (const auto& e : events) {
    const auto& ref = e.port.ref;
    const bool in = e.port.direction == Direction::In;
    auto& list = in ? inputList_ : outputList_;
    if (e.kind == PortEvent::Kind::Removed) {
      std::erase_if(list, [&](const PortInfo& p) { return p.ref == ref; });
      if (in) {
        // Not under mutex_: closing waits for a callback in progress, which takes mutex_.
        if (inputs_.erase(ref) > 0) log.push_back(std::format("input gone: {}", ref.label()));
        std::vector<Routed> released;
        {
          std::lock_guard lock(mutex_);
          scratch_.clear();
          router_.releaseFrom(ref, scratch_);
          sendLocked(scratch_);
          released = scratch_;
        }
        tap(released);
      } else {
        std::lock_guard lock(mutex_);
        router_.forgetSink(Sink{ref, Sink::Kind::Port, {}});
        if (outputs_.erase(ref) > 0) log.push_back(std::format("output gone: {}", ref.label()));
      }
      continue;
    }
    list.push_back(e.port);
    if (in) {
      // Clock and sysex are let in here; each track's filter decides what passes.
      auto& count = inputCounts_[ref];
      if (!count) count = std::make_shared<std::atomic<std::uint32_t>>(0);
      auto opened = ports_->openInput(ref, {.sysex = true, .clock = true, .activeSensing = false},
                                     [this, ref, count](const Message& m) {
                                       if (!m.isRealtime()) count->fetch_add(1, std::memory_order_relaxed);
                                       onMessage(ref, m);
                                     });
      if (!opened) {
        log.push_back(std::format("cannot open input {}", opened.error()));
        continue;
      }
      inputs_[ref] = std::move(*opened);
      log.push_back(std::format("input: {}", ref.label()));
    } else {
      auto opened = ports_->openOutput(ref);
      if (!opened) {
        log.push_back(std::format("cannot open output {}", opened.error()));
        continue;
      }
      std::lock_guard lock(mutex_);
      outputs_[ref] = std::move(*opened);
      newOutputs.push_back(ref);
      log.push_back(std::format("output: {}", ref.label()));
    }
  }
}

bool Engine::resolveRig(const std::vector<PortRef>& newOutputs, std::vector<std::string>& log) {
  scratch_.clear();
  Rig resolved = rig_;
  const bool changed = resolvePorts(resolved, inputList_, outputList_);
  if (changed) {
    router_.rigChanged(rig_, resolved, scratch_);  // sends setup to outputs that changed
    for (const auto& t : resolved.tracks)
      if (const auto* old = rig_.track(t.id); old && old->out != t.out)
        log.push_back(std::format("track {}: output is now {}", t.name.empty() ? t.id : t.name, resolved.sinkName(t.out)));
  }
  // A module that was switched off has forgotten its program and volume.
  for (const auto& t : resolved.tracks) {
    const auto* old = rig_.track(t.id);
    const bool sentAbove = changed && old && old->out != t.out;
    if (!sentAbove && t.out.isPort() && std::ranges::contains(newOutputs, t.out.port)) Router::setup(t, resolved.profile(t.profile), scratch_);
  }
  if (changed) {
    rig_ = std::move(resolved);
    shared_ = std::make_shared<const Rig>(rig_);
  }
  sendLocked(scratch_);
  return changed;
}

void Engine::onMessage(const PortRef& from, const Message& received) {
  received_.fetch_add(1, std::memory_order_relaxed);
  std::vector<Routed> tapped;
  {
    std::lock_guard lock(mutex_);
    onMessageLocked(from, received, tapped);
  }
  // The recorder hears what tracks played after the engine's lock is let go: while it waits
  // for its own (the UI editing the reel), other inputs and the UI aren't held up.
  tap(tapped);
}

void Engine::tap(const std::vector<Routed>& routed) {
  if (routed.empty()) return;
  std::shared_lock lock(tapMutex_);
  if (!trackTap_) return;
  for (const auto& r : routed)
    if (!r.track.empty()) trackTap_(r.track, r.msg);
}

namespace {
// The key a button triggers are held with is kept under in held_.
std::string heldKey(const MidiTrigger& t) {
  return std::format("{}#{}/{}/{}/{}", t.port.name, t.port.index, static_cast<int>(t.with->kind), t.with->channel, t.with->number);
}
}  // namespace

void Engine::onMessageLocked(const PortRef& from, const Message& received, std::vector<Routed>& tapped) {
  if (received.type() == Type::SysEx) {
    if (sysex_.size() >= 256) sysex_.erase(sysex_.begin());
    sysex_.push_back({from, received});
  }
  if (inspecting_) return inspect(from, received);
  if (learning_ && learn(from, received)) return;
  // Pad banks: a bank button chooses the bank; a pad plays that bank's note.
  Message banked;
  const auto padResult = padBanks_.process(from, received, banked);
  if (padResult == PadBanker::Result::Swallow) return;
  const Message& m = padResult == PadBanker::Result::Play ? banked : received;
  if (holdButton(from, m) || runTrigger(from, m) || keepControl(from, m)) return;
  if (!paused_) play(from, m, tapped);  // paused: a DAW has the devices (no routing, no switching)
}

void Engine::inspect(const PortRef& from, const Message& received) {
  // The controller help: only kept, to say what it would do.
  if (received.status() < 0x80 || received.status() >= 0xF0) return;
  for (const auto& t : rig_.triggers) {
    const auto h = heldHit(t, from, received);
    if (h == TriggerHit::Press) held_.insert(heldKey(t));
    else if (h == TriggerHit::Release) held_.erase(heldKey(t));
  }
  PadBanker banks = padBanks_;  // a copy: a bank button explains, it doesn't switch
  Message played;
  if (banks.process(from, received, played) != PadBanker::Result::Play) played = received;
  const auto prefix = std::format("{}#{}/", from.name, from.index);
  const bool held = std::ranges::any_of(held_, [&](const std::string& k) { return k.starts_with(prefix); });
  if (inspected_.size() >= 64) inspected_.erase(inspected_.begin());
  inspected_.push_back({from, received, std::move(played), held});
}

bool Engine::learn(const PortRef& from, const Message& m) {
  // MIDI learn: the message becomes a trigger (its commands run instead of playing).
  auto t = triggerFrom(from, m);
  if (!t) return false;
  learned_ = std::move(t);
  learning_ = false;
  return true;
}

bool Engine::holdButton(const PortRef& from, const Message& m) {
  // A button triggers are held with ("Shift"): held or let go, never played.
  for (const auto& t : rig_.triggers) {
    const auto h = heldHit(t, from, m);
    if (h == TriggerHit::None) continue;
    if (h == TriggerHit::Press) held_.insert(heldKey(t));
    else held_.erase(heldKey(t));
    return true;
  }
  return false;
}

bool Engine::runTrigger(const PortRef& from, const Message& m) {
  // The trigger the message presses: one held with its button first ("Shift + Stop"), then the
  // plain one ("Stop"). A release lets go of every command on that button.
  const MidiTrigger* pressed = nullptr;
  bool matched = false;
  for (const auto& t : rig_.triggers) {
    const auto h = hit(t, from, m);
    if (h == TriggerHit::None) continue;
    matched = true;
    if (h == TriggerHit::Release) {
      triggersDown_.erase(t.command);
      continue;
    }
    if (t.with && !held_.contains(heldKey(t))) continue;
    if (!pressed || (t.with && !pressed->with)) pressed = &t;
  }
  if (pressed && (pressed->kind == MidiTrigger::Kind::Program || triggersDown_.insert(pressed->command).second))
    commandRequests_.push_back(pressed->command);
  return matched;
}

bool Engine::keepControl(const PortRef& from, const Message& m) {
  for (const auto& c : controls_) {
    // A controller's button, knob or wheel, not a pad: never played; kept for the app (a jog
    // wheel turning sends values a trigger would see as press and release).
    const bool turn = c.kind == MidiTrigger::Kind::Control && m.type() == Type::ControlChange && m.channel() == c.channel &&
                      m.controller() == c.number && from == c.port;
    if (turn || hit(c, from, m) != TriggerHit::None) {
      if (controlMsgs_.size() >= 64) controlMsgs_.erase(controlMsgs_.begin());
      controlMsgs_.push_back({from, m});
      return true;
    }
  }
  return false;
}

void Engine::play(const PortRef& from, const Message& m, std::vector<Routed>& tapped) {
  if (rig_.isPerformanceSwitch(from, m)) {
    performanceRequests_.push_back(m.data1());
  } else if (m.type() == Type::NoteOn) {
    if (noteOns_.size() >= 64) noteOns_.erase(noteOns_.begin());
    noteOns_.push_back({from, m});
  }
  scratch_.clear();
  router_.route(rig_, from, m, scratch_);
  sendLocked(scratch_);
  for (const auto& r : scratch_)
    if (!r.track.empty()) tapped.push_back(r);
}

void Engine::setTrackTap(TrackTap tap) {
  std::unique_lock lock(tapMutex_);  // waits for a tap running now: none runs after this
  trackTap_ = std::move(tap);
}

void Engine::playOnTrack(const std::string& track, Message m) {
  std::lock_guard lock(mutex_);
  if (paused_) return;
  const auto it = std::ranges::find(rig_.tracks, track, &Track::id);
  if (it == rig_.tracks.end() || it->out.none()) return;
  if (it->outChannel > 0) m.setChannel(it->outChannel);
  const bool pedal = m.type() == Type::ControlChange && m.controller() == 64;
  if (pedal || m.isNoteOn() || m.isNoteOff()) {
    const Played p{it->out, m.channel(), pedal ? -1 : m.note()};
    std::erase(played_, p);
    if (pedal ? m.value() >= 64 : m.isNoteOn()) played_.push_back(p);
  }
  scratch_.clear();
  scratch_.push_back({it->out, std::move(m), it->id});
  sendLocked(scratch_);
}

void Engine::setInstrumentSend(InstrumentSend send) {
  std::lock_guard lock(mutex_);
  instrumentSend_ = std::move(send);
}

void Engine::instrumentReady(const std::string& instrument) {
  std::lock_guard lock(mutex_);
  scratch_.clear();
  for (const auto& t : rig_.tracks)
    if (!t.out.isPort() && t.out.instrument == instrument) Router::setup(t, rig_.profile(t.profile), scratch_);
  sendLocked(scratch_);
}

void Engine::sendLocked(const std::vector<Routed>& out) {
  for (const auto& r : out) {
    if (!r.sink.isPort()) {
      if (instrumentSend_ && !r.msg.isRealtime()) {
        instrumentSend_(r.sink.instrument, r.msg);
        sent_.fetch_add(1, std::memory_order_relaxed);
      }
      if (!r.track.empty()) ++trackCounts_[r.track];
      continue;
    }
    auto it = outputs_.find(r.sink.port);
    if (it != outputs_.end() && it->second->send(r.msg)) sent_.fetch_add(1, std::memory_order_relaxed);
    if (!r.track.empty() && !r.msg.isRealtime()) ++trackCounts_[r.track];  // lights: clock would keep them on
  }
}

bool Engine::sendTo(const PortRef& output, const Message& m) {
  std::lock_guard lock(mutex_);
  auto it = outputs_.find(output);
  return it != outputs_.end() && it->second->send(m);
}

std::vector<Engine::Received> Engine::takeSysex() {
  std::lock_guard lock(mutex_);
  return std::exchange(sysex_, {});
}

std::vector<int> Engine::takePerformanceRequests() {
  std::lock_guard lock(mutex_);
  return std::exchange(performanceRequests_, {});
}

std::vector<Engine::Received> Engine::takeNoteOns() {
  std::lock_guard lock(mutex_);
  return std::exchange(noteOns_, {});
}

std::uint32_t Engine::inputActivity(const PortRef& port) const {
  auto it = inputCounts_.find(port);
  return it == inputCounts_.end() ? 0 : it->second->load(std::memory_order_relaxed);
}

std::uint32_t Engine::trackActivity(const std::string& trackId) const {
  std::lock_guard lock(mutex_);
  auto it = trackCounts_.find(trackId);
  return it == trackCounts_.end() ? 0 : it->second;
}

void Engine::setRig(Rig rig) {
  resolvePorts(rig, inputList_, outputList_);
  // The copies and the old rig's destruction happen outside the lock the MIDI thread waits on.
  auto shared = std::make_shared<const Rig>(rig);
  Rig old;
  std::shared_ptr<const Rig> oldShared;
  std::unique_lock lock(mutex_);
  scratch_.clear();
  router_.rigChanged(rig_, rig, scratch_);
  old = std::exchange(rig_, std::move(rig));
  oldShared = std::exchange(shared_, std::move(shared));
  if (paused_) return;
  sendLocked(scratch_);
  // A sound chosen in Tormix (a track's program), and what was let go: the recorder records it, as
  // played (the rest has no track).
  const auto tapped = scratch_;
  lock.unlock();
  tap(tapped);
}

void Engine::setPaused(bool paused) {
  std::unique_lock lock(mutex_);
  if (paused == paused_) return;
  std::vector<Routed> released;
  scratch_.clear();
  if (paused) {
    router_.releaseAll(scratch_);  // notes and pedal still held
    released = scratch_;
    for (const auto& p : played_)
      scratch_.push_back({p.sink, p.note < 0 ? Message::cc(p.channel, 64, 0) : Message::noteOff(p.channel, p.note), {}});
    played_.clear();
    sendLocked(scratch_);
  } else {
    for (const auto& t : rig_.tracks) Router::setup(t, rig_.profile(t.profile), scratch_);
    sendLocked(scratch_);
  }
  paused_ = paused;
  lock.unlock();
  tap(released);
}

bool Engine::paused() const {
  std::lock_guard lock(mutex_);
  return paused_;
}

Rig Engine::rig() const {
  std::shared_ptr<const Rig> r;
  {
    std::lock_guard lock(mutex_);
    r = shared_;
  }
  return *r;  // copied without the lock
}

void Engine::sendSetup() {
  std::lock_guard lock(mutex_);
  scratch_.clear();
  for (const auto& t : rig_.tracks) Router::setup(t, rig_.profile(t.profile), scratch_);
  sendLocked(scratch_);
}

void Engine::panic() {
  std::lock_guard lock(mutex_);
  std::set<Sink> used;
  for (const auto& t : rig_.tracks) used.insert(t.out);
  scratch_.clear();
  router_.panic({used.begin(), used.end()}, scratch_);
  sendLocked(scratch_);
}

void Engine::playFromScreen(const Message& m) {
  Message timed = m;
  timed.time = platform::steadyNs();
  onMessage(PortRef{.name = std::string(kScreenKeyboard)}, timed);
}

void Engine::setControls(std::vector<MidiTrigger> controls) {
  std::lock_guard lock(mutex_);
  if (controls != controls_) controls_ = std::move(controls);
}

std::vector<Engine::Received> Engine::takeControls() {
  std::lock_guard lock(mutex_);
  return std::exchange(controlMsgs_, {});
}

void Engine::setPadBanks(std::vector<PadBankInput> inputs) {
  std::lock_guard lock(mutex_);
  padBanks_.set(std::move(inputs));
}

int Engine::padBank(const PortRef& port) const {
  std::lock_guard lock(mutex_);
  return padBanks_.bank(port);
}

void Engine::setInspecting(bool on) {
  std::vector<Routed> released;
  {
    std::lock_guard lock(mutex_);
    if (on == inspecting_) return;
    inspecting_ = on;
    inspected_.clear();
    if (on) {  // a key or button held now would never be let go
      triggersDown_.clear();
      scratch_.clear();
      router_.releaseAll(scratch_);
      sendLocked(scratch_);
      released = scratch_;
    }
  }
  tap(released);
}

std::vector<Engine::Inspected> Engine::takeInspected() {
  std::lock_guard lock(mutex_);
  return std::exchange(inspected_, {});
}

void Engine::setLearning(bool on) {
  std::lock_guard lock(mutex_);
  learning_ = on;
  if (on) learned_.reset();
}

bool Engine::learning() const {
  std::lock_guard lock(mutex_);
  return learning_;
}

std::optional<MidiTrigger> Engine::takeLearned() {
  std::lock_guard lock(mutex_);
  return std::exchange(learned_, std::nullopt);
}

std::vector<std::string> Engine::takeCommandRequests() {
  std::lock_guard lock(mutex_);
  return std::exchange(commandRequests_, {});
}

Engine::Stats Engine::stats() const {
  std::lock_guard lock(mutex_);
  return {received_.load(std::memory_order_relaxed), sent_.load(std::memory_order_relaxed), router_.heldNotes()};
}

}  // namespace tormix::midi
