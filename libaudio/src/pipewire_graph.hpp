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

struct pw_context;
struct pw_core;
struct pw_loop;
struct spa_dict;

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

  // Whether `node` is of the device called `device`: by its own description (its JACK
  // client's name) or its device's.
  [[nodiscard]] bool belongsTo(const Node& node, std::string_view device) const;
};

// At most kKeepLook old (a look is a connection and a few milliseconds); nothing when PipeWire
// isn't running or doesn't answer.
std::optional<Graph> graph();
// Keys of PipeWire's "default" metadata (on PW_ID_CORE); their values are nameJson()'s.
inline constexpr const char* kDefaultSinkKey = "default.audio.sink";                // the output in use
inline constexpr const char* kConfiguredSinkKey = "default.configured.audio.sink";  // the user's choice
// Beside them while Tormix's output is the default: the one it replaced, for other programs of
// Tormix's (tormix-cli, the tests), which see Tormix's output as the default.
inline constexpr const char* kReplacedSinkKey = "tormix.replaced.audio.sink";

// A default's value for a node ({"name":"alsa_output.usb-..."}), "" for none; and the name in
// one ("" when there is none). Node names hold no quotes or escapes.
std::string nameJson(std::string_view name);
std::string nameInJson(std::string_view json);

// Whether a registry global is the "default" metadata.
bool isDefaultMetadata(const char* type, const spa_dict* props);

// PipeWire's library set up, once per process: before any of its loops is made.
void init();
// A context on `loop`, and its connection to the server: nullptr when it can't be made, or
// PipeWire isn't running. Both under environmentLock().
pw_context* makeContext(pw_loop* loop);
pw_core* connect(pw_context* context);

// Held while Tormix's PipeWire and JACK clients are made, which read the environment, and
// while openJackClient sets PIPEWIRE_LATENCY in it: setenv beside a getenv on another thread
// is undefined.
std::unique_lock<std::mutex> environmentLock();

}  // namespace tormix::audio::pw
