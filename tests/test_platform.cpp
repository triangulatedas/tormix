#include <doctest/doctest.h>

#include <algorithm>
#include <vector>

#include "oqm/mock/mock_backend.hpp"
#include "oqm/platform/processes.hpp"

#if defined(_WIN32)
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

using namespace oqm;
using namespace oqm::platform;

TEST_CASE("listProcesses finds this test process") {
  const auto procs = listProcesses();
  const int self = static_cast<int>(getpid());
  CHECK(std::ranges::any_of(procs, [&](const ProcessInfo& p) { return p.pid == self; }));
}

TEST_CASE("process rules") {
  const std::vector<ProcessInfo> procs{
      {.pid = 1, .name = "ucdaemon", .path = "/Library/Application Support/Presonus/ucdaemon"},
      {.pid = 2, .name = "Focusrite Control 2", .path = "/Applications/Focusrite Control 2.app/Contents/MacOS/Focusrite Control 2"},
  };
  const std::vector<ProcessRule> rules{
      {.displayName = "ucdaemon", .patterns = {"UCDAEMON"}, .kind = RuleKind::Required, .reason = ""},
      {.displayName = "FC2", .patterns = {"focusrite control 2"}, .kind = RuleKind::Conflicting, .reason = ""},
      {.displayName = "absent", .patterns = {"nothing-like-this"}, .kind = RuleKind::Required, .reason = ""},
      {.displayName = "absent conflict", .patterns = {"nothing-like-this"}, .kind = RuleKind::Conflicting, .reason = ""},
  };
  const auto r = checkRules(rules, procs);
  REQUIRE(r.size() == 4);
  CHECK(r[0].ok);       // required + running
  CHECK_FALSE(r[1].ok); // conflicting + running
  CHECK_FALSE(r[2].ok); // required + missing
  CHECK(r[3].ok);       // conflicting + missing
}

TEST_CASE("mock backend confirms sets and rejects unknown params") {
  auto backend = mock::createMockBackend();
  REQUIRE(backend->start());
  std::vector<BackendEvent> ev;
  // The mock also sends moving meters on every poll; this test is about the other events.
  auto pollWithoutMeters = [&] {
    backend->poll(ev);
    std::erase_if(ev, [](const BackendEvent& e) {
      return std::holds_alternative<MetersEvent>(e) || std::holds_alternative<ScenesEvent>(e);
    });
  };
  pollWithoutMeters();
  REQUIRE(ev.size() == 1);
  REQUIRE(std::holds_alternative<ConnectedEvent>(ev[0]));
  const auto deviceId = std::get<ConnectedEvent>(ev[0]).model.info.id;

  ev.clear();
  REQUIRE(backend->set(deviceId, "input.3.phantom", 1.0f));
  CHECK_FALSE(backend->set(deviceId, "input.99.phantom", 1.0f));
  CHECK_FALSE(backend->set("other-device", "input.3.phantom", 1.0f));
  pollWithoutMeters();
  REQUIRE(ev.size() == 1);
  const auto& change = std::get<ValueChangedEvent>(ev[0]);
  CHECK(change.paramId == "input.3.phantom");
  CHECK(std::get<float>(change.value) == 1.0f);
}

TEST_CASE("mock backend stores, recalls and deletes scenes") {
  auto backend = mock::createMockBackend();
  REQUIRE(backend->start());
  std::vector<BackendEvent> ev;
  backend->poll(ev);
  const auto deviceId = std::get<ConnectedEvent>(ev[0]).model.info.id;
  REQUIRE(backend->set(deviceId, "input.3.phantom", 0.0f));
  REQUIRE(backend->storeScene("Test"));
  REQUIRE(backend->set(deviceId, "input.3.phantom", 1.0f));
  ev.clear();
  REQUIRE(backend->recallScene("Test"));
  backend->poll(ev);
  bool restored = false;
  for (const auto& e : ev)
    if (const auto* c = std::get_if<ValueChangedEvent>(&e); c && c->paramId == "input.3.phantom")
      restored = std::get<float>(c->value) == 0.0f;
  CHECK(restored);
  REQUIRE(backend->deleteScene("Test"));
  CHECK_FALSE(backend->recallScene("Test"));
}
