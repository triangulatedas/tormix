#include "tormix/audio/computer_sound.hpp"

#include <mutex>
#include <utility>

#if defined(__linux__)
#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "jack_stream.hpp"
#include "pipewire_graph.hpp"
#endif

namespace tormix::audio::computer {

#if defined(__linux__)
namespace {

constexpr const char* kDefaultKey = "default.configured.audio.sink";
// Beside it while Tormix's output is the default: the one it replaced, for other programs of
// Tormix's (tormix-cli, the tests), which ask PipeWire for the default output (pipewire_graph).
constexpr const char* kReplacedKey = "tormix.replaced.audio.sink";

// The output and the connection to PipeWire that keeps it (PipeWire takes a node away with the
// connection that made it: should Tormix crash, its output goes too).
struct Sink {
  pw_thread_loop* loop = nullptr;
  pw_context* context = nullptr;
  pw_core* core = nullptr;
  pw_registry* registry = nullptr;
  pw_metadata* metadata = nullptr;
  pw_proxy* node = nullptr;
  spa_hook coreHook{}, registryHook{}, metadataHook{};
  int waitFor = -1;
  bool answered = false;
  std::string device;
  std::string configured;  // the user's chosen default before Tormix's (its JSON); empty: none chosen
  std::string current;     // the default now (its JSON)
  bool replaced = false;   // Tormix's output is the default
  std::string before;      // the default's node name before Tormix's (replacedDefault())

