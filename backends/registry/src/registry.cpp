#include "tormix/backends/registry.hpp"

#include <algorithm>

#include "tormix/mock/mock_backend.hpp"
#include "tormix/quantum/quantum_backend.hpp"
#include "tormix/scarlett2/scarlett2_backend.hpp"

namespace tormix::backends {

using platform::ProcessRule;
using platform::RuleKind;

namespace {

// Focusrite's own apps hold the Scarlett's USB control interface while they run.
std::vector<ProcessRule> focusriteRules() {
  return {
      ProcessRule{.displayName = "Focusrite Control 2",
                  .patterns = {"Focusrite Control 2"},
                  .kind = RuleKind::Conflicting,
                  .reason = "holds the Scarlett's USB control interface; Tormix lets go of it while it runs"},
      ProcessRule{.displayName = "Focusrite Control (legacy)",
                  .patterns = {"FocusriteControlServer", "Focusrite Control.app"},
                  .kind = RuleKind::Conflicting,
                  .reason = "holds the Scarlett's USB control interface; Tormix lets go of it while it runs"},
  };
}

}  // namespace

const std::vector<BackendDescriptor>& builtinBackends() {
  static const std::vector<BackendDescriptor> list{
      {
          .id = "quantum",
          .displayName = "PreSonus/Fender Quantum (via Universal Control)",
          .shortName = "Quantum",
          .processRules =
              {
                  ProcessRule{.displayName = "ucdaemon (Universal Control service)",
                              .patterns = {"ucdaemon"},
                              .kind = RuleKind::Required,
                              .reason = "owns the USB connection to the Quantum; install/start Universal Control"},
                  ProcessRule{.displayName = "Universal Control app",
                              .patterns = {"Universal Control.app", "Universal Control.exe"},
                              .kind = RuleKind::Info,
                              .reason = "can stay open; changes sync both ways"},
              },
          .create = [](BackendOptions o) { return quantum::createQuantumBackend(std::move(o)); },
      },
      {
          .id = "scarlett2",
          .displayName = "Focusrite Scarlett 2nd gen (direct USB)",
          .shortName = "Scarlett",
          .processRules = focusriteRules(),
          .create = [](BackendOptions o) { return scarlett2::createScarlett2Backend(std::move(o), focusriteRules()); },
      },
      {
          .id = "mock",
          .displayName = "Mock mixer (no hardware)",
          .shortName = "Mock",
          .processRules = {},
          .create = [](BackendOptions o) { return mock::createMockBackend(std::move(o)); },
      },
  };
  return list;
}

const BackendDescriptor* findBackend(std::string_view id) {
  const auto& list = builtinBackends();
  auto it = std::ranges::find(list, id, &BackendDescriptor::id);
  return it == list.end() ? nullptr : &*it;
}

}  // namespace tormix::backends
