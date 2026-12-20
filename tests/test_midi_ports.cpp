// The system's MIDI ports, for real. Linux: through ALSA's "Midi Through" port (the kernel's
// snd-seq-dummy, there on most systems; skipped where it isn't), which sends back what it gets
// to everyone listening: other tests running beside these too (ctest runs each case as a
// process). So every message is a SysEx carrying this process's id, and only those count.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "tormix/midi/ports.hpp"

using namespace tormix::midi;

#if defined(__linux__)
#include <unistd.h>

namespace {

std::optional<PortRef> through(const std::vector<PortInfo>& list) {
  for (const auto& p : list)
    if (p.ref.name.starts_with("Midi Through")) return p.ref;
  return std::nullopt;
}

// F0 7D (non-commercial), this process's id in 4 bytes, `body`, F7.
Message tagged(std::initializer_list<std::uint8_t> body, std::size_t padding = 0) {
  const auto pid = static_cast<std::uint32_t>(::getpid());
  Message m{0xF0, 0x7D};
  for (int shift = 0; shift < 28; shift += 7) m.bytes.push_back(static_cast<std::uint8_t>((pid >> shift) & 0x7F));
  m.bytes.insert(m.bytes.end(), body);
  for (std::size_t i = 0; i < padding; ++i) m.bytes.push_back(static_cast<std::uint8_t>(i % 128));
  m.bytes.push_back(0xF7);
  return m;
}
bool ours(const Message& m) {
  const auto t = tagged({});
  return m.bytes.size() >= t.bytes.size() && std::equal(t.bytes.begin(), t.bytes.end() - 1, m.bytes.begin());
}

struct Received {
  std::mutex mutex;
  std::vector<Message> messages;
  void add(const Message& m) {
    if (!ours(m)) return;
    std::lock_guard lock(mutex);
    messages.push_back(m);
  }
  // Waits up to 2 s for `count` messages.
  std::vector<Message> wait(std::size_t count) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
      {
        std::lock_guard lock(mutex);
        if (messages.size() >= count || std::chrono::steady_clock::now() > until) return messages;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
};

bool noThroughPort() {
  Ports ports;
  return !through(ports.inputs()) || !through(ports.outputs());
}

}  // namespace

TEST_CASE("midi ports: two inputs and an output share Tormix's ALSA client, each input gets what arrives" *
          doctest::skip(noThroughPort())) {
  Ports ports;
  const auto in = *through(ports.inputs());
  const auto outRef = *through(ports.outputs());
  Received a, b;
  auto inA = ports.openInput(in, {}, [&](const Message& m) { a.add(m); });
  auto inB = ports.openInput(in, {}, [&](const Message& m) { b.add(m); });
  auto out = ports.openOutput(outRef);
  REQUIRE(inA);
  REQUIRE(inB);
  REQUIRE(out);

  const Message note = tagged({1});
  const Message sysex = tagged({2}, 600);  // longer than one ALSA event
  CHECK((*out)->send(note));
  CHECK((*out)->send(sysex));
  for (auto* r : {&a, &b}) {
    const auto got = r->wait(2);
    REQUIRE(got.size() == 2);
    CHECK(got[0] == note);
    CHECK(got[1] == sysex);
  }

  // One input closed while the other plays on: only the other hears it.
  inA->reset();
  const Message off = tagged({3});
  CHECK((*out)->send(off));
  const auto got = b.wait(3);
  REQUIRE(got.size() == 3);
  CHECK(got[2] == off);
  CHECK(a.wait(2).size() == 2);
}

TEST_CASE("midi ports: Tormix's ALSA client comes back after its last port closed" * doctest::skip(noThroughPort())) {
  for (int round = 0; round < 3; ++round) {
    Ports ports;
    Received r;
    auto in = ports.openInput(*through(ports.inputs()), {}, [&](const Message& m) { r.add(m); });
    auto out = ports.openOutput(*through(ports.outputs()));
    REQUIRE(in);
    REQUIRE(out);
    const auto m = tagged({static_cast<std::uint8_t>(round)});
    CHECK((*out)->send(m));
    const auto got = r.wait(1);
    REQUIRE(got.size() == 1);
    CHECK(got[0] == m);
  }
}

TEST_CASE("midi ports: outputs on several threads at once all arrive whole" * doctest::skip(noThroughPort())) {
  Ports ports;
  Received r;
  auto in = ports.openInput(*through(ports.inputs()), {}, [&](const Message& m) { r.add(m); });
  REQUIRE(in);
  constexpr int kThreads = 4, kEach = 200;
  std::vector<std::unique_ptr<Output>> outs;
  for (int t = 0; t < kThreads; ++t) {
    auto o = ports.openOutput(*through(ports.outputs()));
    REQUIRE(o);
    outs.push_back(std::move(*o));
  }
  std::atomic<int> failed = 0;
  {
    std::vector<std::jthread> threads;
    for (int t = 0; t < kThreads; ++t)
      threads.emplace_back([&, t] {
        for (int i = 0; i < kEach; ++i)
          if (!outs[static_cast<std::size_t>(t)]->send(tagged({static_cast<std::uint8_t>(t), static_cast<std::uint8_t>(i % 128)})))
            ++failed;
      });
  }
  CHECK(failed == 0);
  const auto got = r.wait(kThreads * kEach);
  CHECK(got.size() == kThreads * kEach);
  const std::size_t at = tagged({}).bytes.size() - 1;  // the body's first byte: the thread
  for (int t = 0; t < kThreads; ++t)
    CHECK(std::ranges::count_if(got, [&](const Message& m) { return m.bytes.size() == at + 3 && m.bytes[at] == t; }) == kEach);
}
#endif
