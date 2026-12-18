#pragma once
// RtAudio's devices across the system's audio APIs (inside libaudio only).
//
// Windows: ASIO first, then WASAPI. Through ASIO an interface is one device with all its
// channels, at the buffer set in its driver; through WASAPI it is several stereo endpoints
// ("Main L/R (2- Quantum HD 8)"). Elsewhere: the one API RtAudio picks.
//
// ASIO asks a driver by loading it, and a process holds one driver at a time (RtAudio keeps
// it in one global). So all ASIO work goes through here, one caller at a time, and while
// Tormix plays through ASIO (or for a few seconds after the last look) the ASIO devices
// come from the last look instead of being asked again.

#include <RtAudio.h>

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace tormix::audio::rt {

struct Device {
  RtAudio::Api api = RtAudio::UNSPECIFIED;
  RtAudio::DeviceInfo info;
};

// Every device of every API, ASIO's first.
std::vector<Device> devices();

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
