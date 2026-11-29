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
[[nodiscard]] const BackendDescriptor* findBackend(std::string_view id);

}  // namespace tormix::backends
