#pragma once
// RtAudio's devices across the system's audio APIs (inside libaudio only).
//
// Windows: ASIO first, then WASAPI. Through ASIO an interface is one device with all its
// channels, at the buffer set in its driver; through WASAPI it is several stereo endpoints
// ("Main L/R (2- Quantum HD 8)"). Linux: PipeWire's JACK side, else ALSA. macOS: Core Audio.
//
// ASIO asks a driver by loading it, and a process holds one driver at a time (RtAudio keeps
// it in one global). So all ASIO work goes through here, one caller at a time, and while
// Tormix plays through ASIO (or for a few seconds after the last look) the ASIO devices
// come from the last look instead of being asked again.

#include <RtAudio.h>
#if defined(__linux__)
#include <jack/jack.h>
#endif

#include <condition_variable>
#include <functional>
#include <memory>
#include <thread>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tormix::audio::rt {

struct Device {
  RtAudio::Api api = RtAudio::UNSPECIFIED;
  RtAudio::DeviceInfo info;
};

// Every device of every API, ASIO's first. Linux: through PipeWire's JACK side when it runs
// (devices are shared with every other program), else ALSA (a device playing is Tormix's alone).
std::vector<Device> devices();

#if defined(__linux__)
// A device on the JACK side: PipeWire shows one as several JACK clients (the UR22: its outputs
// in one, its inputs in another, split channels in more); Tormix plays to the client with the
// most physical playback ports and records from the one with the most physical capture ports.
struct JackCard {
  std::string play, record;  // client names; empty: none that way
  unsigned outputs = 0, inputs = 0, rate = 0;
};
// The device of that name (as devices() names it), asked anew.
std::optional<JackCard> jackCard(const std::string& name);
// What PipeWire adds on each side of that device beyond a block, in frames (its headroom: 64
// on a USB device), now; nothing when it isn't there. PipeWire tells a device's latency as one
// block plus this, the block being the asking client's, so it changes with the graph's block.
struct JackExtra {
  unsigned play = 0, record = 0, rate = 0;
  bool hasPlay = false, hasRecord = false;
};
std::optional<JackExtra> jackExtra(const std::string& name);
// A JACK client of Tormix's (not activated): it asks PipeWire for `frames` at `rate` (the graph
// takes the smallest block any client asks for, and keeps it while a JACK client runs: one asking
// for more first would hold Tormix's stream at more); 0 for either asks for no block. Every
// JACK client of Tormix's is opened here (see pw::environmentLock). nullptr when no server runs.
jack_client_t* openJackClient(const char* name, unsigned frames = 0, unsigned rate = 0);
// A pattern (for jack_get_ports) of exactly one client's ports.
std::string jackClientPattern(const std::string& client);

// Makes a client's connections again when ports come: PipeWire takes a device's ports away
// and makes new ones when it hands the device to another program and gets it back (a DAW
// asking for it through ALSA), and the links to the old ones are gone with them. start()
// before jack_activate(); `link` runs on a thread of its own (JACK allows no connecting in
// its callbacks), a moment after the last port came, and connects what isn't (an existing
// link is no harm). stop() before the client is closed.
class Relinker {
 public:
  Relinker() = default;
  Relinker(const Relinker&) = delete;
  Relinker& operator=(const Relinker&) = delete;
  ~Relinker() { stop(); }
  void start(jack_client_t* client, std::function<void()> link);
  void stop();

 private:
  static void onPort(jack_port_id_t, int registered, void* self);
  std::function<void()> link_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  bool wanted_ = false;
  std::jthread thread_;
};
#endif

// An RtAudio for one API that keeps its warnings to itself (RtAudio prints them otherwise).
std::unique_ptr<RtAudio> make(RtAudio::Api api);

// Every device of `rt`'s API with its RtAudio id, in RtAudio's order, with twins numbered
// (numberTwins in devices.hpp). Settings and the app know a device by this name; opening one
// finds it again here.
std::vector<std::pair<unsigned, RtAudio::DeviceInfo>> namedDevices(RtAudio& rt);

// Whether this thread can use ASIO: its drivers need a single-threaded COM apartment.
bool asioHere();
// Held while opening or closing an ASIO stream (and by devices() while it asks the drivers).
std::unique_lock<std::mutex> asioLock();
// Tormix's open ASIO streams, counted (with asioLock held): while one plays, devices()
// doesn't ask the drivers. `info`: the device it opened, kept in the list.
void asioOpened(const RtAudio::DeviceInfo& info);
void asioClosed();
// Driver resets so far (a device switched off, its rate changed); an open stream that sees
// this change is gone.
long asioResets();

}  // namespace tormix::audio::rt
