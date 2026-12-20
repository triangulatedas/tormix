#include "tormix/backends/registry.hpp"

#include <algorithm>

#include "tormix/flow8/flow8_backend.hpp"
#include "tormix/mock/mock_backend.hpp"
#include "tormix/quantum/quantum_backend.hpp"
#include "tormix/quantum/usb_backend.hpp"
#include "tormix/scarlett2/scarlett2_backend.hpp"
#include "tormix/system/system_backend.hpp"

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
#ifdef __linux__
      // No Universal Control on Linux: Tormix talks to the Quantum's USB control interface itself.
      {
          .id = "quantum",
          .displayName = "PreSonus/Fender Quantum (direct USB)",
          .shortName = "Quantum",
          .processRules = {},
          .create = [](BackendOptions o) { return quantum::createQuantumUsbBackend(std::move(o)); },
      },
#else
      {
          .id = "quantum",
          .displayName = "PreSonus/Fender Quantum (via Universal Control)",
          .shortName = "Quantum",
          .processRules =
              {
                  ProcessRule{.displayName = "ucdaemon (Universal Control service)",
                              // Windows: the "PreSonus Hardware Access Service" plays ucdaemon's part.
                              .patterns = {"ucdaemon", "PreSonusHardwareAccessService"},
                              .kind = RuleKind::Required,
                              .reason = "owns the USB connection to the Quantum; install/start Universal Control"},
                  ProcessRule{.displayName = "Universal Control app",
                              .patterns = {"Universal Control.app", "Universal Control.exe"},
                              .kind = RuleKind::Info,
                              .reason = "can stay open; changes sync both ways"},
              },
          .create = [](BackendOptions o) { return quantum::createQuantumBackend(std::move(o)); },
      },
#endif
      {
          .id = "scarlett2",
          .displayName = "Focusrite Scarlett 2nd gen (direct USB)",
          .shortName = "Scarlett",
          .processRules = focusriteRules(),
          .create = [](BackendOptions o) { return scarlett2::createScarlett2Backend(std::move(o), focusriteRules()); },
      },
      {
          .id = "flow8",
          .displayName = "Behringer FLOW 8 (USB MIDI)",
          .shortName = "FLOW 8",
          .processRules = {},
          .create = [](BackendOptions o) { return flow8::createFlow8Backend(std::move(o)); },
      },
      {
          .id = "system",
          .displayName = "Audio interface (through the system's audio, Tormix's software mixer)",
          .shortName = "Audio",
          .processRules = {},
          .create = [](BackendOptions o) { return system::createSystemBackend(std::move(o)); },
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
  const auto kind = kindOf(id);
  if (kind == "system" && id == "system") return nullptr;  // only with a device
  auto it = std::ranges::find(list, kind, &BackendDescriptor::id);
  return it == list.end() ? nullptr : &*it;
}

std::string_view kindOf(std::string_view id) {
  if (id.starts_with("system:")) return "system";
  return id;
}

BackendOptions optionsFor(std::string_view id, BackendOptions base) {
  if (id.starts_with("system:")) base.device = std::string(id.substr(7));
  return base;
}

std::string systemId(std::string_view device) { return "system:" + std::string(device); }

bool nativeAudioDevice(std::string_view name) { return !nativeBackendOf(name).empty(); }

std::string_view nativeBackendOf(std::string_view name) {
  // The Quantum (Universal Control) and the Scarlett 18i20 2nd gen (its USB control): Tormix
  // drives their own mixers. Other Scarletts (the 6i6 and 18i8 2nd gen too, until they have a
  // model in scarlett2) are plain devices, so they get the software mixer meanwhile.
  if (name.contains("Quantum")) return "quantum";
  if (name.contains("Scarlett") && name.contains("18i20 USB")) return "scarlett2";
  if (flow8::isFlow8(name)) return "flow8";
#ifdef _WIN32
  // On Windows the Scarlett's devices carry its driver's name ("Focusrite USB ASIO",
  // "Speakers (Focusrite USB Audio)"): native when the Focusrite device plugged in is a model
  // scarlett2 drives. (A second, other Scarlett next to it would count as native too.)
  if (name.contains("Focusrite USB") && scarlett2::knownModelPlugged()) return "scarlett2";
#endif
  return {};
}

}  // namespace tormix::backends
