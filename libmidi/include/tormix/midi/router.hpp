#pragma once
// MIDI routing as pure logic: messages in, messages out, no I/O. The engine calls it
// on the MIDI thread; tests call it directly.
//
// The router remembers every note it has started (and the sustain pedal and pitch bend
// it has sent), so that:
//  - a Note Off always goes where its Note On went, even if transpose, key range or
//    routing changed while the key was held;
//  - nothing goes back to the device it came from (an input and output with the same
//    name), so a module with MIDI Thru can't make a feedback loop;
//  - when a track stops playing (disabled, muted, soloed out, rerouted, deleted), its
//    notes are released and its pedal and pitch bend are reset.

#include <string>
#include <utility>
#include <vector>

#include "tormix/midi/message.hpp"
#include "tormix/midi/rig.hpp"

namespace tormix::midi {

struct Routed {
  Sink sink;
  Message msg;
  std::string track;  // id of the track that produced it ("" for setup but its sound); not compared

  Routed(Sink s, Message m, std::string t = {}) : sink(std::move(s)), msg(std::move(m)), track(std::move(t)) {}
  bool operator==(const Routed& o) const { return sink == o.sink && msg == o.msg; }
};

class Router {
 public:
  // Routes one message from an input port. Appends what to send to `out`.
  void route(const Rig& rig, const PortRef& from, const Message& m, std::vector<Routed>& out);

  // The rig is about to change from `before` to `after`: releases what no longer plays,
  // and sends program/bank/volume/pan that are new or changed.
  void rigChanged(const Rig& before, const Rig& after, std::vector<Routed>& out);

  // Program/bank/volume/pan for one track, for when the rig loads or its output reconnects.
  // The profile (may be null) says which of them the device understands.
  static void setup(const Track& t, const InstrumentProfile* profile, std::vector<Routed>& out);

  // What of `sent` was let go of (notes, pedals, bends): all but the sound setup() gives a track.
  static std::vector<Routed> released(const std::vector<Routed>& sent);

  // Releases every held note, pedal and bend (e.g. when the engine stops).
  void releaseAll(std::vector<Routed>& out);

  // All Notes Off, All Sound Off and pedal up on all 16 channels of each sink, and
  // forgets what was held.
  void panic(const std::vector<Sink>& sinks, std::vector<Routed>& out);

  // The output went away: forget what was held on it without sending anything.
  void forgetSink(const Sink& sink);

  // The input went away (unplugged) with keys or the pedal down: releases what it held, or
  // those notes would ring, and the same keys from another keyboard couldn't sound.
  void releaseFrom(const PortRef& from, std::vector<Routed>& out);

  [[nodiscard]] std::size_t heldNotes() const { return held_.size(); }

 private:
  struct Held {
    PortRef from;
    int inChannel = 0;
    int inNote = 0;
    std::string track;
    Sink sink;
    int outChannel = 0;
    int outNote = 0;
  };
  struct Controls {  // per track and output channel
    std::string track;
    Sink sink;
    int channel = 0;
    bool sustain = false;
    bool bent = false;
    PortRef from;  // where the last pedal or bend came from
  };

  void noteOff(const PortRef& from, int ch, int note, int velocity, std::vector<Routed>& out);
  void release(const std::vector<std::size_t>& heldIdx, std::vector<std::size_t> ctlIdx, std::vector<Routed>& out);
  Controls& controls(const std::string& track, const Sink& sink, int ch);
  int sounding(const Sink& sink, int ch, int note) const;

  std::vector<Held> held_;
  std::vector<Controls> controls_;
};

}  // namespace tormix::midi
