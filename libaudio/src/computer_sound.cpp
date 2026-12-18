#include "tormix/audio/computer_sound.hpp"

#include <mutex>

#if defined(__linux__)
#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>

#include <cstring>

#include "jack_stream.hpp"
#include "pipewire_graph.hpp"
#endif

namespace tormix::audio::computer {

#if defined(__linux__)
namespace {

constexpr const char* kDefaultKey = "default.configured.audio.sink";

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

void onGlobal(void* data, std::uint32_t id, std::uint32_t, const char* type, std::uint32_t, const spa_dict* props) {
  auto& s = *static_cast<Sink*>(data);
  if (s.metadata || !props || std::strcmp(type, PW_TYPE_INTERFACE_Metadata) != 0) return;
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
      s->replaced = false;
    }
    if (s->node) pw_proxy_destroy(s->node);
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

bool openSink(const std::string& device) {
  std::scoped_lock lock(mutex);
  if (sink) return sink->device == device;
  static std::once_flag init;
  std::call_once(init, [] { pw_init(nullptr, nullptr); });
  auto* s = new Sink;
  s->device = device;
  s->loop = pw_thread_loop_new("tormix-computer", nullptr);
  s->context = s->loop ? pw_context_new(pw_thread_loop_get_loop(s->loop), nullptr, 0) : nullptr;
  if (!s->context || pw_thread_loop_start(s->loop) != 0) {
    destroy(s);
    return false;
  }
  pw_thread_loop_lock(s->loop);
  s->core = pw_context_connect(s->context, nullptr, 0);
  bool ok = false;
  if (s->core) {
    pw_core_add_listener(s->core, &s->coreHook, &kCoreEvents, s);
    s->registry = pw_core_get_registry(s->core, PW_VERSION_REGISTRY, 0);
    if (s->registry) pw_registry_add_listener(s->registry, &s->registryHook, &kRegistryEvents, s);
    roundTrip(*s);                    // the objects
    if (s->metadata) roundTrip(*s);  // the defaults
    // A sink of nothing but its monitor ports: Tormix reads those. Its volume (the system's
    // sound settings) applies to them too, so it works as anywhere else.
    auto* props = pw_properties_new("factory.name", "support.null-audio-sink", PW_KEY_NODE_NAME, kNodeName, PW_KEY_NODE_DESCRIPTION,
                                    "Tormix", PW_KEY_MEDIA_CLASS, "Audio/Sink", "audio.position", "FL,FR", "monitor.channel-volumes",
                                    "true", "object.linger", "false", "device.icon-name", "audio-card", nullptr);
    s->node = static_cast<pw_proxy*>(pw_core_create_object(s->core, "adapter", PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, &props->dict, 0));
    pw_properties_free(props);
    if (s->node) {
      roundTrip(*s);
      if (s->metadata) {
        // None chosen (PipeWire picked one), or Tormix's left from a crash: the one PipeWire had.
        s->before = pw::nameInJson(s->configured);
        if (s->before.empty() || s->before == kNodeName) s->before = pw::nameInJson(s->current);
        if (s->before == kNodeName) s->before.clear();
        setDefault(*s, std::string("{\"name\":\"") + kNodeName + "\"}");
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
  if (!openSink(device)) return false;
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

#else

bool open(const std::string&) { return false; }
void close(const std::string&) {}
std::string device() { return {}; }
std::string replacedDefault() { return {}; }

#endif

}  // namespace tormix::audio::computer
