// The Quantum backend against a fake ucdaemon on 127.0.0.1: a TCP listener that speaks UCNET
// (tormix/quantum/ucnet.hpp builds and splits its packets) and a UDP socket for the meters.
#include <atomic>
#include <doctest/doctest.h>

#include <chrono>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include "tormix/quantum/quantum_backend.hpp"
#include "tormix/quantum/ucnet.hpp"
#include "wait_event.hpp"

using namespace tormix;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using tormix::test::waitEvent;

namespace {

constexpr std::uint8_t kDaemon = 0x01;  // the fake daemon's client byte (any)

// The few socket calls that differ between Winsock and POSIX.
#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
struct Winsock {
  Winsock() {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
  }
  ~Winsock() { WSACleanup(); }
};
void closeSocket(Socket s) { ::closesocket(s); }
int pollOne(Socket s, int timeoutMs) {
  WSAPOLLFD p{s, POLLRDNORM, 0};
  return ::WSAPoll(&p, 1, timeoutMs);
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
struct Winsock {};
void closeSocket(Socket s) { ::close(s); }
int pollOne(Socket s, int timeoutMs) {
  pollfd p{s, POLLIN, 0};
  return ::poll(&p, 1, timeoutMs);
}
#endif

class FakeDaemon {
 public:
  FakeDaemon() {
    listen_ = ::socket(AF_INET, SOCK_STREAM, 0);
    const int one = 1;
    ::setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    REQUIRE(::bind(listen_, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
    REQUIRE(::listen(listen_, 4) == 0);
    socklen_t len = sizeof a;
    ::getsockname(listen_, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    udp_ = ::socket(AF_INET, SOCK_DGRAM, 0);
  }
  ~FakeDaemon() {
    closeClient();
    closeSocket(listen_);
    closeSocket(udp_);
  }
  FakeDaemon(const FakeDaemon&) = delete;
  FakeDaemon& operator=(const FakeDaemon&) = delete;

  [[nodiscard]] std::uint16_t port() const { return port_; }

  bool accept(std::chrono::milliseconds timeout) {
    if (pollOne(listen_, static_cast<int>(timeout.count())) != 1) return false;
    client_ = ::accept(listen_, nullptr, nullptr);
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    ::setsockopt(client_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    return client_ != kNoSocket;
  }
  void closeClient() {
    if (client_ != kNoSocket) closeSocket(client_);
    client_ = kNoSocket;
  }

  void send(const ucnet::Packet& p) {
    const auto wire = ucnet::encode(p);
    REQUIRE_FALSE(wire.empty());
    std::size_t sent = 0;
    while (sent < wire.size()) {
      const auto n = ::send(client_, reinterpret_cast<const char*>(wire.data() + sent),
                            static_cast<int>(wire.size() - sent), 0);
      REQUIRE(n > 0);
      sent += static_cast<std::size_t>(n);
    }
  }
  void sendJson(const nlohmann::json& j) { send(ucnet::makeJson(kDaemon, 0x6a, j.dump())); }

  // The first packet from the backend that `match` takes, reading until `timeout`; earlier
  // ones that don't match stay for later calls.
  std::optional<ucnet::Packet> waitFor(const std::function<bool(const ucnet::Packet&)>& match,
                                       std::chrono::milliseconds timeout = 3s) {
    const auto until = Clock::now() + timeout;
    while (true) {
      for (auto it = got_.begin(); it != got_.end(); ++it)
        if (match(*it)) {
          auto p = std::move(*it);
          got_.erase(it);
          return p;
        }
      if (Clock::now() >= until) return std::nullopt;
      if (pollOne(client_, 10) != 1) continue;
      std::byte buf[4096];
      const auto n = ::recv(client_, reinterpret_cast<char*>(buf), static_cast<int>(sizeof buf), 0);
      if (n <= 0) return std::nullopt;
      decoder_.feed(std::span(buf, static_cast<std::size_t>(n)));
      while (auto packet = decoder_.next()) {
        if (packet->type == "UM" && packet->payload.size() >= 2)
          udpPort_ = static_cast<std::uint16_t>(std::to_integer<unsigned>(packet->payload[0]) |
                                                (std::to_integer<unsigned>(packet->payload[1]) << 8));
        got_.push_back(std::move(*packet));
      }
    }
  }
  std::optional<ucnet::Packet> waitForType(std::string_view type, std::chrono::milliseconds timeout = 3s) {
    return waitFor([&](const ucnet::Packet& p) { return p.type == type; }, timeout);
  }

  // An "MS" meter datagram to the port the backend announced.
  void sendMeters(std::uint16_t offset, const std::vector<std::uint16_t>& levels) {
    REQUIRE(udpPort_ != 0);
    std::vector<std::uint8_t> d{'U', 'C', 0, 1, 0, 0, 'M', 'S', 0, 0, 0, 0, 'l', 'e', 'v', 'l'};
    auto u16 = [&](std::uint16_t v) {
      d.push_back(static_cast<std::uint8_t>(v & 0xff));
      d.push_back(static_cast<std::uint8_t>(v >> 8));
    };
    u16(offset);
    u16(static_cast<std::uint16_t>(levels.size()));
    for (auto l : levels) u16(l);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(udpPort_);
    REQUIRE(::sendto(udp_, reinterpret_cast<const char*>(d.data()), static_cast<int>(d.size()), 0,
                     reinterpret_cast<sockaddr*>(&a), sizeof a) == static_cast<int>(d.size()));
  }

 private:
  [[maybe_unused]] Winsock winsock_;  // first member (empty off Windows): up before the sockets, down after them
  Socket listen_ = kNoSocket, client_ = kNoSocket, udp_ = kNoSocket;
  std::uint16_t port_ = 0, udpPort_ = 0;
  ucnet::StreamDecoder decoder_;
  std::vector<ucnet::Packet> got_;
};

const char* kSynchronize = R"({
  "id": "Synchronize",
  "children": {
    "global": {"values": {"dim": 0.0}},
    "line": {"children": {
      "ch1": {"values": {"chnum": "In  1", "username": "Synth L", "volume": 0.5, "mute": 0.0, "link": 0.0, "48v": 0.0,
                         "preampgain": 0.4, "aux1": 0.25, "color": 0}},
      "ch2": {"values": {"chnum": "In  2", "username": "Synth R", "volume": 0.5, "mute": 0.0, "link": 0.0, "48v": 0.0,
                         "preampgain": 0.4, "aux1": 0.25, "color": 0}}
    }},
    "aux": {"children": {"ch1": {"values": {"chnum": "Out  3/4", "username": "Out  3/4", "volume": 0.6}}}},
    "main": {"children": {"ch1": {"values": {"chnum": "Main L/R", "username": "", "volume": 0.65, "color": 0}}}}
  }
})";

float pvValue(const ucnet::Packet& p) { return ucnet::parseParamValue(p)->value; }

}  // namespace

TEST_CASE("quantum backend: connects to ucdaemon, reads the model, sends and receives values") {
  FakeDaemon daemon;
  auto backend = quantum::createQuantumBackend({.host = "127.0.0.1", .port = daemon.port()}, 4s,
                                               [](const std::string&) { return true; });
  CHECK(backend->name() == "quantum");
  {
    const auto r = backend->set("", "mix.main.input.1.level", 0.5f);
    REQUIRE_FALSE(r);
    CHECK(r.error().code == Error::Code::NotConnected);
  }
  REQUIRE(backend->start());
  REQUIRE(daemon.accept(3s));

  // The hello: a UDP port and a Subscribe for both endpoints.
  REQUIRE(daemon.waitForType("UM"));
  REQUIRE(daemon.waitForType("UM"));
  for (int i = 0; i < 2; ++i) {
    const auto sub = daemon.waitForType("JM");
    REQUIRE(sub);
    CHECK(nlohmann::json::parse(*ucnet::jsonText(*sub)).value("id", "") == "Subscribe");
  }

  daemon.sendJson({{"id", "UpdateDevices"},
                   {"deviceList", {{{"serialNumber", "SN1"}, {"name", "Quantum HD 8"}, {"installedVersion", "1.2"}}}}});
  daemon.sendJson(nlohmann::json::parse(kSynchronize));
  std::vector<BackendEvent> seen;
  const auto connected = waitEvent<ConnectedEvent>(*backend, seen, [](const ConnectedEvent&) { return true; });
  REQUIRE(connected);
  const auto& model = connected->model;
  CHECK(model.info.id == "quantum-SN1");
  CHECK(model.info.name == "Quantum HD 8");
  CHECK(model.info.firmware == "1.2");
  REQUIRE(model.find("mix.main.input.1.level"));
  CHECK(std::get<float>(model.find("mix.main.input.1.level")->value) == doctest::Approx(0.5));

  SUBCASE("scenes: listed on connect, stored by name") {
    const auto list = daemon.waitForType("FR");
    REQUIRE(list);
    REQUIRE(list->payload.size() >= 2);
    const std::string body(reinterpret_cast<const char*>(list->payload.data()) + 2, list->payload.size() - 2);
    CHECK(body.starts_with("Listscene"));
    ucnet::Packet fd{.type = "FD", .src = kDaemon, .dst = 0x6a, .payload = {list->payload[0], list->payload[1]}};
    fd.payload.resize(14, std::byte{0});
    for (char c : std::string(R"({"files":[{"name":"scene/Live.scene"},{"name":"scene/Studio.scene"}]})"))
      fd.payload.push_back(std::byte(static_cast<unsigned char>(c)));
    daemon.send(fd);
    const auto scenes = waitEvent<ScenesEvent>(*backend, seen, [](const ScenesEvent&) { return true; });
    REQUIRE(scenes);
    CHECK(scenes->deviceId == "quantum-SN1");
    CHECK(scenes->scenes == std::vector<std::string>{"Live", "Studio"});

    CHECK(backend->storeScene("a/b").error().code == Error::Code::InvalidArgument);
    CHECK(backend->recallScene("").error().code == Error::Code::InvalidArgument);
    REQUIRE(backend->storeScene("Live"));
    const auto store = daemon.waitFor([](const ucnet::Packet& p) {
      return p.type == "JM" && nlohmann::json::parse(*ucnet::jsonText(p), nullptr, false).value("id", "") == "StorePreset";
    });
    REQUIRE(store);
    CHECK(nlohmann::json::parse(*ucnet::jsonText(*store)).value("presetFile", "") == "scene/Live.scene");
    // The device says it stored it: the app hears it, and the list is asked for again.
    daemon.sendJson({{"id", "StoredPreset"}, {"presetType", "scene"}, {"presetFile", "scene/Live.scene"}});
    const auto stored = waitEvent<SceneEvent>(*backend, seen, [](const SceneEvent&) { return true; });
    REQUIRE(stored);
    CHECK(stored->kind == SceneEvent::Kind::Stored);
    CHECK(stored->scene == "Live");
    CHECK(daemon.waitForType("FR"));
  }

  SUBCASE("values: the device's changes come in, the app's go out (clamped)") {
    daemon.send(ucnet::makeParamValue(kDaemon, 0x6a, "line/ch2/volume", 0.75f));
    const auto changed = waitEvent<ValueChangedEvent>(*backend, seen, [](const ValueChangedEvent& e) {
      return e.paramId == "mix.main.input.2.level";
    });
    REQUIRE(changed);
    CHECK(changed->deviceId == "quantum-SN1");
    CHECK(std::get<float>(changed->value) == doctest::Approx(0.75));

    REQUIRE(backend->set("quantum-SN1", "mix.main.input.1.level", 1.5f));
    const auto pv = daemon.waitFor([](const ucnet::Packet& p) {
      return p.type == "PV" && ucnet::parseParamValue(p)->path == "line/ch1/volume";
    });
    REQUIRE(pv);
    CHECK(pvValue(*pv) == doctest::Approx(1.0));

    REQUIRE(backend->set("", "input.1.color", std::string("#FF0000")));  // "" = the one device
    const auto pc = daemon.waitForType("PC");
    REQUIRE(pc);
    CHECK(ucnet::parseColorValue(*pc)->path == "line/ch1/color");

    CHECK(backend->set("", "input.1.color", std::string("red")).error().code == Error::Code::InvalidArgument);
    CHECK(backend->set("", "no.such.param", 0.5f).error().code == Error::Code::NotFound);
    CHECK(backend->set("quantum-other", "mix.main.input.1.level", 0.5f).error().code == Error::Code::NotFound);
  }

  SUBCASE("meters: the UDP datagrams' peaks, published as a MetersEvent") {
    daemon.sendMeters(0, {65535, 0, 32768});
    const auto meters = waitEvent<MetersEvent>(*backend, seen, [](const MetersEvent& e) { return e.levels.size() >= 3; });
    REQUIRE(meters);
    CHECK(meters->deviceId == "quantum-SN1");
    CHECK(meters->levels[0].level == doctest::Approx(1.0));
    CHECK(meters->levels[1].level == doctest::Approx(0.0));
    CHECK(meters->levels[2].level == doctest::Approx(0.5).epsilon(0.01));
  }

  SUBCASE("messages of a shape it doesn't expect are skipped; the connection stays") {
    daemon.send(ucnet::makeJson(kDaemon, 0x6a, "{not json"));
    daemon.sendJson({{"id", "Synchronize"}, {"children", 5}});  // a model that can't be built
    daemon.send(ucnet::Packet{.type = "PV", .src = kDaemon, .dst = 0x6a, .payload = {std::byte{'x'}}});  // no terminator
    daemon.send(ucnet::Packet{.type = "FD", .src = kDaemon, .dst = 0x6a, .payload = {std::byte{1}}});   // too short
    daemon.send(ucnet::makeParamValue(kDaemon, 0x6a, "line/ch1/mute", 1.0f));
    const auto changed = waitEvent<ValueChangedEvent>(*backend, seen, [](const ValueChangedEvent& e) {
      return e.paramId == "mix.main.input.1.mute";
    });
    CHECK(changed);
    CHECK_FALSE(waitEvent<DisconnectedEvent>(*backend, seen, [](const DisconnectedEvent&) { return true; }, 100ms));
  }

  SUBCASE("ucdaemon going away: a DisconnectedEvent, then nothing to set") {
    daemon.closeClient();
    const auto gone = waitEvent<DisconnectedEvent>(*backend, seen, [](const DisconnectedEvent&) { return true; });
    REQUIRE(gone);
    CHECK(gone->deviceId == "quantum-SN1");
    CHECK(backend->set("", "mix.main.input.1.level", 0.5f).error().code == Error::Code::NotConnected);
  }

  const auto before = Clock::now();
  backend->stop();  // also while it waits to reconnect
  CHECK(Clock::now() - before < 1s);
}

TEST_CASE("quantum backend: a Quantum the system's audio devices don't have is held back") {
  FakeDaemon daemon;
  std::atomic<bool> asked = false;
  auto backend = quantum::createQuantumBackend({.host = "127.0.0.1", .port = daemon.port()}, 4s, [&](const std::string& name) {
    if (name == "Quantum HD 8") asked = true;
    return false;
  });
  REQUIRE(backend->start());
  REQUIRE(daemon.accept(3s));
  daemon.sendJson({{"id", "UpdateDevices"},
                   {"deviceList", {{{"serialNumber", "SN1"}, {"name", "Quantum HD 8"}, {"installedVersion", "1.2"}}}}});
  daemon.sendJson(nlohmann::json::parse(kSynchronize));
  std::vector<BackendEvent> seen;
  CHECK(waitEvent<LogEvent>(*backend, seen, [](const LogEvent& e) { return e.message.contains("switched off?"); }));
  CHECK_FALSE(waitEvent<ConnectedEvent>(*backend, seen, 200ms));
  CHECK(asked);
  backend->stop();
}

TEST_CASE("quantum backend: nobody listening is a warning, and it keeps trying") {
  std::uint16_t port = 0;
  {
    FakeDaemon closed;  // a port that was free a moment ago
    port = closed.port();
  }
  auto backend = quantum::createQuantumBackend({.host = "127.0.0.1", .port = port}, 200ms);
  REQUIRE(backend->start());
  std::vector<BackendEvent> seen;
  // Before it warns, the backend tries to connect (up to 2 s; a refused connection to 127.0.0.1
  // takes about that long on Windows) and listens for ucdaemon's announcement (200 ms here).
  const auto warn = waitEvent<LogEvent>(
      *backend, seen, [](const LogEvent& e) { return e.level == LogEvent::Level::Warn; }, 10s);
  REQUIRE(warn);
  CHECK(warn->message.find("cannot reach ucdaemon") != std::string::npos);
  backend->stop();
}
