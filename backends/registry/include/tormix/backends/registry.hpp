#pragma once
// Built-in backends and what each needs from the host system.

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "tormix/mixer/backend.hpp"
#include "tormix/platform/processes.hpp"

namespace tormix::backends {

struct BackendDescriptor {
  std::string id;           // "quantum"
  std::string displayName;  // "PreSonus/Fender Quantum (via Universal Control)"
  std::string shortName;    // "Quantum": a device switcher button before the device answers
  std::vector<platform::ProcessRule> processRules;
  // Empty when the backend is planned but not implemented yet.
  std::function<std::unique_ptr<IMixerBackend>(BackendOptions)> create;
};

[[nodiscard]] const std::vector<BackendDescriptor>& builtinBackends();
// By id; "system:<device>" (any audio interface, docs/INTERFACES.md) finds "system".
[[nodiscard]] const BackendDescriptor* findBackend(std::string_view id);
// The backend kind of an id ("system" for "system:<device>") and its options.
[[nodiscard]] std::string_view kindOf(std::string_view id);
[[nodiscard]] BackendOptions optionsFor(std::string_view id, BackendOptions base);
[[nodiscard]] std::string systemId(std::string_view device);  // "system:<device>"
// Audio devices a native backend controls (the Quantum, the Scarlett, the FLOW 8): not offered as
// "system" devices, by the device's name.
[[nodiscard]] bool nativeAudioDevice(std::string_view deviceName);
// The backend that drives a device of that name ("quantum", "scarlett2", "flow8"), or empty.
[[nodiscard]] std::string_view nativeBackendOf(std::string_view deviceName);

}  // namespace tormix::backends