  // Volumes (the loop's thread writes them, the app reads them): under volumeMutex, never
  // `mutex` (open() holds that while it waits for the loop).
  std::mutex volumeMutex;
  spa_hook nodeHook{};
  std::optional<Volume> sent;     // what Tormix last set on its output
  std::optional<Volume> changed;  // set on its output by another (the desktop), not yet taken
  // The interface's own output (its sink node), for interfaceVolume().
  std::string interfaceNode;
  pw_proxy* interface = nullptr;
  spa_hook interfaceHook{};
  std::optional<Volume> interfaceVolume;
};

std::mutex mutex;
Sink* sink = nullptr;  // under `mutex`

int onProperty(void* data, std::uint32_t subject, const char* key, const char*, const char* value) {
  auto& s = *static_cast<Sink*>(data);
  if (subject != PW_ID_CORE || !key) return 0;
  // Until Tormix sets its own: the user's choice, kept to give back.
  if (std::strcmp(key, kDefaultKey) == 0 && !s.replaced) s.configured = value ? value : "";
  if (std::strcmp(key, "default.audio.sink") == 0) s.current = value ? value : "";
  return 0;
}
const pw_metadata_events kMetadataEvents = {.version = PW_VERSION_METADATA_EVENTS, .property = onProperty};

// A node's Props: its volume (the loudest channel's, linear) and mute, where it has them.
void readProps(const spa_pod* param, std::optional<Volume>& into) {
  if (!param || !spa_pod_is_object_type(param, SPA_TYPE_OBJECT_Props)) return;
  Volume v = into.value_or(Volume{});
  bool found = false;
  const auto* object = reinterpret_cast<const spa_pod_object*>(param);
  const spa_pod_prop* prop = nullptr;
  SPA_POD_OBJECT_FOREACH(object, prop) {
    if (prop->key == SPA_PROP_channelVolumes) {
      float volumes[64];
      const auto n = spa_pod_copy_array(&prop->value, SPA_TYPE_Float, volumes, 64);
      if (n > 0) {
        v.linear = *std::max_element(volumes, volumes + n);
        found = true;
      }
    } else if (prop->key == SPA_PROP_mute) {
      bool m = false;
      if (spa_pod_get_bool(&prop->value, &m) >= 0) {
        v.mute = m;
        found = true;
      }
    }
  }
  if (found) into = v;
}

void onSinkParam(void* data, int, std::uint32_t id, std::uint32_t, std::uint32_t, const spa_pod* param) {
  auto& s = *static_cast<Sink*>(data);
  if (id != SPA_PARAM_Props) return;
  std::optional<Volume> now;
  readProps(param, now);
  std::scoped_lock lock(s.volumeMutex);
  // Before Tormix has set it (its fader's level) nothing is taken: its own setting comes back
  // too, and is no change.
  if (!now || !s.sent) return;
  if (std::abs(now->linear - s.sent->linear) > 1e-4f || now->mute != s.sent->mute) {
    s.changed = *now;
    s.sent = *now;
  }
}
const pw_node_events kSinkEvents = {.version = PW_VERSION_NODE_EVENTS, .param = onSinkParam};

void onInterfaceParam(void* data, int, std::uint32_t id, std::uint32_t, std::uint32_t, const spa_pod* param) {
  auto& s = *static_cast<Sink*>(data);
  if (id != SPA_PARAM_Props) return;
  std::scoped_lock lock(s.volumeMutex);
  readProps(param, s.interfaceVolume);
}
const pw_node_events kInterfaceEvents = {.version = PW_VERSION_NODE_EVENTS, .param = onInterfaceParam};

void onGlobal(void* data, std::uint32_t id, std::uint32_t, const char* type, std::uint32_t, const spa_dict* props) {
  auto& s = *static_cast<Sink*>(data);
  if (!props) return;
  if (!s.interface && !s.interfaceNode.empty() && std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
    const char* name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    if (name && s.interfaceNode == name) {
      s.interface = static_cast<pw_proxy*>(pw_registry_bind(s.registry, id, type, PW_VERSION_NODE, 0));
      if (s.interface) {
        pw_node_add_listener(reinterpret_cast<pw_node*>(s.interface), &s.interfaceHook, &kInterfaceEvents, &s);
        std::uint32_t ids[] = {SPA_PARAM_Props};
        pw_node_subscribe_params(reinterpret_cast<pw_node*>(s.interface), ids, 1);
      }
    }
    return;
  }
  if (s.metadata || std::strcmp(type, PW_TYPE_INTERFACE_Metadata) != 0) return;
  const char* name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
  if (!name || std::strcmp(name, "default") != 0) return;
  s.metadata = static_cast<pw_metadata*>(pw_registry_bind(s.registry, id, type, PW_VERSION_METADATA, 0));
  if (s.metadata) pw_metadata_add_listener(s.metadata, &s.metadataHook, &kMetadataEvents, &s);
}
const pw_registry_events kRegistryEvents = {.version = PW_VERSION_REGISTRY_EVENTS, .global = onGlobal};

void onDone(void* data, std::uint32_t id, int seq) {
  auto& s = *static_cast<Sink*>(data);
  if (id == PW_ID_CORE && seq == s.waitFor) {
    s.answered = true;
    pw_thread_loop_signal(s.loop, false);
  }
}
const pw_core_events kCoreEvents = {.version = PW_VERSION_CORE_EVENTS, .done = onDone};

// With the loop locked: until PipeWire has answered everything asked so far (or a second went by).
void roundTrip(Sink& s) {
  s.answered = false;
  s.waitFor = pw_core_sync(s.core, PW_ID_CORE, 0);
  while (!s.answered)
    if (pw_thread_loop_timed_wait(s.loop, 1) != 0) break;
}

void setDefault(Sink& s, const std::string& json) {
  if (!s.metadata) return;
  pw_metadata_set_property(s.metadata, PW_ID_CORE, kDefaultKey, json.empty() ? nullptr : "Spa:String:JSON",
                           json.empty() ? nullptr : json.c_str());
}

void destroy(Sink* s) {
  if (s->loop) pw_thread_loop_lock(s->loop);
  if (s->core) {
    if (s->replaced) {
      // The user's choice back; when it was Tormix's already (left from a crash), none: PipeWire picks.
      const bool mine = pw::nameInJson(s->configured) == kNodeName;
      setDefault(*s, mine ? std::string{} : s->configured);
      if (s->metadata) pw_metadata_set_property(s->metadata, PW_ID_CORE, kReplacedKey, nullptr, nullptr);
      s->replaced = false;
    }
    if (s->interface) {
      spa_hook_remove(&s->interfaceHook);
      pw_proxy_destroy(s->interface);
    }
    if (s->node) {
      spa_hook_remove(&s->nodeHook);
      pw_proxy_destroy(s->node);
    }
    roundTrip(*s);
    if (s->metadata) {
      spa_hook_remove(&s->metadataHook);
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(s->metadata));
    }
    if (s->registry) {
      spa_hook_remove(&s->registryHook);
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(s->registry));
    }
    spa_hook_remove(&s->coreHook);
    pw_core_disconnect(s->core);
  }
  if (s->loop) pw_thread_loop_unlock(s->loop);
  if (s->loop) pw_thread_loop_stop(s->loop);
  if (s->context) pw_context_destroy(s->context);
  if (s->loop) pw_thread_loop_destroy(s->loop);
  delete s;
}

