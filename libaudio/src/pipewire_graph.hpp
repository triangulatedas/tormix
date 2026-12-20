#pragma once
// What PipeWire has (Linux, inside libaudio only): its audio nodes, the devices they belong to
// and the default output. Tormix plays through PipeWire's JACK side, where a device shows as
// several clients (the UR22: one for its outputs, one for its inputs, more for split
// channels); this tells which belong together.

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio::pw {

struct Node {
  std::uint32_t id = 0;
  std::uint32_t device = 0;  // 0: a node of no device (an app, a filter)
  std::string name;          // node.name ("alsa_output.usb-...")
  std::string description;   // node.description: the name of its client on the JACK side
  std::string mediaClass;    // media.class ("Audio/Sink", "Audio/Source")
};

struct Graph {
  std::vector<Node> nodes;
  std::map<std::uint32_t, std::string> devices;  // id: device.description ("Steinberg UR22mkII")
  std::string defaultSink;                       // node.name of the default output
  std::string replacedSink;                      // while Tormix's output is the default: the one it replaced
};

// Asked anew each time (a few milliseconds); nothing when PipeWire isn't running or doesn't answer.
std::optional<Graph> graph();
// The name in a default's value ({"name":"alsa_output.usb-..."}); empty when there is none.
std::string nameInJson(std::string_view json);

// Held while Tormix's PipeWire and JACK clients are made, which read the environment, and
// while openJackClient sets PIPEWIRE_LATENCY in it: setenv beside a getenv on another thread
// is undefined.
std::unique_lock<std::mutex> environmentLock();

}  // namespace tormix::audio::pw
