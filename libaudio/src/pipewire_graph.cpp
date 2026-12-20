#include "pipewire_graph.hpp"

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>

#include <cstring>
#include <format>
#include <mutex>
#include <string_view>

#include "recent.hpp"
#include "tormix/platform/text.hpp"

namespace tormix::audio::pw {
namespace {

std::string_view lookup(const spa_dict* props, const char* key) {
  const char* v = spa_dict_lookup(props, key);
  return v ? std::string_view(v) : std::string_view{};
}

// A PipeWire id; 0 (no object) when it isn't one.
std::uint32_t number(std::string_view text) {
  const auto n = platform::parseUnsigned(text);
  return n && *n <= UINT32_MAX ? static_cast<std::uint32_t>(*n) : 0;
}

std::string trimmed(std::string_view s) { return std::string(platform::trim(s)); }

struct Look {
  pw_main_loop* loop = nullptr;
  pw_registry* registry = nullptr;
  pw_metadata* metadata = nullptr;
  spa_hook coreHook{}, registryHook{}, metadataHook{};
  int waitFor = -1;
  Graph graph;
};

int onProperty(void* data, std::uint32_t subject, const char* key, const char*, const char* value) {
  auto& look = *static_cast<Look*>(data);
  if (subject != PW_ID_CORE || !key || !value) return 0;
  if (std::strcmp(key, kDefaultSinkKey) == 0) look.graph.defaultSink = nameInJson(value);
  if (std::strcmp(key, kReplacedSinkKey) == 0) look.graph.replacedSink = nameInJson(value);
  return 0;
}

const pw_metadata_events kMetadataEvents = {.version = PW_VERSION_METADATA_EVENTS, .property = onProperty};

void onGlobal(void* data, std::uint32_t id, std::uint32_t, const char* type, std::uint32_t, const spa_dict* props) {
  auto& look = *static_cast<Look*>(data);
  if (!props) return;
  if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
    look.graph.nodes.push_back({.id = id,
                                .device = number(lookup(props, PW_KEY_DEVICE_ID)),
                                .name = std::string(lookup(props, PW_KEY_NODE_NAME)),
                                .description = std::string(lookup(props, PW_KEY_NODE_DESCRIPTION)),
                                .mediaClass = std::string(lookup(props, PW_KEY_MEDIA_CLASS))});
  } else if (std::strcmp(type, PW_TYPE_INTERFACE_Device) == 0) {
    auto name = trimmed(lookup(props, PW_KEY_DEVICE_DESCRIPTION));
    if (name.empty()) name = trimmed(lookup(props, PW_KEY_DEVICE_NICK));
    look.graph.devices[id] = std::move(name);
  } else if (!look.metadata && isDefaultMetadata(type, props)) {
    look.metadata = static_cast<pw_metadata*>(pw_registry_bind(look.registry, id, type, PW_VERSION_METADATA, 0));
    if (look.metadata) pw_metadata_add_listener(look.metadata, &look.metadataHook, &kMetadataEvents, &look);
  }
}

const pw_registry_events kRegistryEvents = {.version = PW_VERSION_REGISTRY_EVENTS, .global = onGlobal};

void onDone(void* data, std::uint32_t id, int seq) {
  auto& look = *static_cast<Look*>(data);
  if (id == PW_ID_CORE && seq == look.waitFor) pw_main_loop_quit(look.loop);
}

const pw_core_events kCoreEvents = {.version = PW_VERSION_CORE_EVENTS, .done = onDone};

// Runs the loop until the server has answered everything asked so far (or a second went by).
void roundTrip(Look& look, pw_core* core) {
  look.waitFor = pw_core_sync(core, PW_ID_CORE, 0);
  auto* loop = pw_main_loop_get_loop(look.loop);
  auto* timer = pw_loop_add_timer(
      loop, [](void* data, std::uint64_t) { pw_main_loop_quit(static_cast<pw_main_loop*>(data)); }, look.loop);
  timespec second{.tv_sec = 1, .tv_nsec = 0};
  pw_loop_update_timer(loop, timer, &second, nullptr, false);
  pw_main_loop_run(look.loop);
  pw_loop_destroy_source(loop, timer);
}

}  // namespace

bool Graph::belongsTo(const Node& node, std::string_view device) const {
  if (node.description == device) return true;
  const auto d = devices.find(node.device);
  return d != devices.end() && d->second == device;
}

std::unique_lock<std::mutex> environmentLock() {
  static std::mutex m;
  return std::unique_lock(m);
}

bool isDefaultMetadata(const char* type, const spa_dict* props) {
  return props && std::strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0 && lookup(props, PW_KEY_METADATA_NAME) == "default";
}

void init() {
  static std::once_flag once;
  std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

pw_context* makeContext(pw_loop* loop) {
  const auto env = environmentLock();
  return pw_context_new(loop, nullptr, 0);
}

pw_core* connect(pw_context* context) {
  const auto env = environmentLock();
  return pw_context_connect(context, nullptr, 0);
}

std::string nameJson(std::string_view name) { return name.empty() ? std::string{} : std::format("{{\"name\":\"{}\"}}", name); }

std::string nameInJson(std::string_view json) {
  constexpr std::string_view key = "\"name\"";
  auto at = json.find(key);
  if (at == std::string_view::npos) return {};
  at = json.find('"', json.find(':', at + key.size()));
  if (at == std::string_view::npos) return {};
  const auto end = json.find('"', at + 1);
  return end == std::string_view::npos ? std::string{} : std::string(json.substr(at + 1, end - at - 1));
}

namespace {

std::optional<Graph> graphNow() {
  init();
  Look look;
  look.loop = pw_main_loop_new(nullptr);
  if (!look.loop) return std::nullopt;
  pw_context* context = makeContext(pw_main_loop_get_loop(look.loop));
  pw_core* core = context ? connect(context) : nullptr;
  std::optional<Graph> out;
  if (core) {
    pw_core_add_listener(core, &look.coreHook, &kCoreEvents, &look);
    look.registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
    if (look.registry) {
      pw_registry_add_listener(look.registry, &look.registryHook, &kRegistryEvents, &look);
      roundTrip(look, core);                    // the objects
      if (look.metadata) roundTrip(look, core);  // the default output's metadata
      out = std::move(look.graph);
      if (look.metadata) {
        spa_hook_remove(&look.metadataHook);
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(look.metadata));
      }
      spa_hook_remove(&look.registryHook);
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(look.registry));
    }
    spa_hook_remove(&look.coreHook);
    pw_core_disconnect(core);
  }
  if (context) pw_context_destroy(context);
  pw_main_loop_destroy(look.loop);
  return out;
}

}  // namespace

std::optional<Graph> graph() {
  static Recent<std::optional<Graph>> recent(kKeepLook);
  return recent.get(graphNow);
}

}  // namespace tormix::audio::pw