bool openSink(const std::string& device, const std::string& interfaceNode) {
  std::scoped_lock lock(mutex);
  if (sink) return sink->device == device;
  static std::once_flag init;
  std::call_once(init, [] { pw_init(nullptr, nullptr); });
  auto* s = new Sink;
  s->device = device;
  s->interfaceNode = interfaceNode;
  s->loop = pw_thread_loop_new("tormix-computer", nullptr);
  if (s->loop) {
    const auto env = pw::environmentLock();
    s->context = pw_context_new(pw_thread_loop_get_loop(s->loop), nullptr, 0);
  }
  if (!s->context || pw_thread_loop_start(s->loop) != 0) {
    destroy(s);
    return false;
  }
  pw_thread_loop_lock(s->loop);
  {
    const auto env = pw::environmentLock();
    s->core = pw_context_connect(s->context, nullptr, 0);
  }
  bool ok = false;
  if (s->core) {
    pw_core_add_listener(s->core, &s->coreHook, &kCoreEvents, s);
    s->registry = pw_core_get_registry(s->core, PW_VERSION_REGISTRY, 0);
    if (s->registry) pw_registry_add_listener(s->registry, &s->registryHook, &kRegistryEvents, s);
    roundTrip(*s);                    // the objects
    if (s->metadata) roundTrip(*s);  // the defaults
    // A sink of nothing but its monitor ports: Tormix reads those. Its volume (the system's
    // sound settings, the volume keys) doesn't touch the sound: it is the Play 1/2 fader's
    // (syncVolume), which Tormix applies.
    auto* props = pw_properties_new("factory.name", "support.null-audio-sink", PW_KEY_NODE_NAME, kNodeName, PW_KEY_NODE_DESCRIPTION,
                                    "Tormix", PW_KEY_MEDIA_CLASS, "Audio/Sink", "audio.position", "FL,FR", "monitor.channel-volumes",
                                    "false", "object.linger", "false", "device.icon-name", "audio-card", nullptr);
    s->node = static_cast<pw_proxy*>(pw_core_create_object(s->core, "adapter", PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, &props->dict, 0));
    pw_properties_free(props);
    if (s->node) {
      pw_node_add_listener(reinterpret_cast<pw_node*>(s->node), &s->nodeHook, &kSinkEvents, s);
      std::uint32_t ids[] = {SPA_PARAM_Props};
      pw_node_subscribe_params(reinterpret_cast<pw_node*>(s->node), ids, 1);
      roundTrip(*s);
      if (s->metadata) {
        // None chosen (PipeWire picked one), or Tormix's left from a crash: the one PipeWire had.
        s->before = pw::nameInJson(s->configured);
        if (s->before.empty() || s->before == kNodeName) s->before = pw::nameInJson(s->current);
        if (s->before == kNodeName) s->before.clear();
        setDefault(*s, std::string("{\"name\":\"") + kNodeName + "\"}");
        const std::string before = s->before.empty() ? std::string{} : "{\"name\":\"" + s->before + "\"}";
        pw_metadata_set_property(s->metadata, PW_ID_CORE, kReplacedKey, before.empty() ? nullptr : "Spa:String:JSON",
                                 before.empty() ? nullptr : before.c_str());
        s->replaced = true;
        roundTrip(*s);
      }
      ok = true;
    }
  }
  pw_thread_loop_unlock(s->loop);
  if (!ok) {
    destroy(s);
    return false;
  }
  sink = s;
  return true;
}

}  // namespace

bool open(const std::string& device) {
  // The interface's own output node: the sink whose JACK client Tormix plays to. Looked up
  // before `mutex` is taken: the device list asks replacedDefault(), which takes it.
  std::string interfaceNode;
  if (const auto card = rt::jackCard(device); card && !card->play.empty())
    if (const auto graph = pw::graph())
      for (const auto& n : graph->nodes)
        if (n.description == card->play && n.mediaClass == "Audio/Sink") interfaceNode = n.name;
  if (!openSink(device, interfaceNode)) return false;
  // A stream already playing on the device (the instruments') takes it in now.
  rt::JackStream::connectComputer(device);
  return true;
}

void close(const std::string& device) {
  Sink* s = nullptr;
  {
    std::scoped_lock lock(mutex);
    if (!sink || sink->device != device) return;
    s = sink;
    sink = nullptr;
  }
  destroy(s);
}

std::string device() {
  std::scoped_lock lock(mutex);
  return sink ? sink->device : std::string{};
}

std::string replacedDefault() {
  std::scoped_lock lock(mutex);
  return sink && sink->replaced ? sink->before : std::string{};
}

void setVolume(Volume v) {
  std::scoped_lock lock(mutex);
  if (!sink || !sink->node) return;
  {
    std::scoped_lock vlock(sink->volumeMutex);
    sink->sent = v;
    sink->changed.reset();  // the fader's, newer than what the desktop set before
  }
  pw_thread_loop_lock(sink->loop);
  std::uint8_t buffer[512];
  spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
  spa_pod_frame frame;
  spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
  const float volumes[2] = {v.linear, v.linear};
  spa_pod_builder_prop(&b, SPA_PROP_channelVolumes, 0);
  spa_pod_builder_array(&b, sizeof(float), SPA_TYPE_Float, 2, volumes);
  spa_pod_builder_prop(&b, SPA_PROP_mute, 0);
  spa_pod_builder_bool(&b, v.mute);
  const auto* pod = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));
  pw_node_set_param(reinterpret_cast<pw_node*>(sink->node), SPA_PARAM_Props, 0, pod);
  pw_thread_loop_unlock(sink->loop);
}

std::optional<Volume> takeVolumeChange() {
  std::scoped_lock lock(mutex);
  if (!sink) return std::nullopt;
  std::scoped_lock vlock(sink->volumeMutex);
  return std::exchange(sink->changed, std::nullopt);
}

std::optional<Volume> interfaceVolume() {
  std::scoped_lock lock(mutex);
  if (!sink) return std::nullopt;
  std::scoped_lock vlock(sink->volumeMutex);
  return sink->interfaceVolume;
}

#else

bool open(const std::string&) { return false; }
void setVolume(Volume) {}
std::optional<Volume> takeVolumeChange() { return std::nullopt; }
std::optional<Volume> interfaceVolume() { return std::nullopt; }
void close(const std::string&) {}
std::string device() { return {}; }
std::string replacedDefault() { return {}; }

#endif

}  // namespace tormix::audio::computer
