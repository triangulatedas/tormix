#include "tormix/midi/ports.hpp"
#include "winmm_names.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/text.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <utility>

#include <libremidi/libremidi.hpp>

#if defined(__linux__)
#include <libremidi/backends/linux/alsa.hpp>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <cerrno>

#include <memory>
#include <mutex>
#include <thread>
#endif

namespace tormix::midi {

std::string PortRef::label() const { return index == 0 ? name : std::format("{} #{}", name, index + 1); }

std::string devicePortName(std::string_view device, std::string_view port) {
  if (platform::trim(port).empty()) return {};
  // The port's name repeats the device's (Behringer: "X-TOUCH_INT"): the device's spelling,
  // then the rest with '_' as spaces.
  if (port.size() > device.size() && platform::equalsNoCase(port.substr(0, device.size()), device)) {
    std::string rest(port.substr(device.size()));
    std::ranges::replace(rest, '_', ' ');
    return std::string(device) + (rest.starts_with(' ') ? "" : " ") + rest;
  }
  return std::format("{} {}", device, port);
}

namespace {

constexpr std::string_view kClientName = "Tormix";

// The name of Tormix's own port for one it opens. ALSA: other programs list it under the
// client "Tormix" ("from X-Touch INT", "to X-Touch INT"). Elsewhere it isn't shown: "Tormix".
std::string localPortName([[maybe_unused]] const PortRef& ref, [[maybe_unused]] Direction dir) {
#if defined(__linux__)
  return std::format("{} {}", dir == Direction::In ? "from" : "to", ref.label());
#else
  return std::string(kClientName);
#endif
}

#if defined(__linux__)
// ALSA: one sequencer client for all of Tormix, named "Tormix", with a port for each input,
// output and the observer under it. Programs share about 64 clients (libremidi's default, a
// client per port, took 20 of them for a rig of 20 ports). Its ports are visible to everyone,
// Tormix included (isOwnPort).
//
// libremidi hands the client to each port (`context`); its inputs and the observer hand over
// their event handlers (`manual_poll`, taken back with `stop_poll`), which one thread here calls
// for the events that arrive on their port. Each user holds a reference: the client closes
// with the last. Without one (no /dev/snd/seq, the kernel's clients used up), each port makes
// a client of its own, as libremidi does by default.
class AlsaClient {
 public:
  static std::shared_ptr<AlsaClient> get() {
    static std::mutex mutex;
    static std::weak_ptr<AlsaClient> current;
    std::lock_guard lock(mutex);
    auto client = current.lock();
    if (!client) {
      client = std::shared_ptr<AlsaClient>(new AlsaClient);
      if (!client->seq_) return nullptr;
      current = client;
    }
    return client;
  }

  ~AlsaClient() {
    thread_.request_stop();  // wakes run()
    if (thread_.joinable()) thread_.join();
    if (wake_ >= 0) ::close(wake_);
    if (seq_) snd_.seq.close(seq_);
  }
  AlsaClient(const AlsaClient&) = delete;
  AlsaClient& operator=(const AlsaClient&) = delete;

  libremidi::alsa_seq::input_configuration in() {
    return {.client_name = std::string(kClientName), .context = seq_, .manual_poll = listen(), .stop_poll = forget()};
  }
  libremidi::alsa_seq::output_configuration out() { return {.client_name = std::string(kClientName), .context = seq_}; }
  libremidi::alsa_seq::observer_configuration observer() {
    return {.client_name = std::string(kClientName), .context = seq_, .manual_poll = listen(), .stop_poll = forget()};
  }
  // ALSA's output buffer is the client's: one output writes into it at a time.
  std::mutex& sending() { return sending_; }

 private:
  AlsaClient() {
    if (!snd_.available || !snd_.seq.available) return;
    if (snd_.seq.open(&seq_, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
      seq_ = nullptr;
      return;
    }
    snd_.seq.set_client_name(seq_, std::string(kClientName).c_str());
    // Room for all of Tormix's ports at once: they share this client and its kernel pools (500
    // events out and 200 in unless asked for more). Non-blocking, a send the output pool can't take
    // fails, and so does one to a port whose client's input pool is full (Tormix's own, through
    // Midi Through). The kernel's most (2000 events), the buffers in front to match.
    using SizeFn = int (*)(snd_seq_t*, std::size_t);
    for (const char* fn : {"snd_seq_set_client_pool_output", "snd_seq_set_client_pool_input"})
      if (auto set = snd_.library.symbol<SizeFn>(fn)) (void)set(seq_, kPoolEvents);
    for (const char* fn : {"snd_seq_set_output_buffer_size", "snd_seq_set_input_buffer_size"})
      if (auto set = snd_.library.symbol<SizeFn>(fn)) (void)set(seq_, kPoolEvents * sizeof(snd_seq_event_t));
    wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_ < 0) {
      snd_.seq.close(seq_);
      seq_ = nullptr;
      return;
    }
    thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
  }

  static constexpr std::size_t kPoolEvents = 2000;
  using Handler = std::function<int(const snd_seq_event_t&)>;
  static std::uint32_t key(snd_seq_addr_t a) { return (std::uint32_t{a.client} << 8) | a.port; }

  std::function<bool(const libremidi::alsa_seq::poll_parameters&)> listen() {
    return [this](const libremidi::alsa_seq::poll_parameters& p) {
      std::lock_guard lock(handlersMutex_);
      handlers_[key(p.addr)] = p.callback;
      return true;
    };
  }
  // Waits for a call of that port's handler in progress: after this none comes.
  std::function<bool(snd_seq_addr_t)> forget() {
    return [this](snd_seq_addr_t a) {
      std::lock_guard lock(handlersMutex_);
      handlers_.erase(key(a));
      return true;
    };
  }

  void run(std::stop_token stop) {
    std::stop_callback wakeOnStop(stop, [this] {
      const std::uint64_t one = 1;
      (void)!::write(wake_, &one, sizeof one);  // `!`: GCC ignores a bare (void) with _FORTIFY_SOURCE (Ubuntu)
    });
    const int n = snd_.seq.poll_descriptors_count(seq_, POLLIN);
    std::vector<pollfd> fds(static_cast<std::size_t>(n) + 1);
    snd_.seq.poll_descriptors(seq_, fds.data(), static_cast<unsigned>(n), POLLIN);
    fds[static_cast<std::size_t>(n)] = {wake_, POLLIN, 0};
    while (!stop.stop_requested()) {
      if (::poll(fds.data(), fds.size(), -1) < 0) {
        if (errno == EINTR) continue;
        return;
      }
      // Everything waiting, until the client's buffer is empty (-EAGAIN); -ENOSPC: some were
      // lost while nobody read, the rest still come.
      for (;;) {
        snd_seq_event_t* ev = nullptr;
        const int r = snd_.seq.event_input(seq_, &ev);
        if (r == -ENOSPC) continue;
        if (r < 0 || !ev) break;
        std::lock_guard lock(handlersMutex_);
        if (auto it = handlers_.find(key(ev->dest)); it != handlers_.end()) it->second(*ev);
      }
    }
  }

  const libremidi::libasound& snd_ = libremidi::libasound::instance();
  snd_seq_t* seq_ = nullptr;
  int wake_ = -1;  // an eventfd: written when the thread is to stop
  std::mutex handlersMutex_;
  std::map<std::uint32_t, Handler> handlers_;
  std::mutex sending_;
  std::jthread thread_;
};

libremidi::alsa_seq::input_configuration alsaIn(AlsaClient* c) {
  return c ? c->in() : libremidi::alsa_seq::input_configuration{.client_name = std::string(kClientName)};
}
libremidi::alsa_seq::output_configuration alsaOut(AlsaClient* c) {
  return c ? c->out() : libremidi::alsa_seq::output_configuration{.client_name = std::string(kClientName)};
}
libremidi::alsa_seq::observer_configuration alsaObserver(AlsaClient* c) {
  return c ? c->observer() : libremidi::alsa_seq::observer_configuration{.client_name = std::string(kClientName)};
}
#endif

// A port of Tormix's own (ALSA lists them; CoreMIDI and WinMM don't). Never opened: each one
// opened would make another, until the kernel's sequencer has no clients left.
bool isOwnPort(const libremidi::port_information& p) {
  return p.api == libremidi::API::ALSA_SEQ && p.device_name == kClientName;
}

// Display name, with stray spaces trimmed (the MIDISPORT 2x2 reports "MIDISPORT 2x2 Anniv A ").
// WinMM: the system's own name; libremidi's display name adds a counter ("X-Touch 1"), and
// ports with the same name are numbered here (number()).
// ALSA: named as macOS names it, so a rig carries over between computers: the kernel puts the
// card's name before the port's own ("X-Touch X-TOUCH_INT"), macOS makes "X-Touch INT" of it.
std::string portName(const libremidi::port_information& p) {
  const bool raw = p.api == libremidi::API::WINDOWS_MM || p.display_name.empty();
  std::string name(platform::trim(raw ? p.port_name : p.display_name));
  if (p.api == libremidi::API::ALSA_SEQ && !p.device_name.empty() && name.size() > p.device_name.size() + 1 &&
      name.starts_with(p.device_name) && name[p.device_name.size()] == ' ')
    name = devicePortName(p.device_name, std::string_view(name).substr(p.device_name.size() + 1));
  return name;
}

// A real device rather than a software port. WinMM doesn't say; its one software port in a
// standard Windows is the GS synth (loopback ports made by other apps count as devices).
bool isHardware(const libremidi::port_information& p, std::string_view name) {
  if (p.api == libremidi::API::WINDOWS_MM) return name != "Microsoft GS Wavetable Synth";
  return (p.type & libremidi::transport_type::hardware) != 0;
}

std::int64_t nowNs() { return platform::steadyNs(); }

std::uint64_t usbLocation(const libremidi::port_information& p) {
  const auto* v = std::get_if<std::uint64_t>(&p.container);  // CoreMIDI: USBLocationID
  return v ? *v : 0;
}

// Our view of a libremidi port list, in system order. Ports with the same name are
// numbered by USB location, so the numbers don't depend on the order the system lists them.
template <class Port>
std::vector<std::pair<PortInfo, Port>> number(std::vector<Port> ports, Direction dir) {
  std::vector<std::pair<PortInfo, Port>> out;
  std::map<std::string, std::vector<std::size_t>> byName;
  // Windows: the devices' own port names for WinMM's numbered ones.
  std::vector<std::string> winmmNames;
  for (const auto& p : ports)
    if (p.api == libremidi::API::WINDOWS_MM) winmmNames.push_back(p.port_name);
  const auto deviceNames = winmmNames.empty() ? std::map<std::string, detail::WinmmPort>{}
                                              : detail::winmmPortNames(dir == Direction::In, winmmNames);
  for (auto& p : ports) {
    if (isOwnPort(p)) continue;
    PortInfo info;
    info.ref.name = portName(p);
    info.ref.location = usbLocation(p);
    info.direction = dir;
    info.manufacturer = p.manufacturer;
    info.device = p.device_name;
    info.hardware = isHardware(p, info.ref.name);
    if (p.api == libremidi::API::WINDOWS_MM)
      if (auto it = deviceNames.find(p.port_name); it != deviceNames.end()) {
        info.systemName = std::exchange(info.ref.name, std::string(platform::trim(it->second.name)));
        info.ref.location = it->second.location;
        info.device = it->second.device;
      }
    // libremidi stores CoreMIDI's signed 32-bit kMIDIPropertyUniqueID bit-cast to unsigned.
    if (p.api == libremidi::API::COREMIDI) info.uniqueId = static_cast<std::int32_t>(static_cast<std::uint32_t>(p.port));
    byName[info.ref.name].push_back(out.size());
    out.emplace_back(std::move(info), std::move(p));
  }
  for (auto& [name, idx] : byName) {
    std::ranges::stable_sort(idx, {}, [&](std::size_t i) { return out[i].first.ref.location; });
    for (std::size_t n = 0; n < idx.size(); ++n) {
      auto& ref = out[idx[n]].first.ref;
      ref.index = static_cast<int>(n);
      // The same location as the one before: another port of that device (in system order).
      if (n > 0 && ref.location != 0 && ref.location == out[idx[n - 1]].first.ref.location)
        ref.sibling = out[idx[n - 1]].first.ref.sibling + 1;
    }
  }
  return out;
}

class InputImpl final : public Input {
 public:
  InputImpl(PortRef ref, const InputOptions& o, MessageCallback cb)
      : ref_(std::move(ref)),
#if defined(__linux__)
        client_(AlsaClient::get()),
#endif
        decoder_({.sysex = o.sysex, .clock = o.clock, .activeSensing = o.activeSensing}),
        // The raw bytes, decoded here (StreamDecoder): libremidi's own decoder keeps a SysEx
        // open until a packet ends in F7, swallowing clock and notes into it.
        in_(libremidi::input_configuration{
            .on_raw_data =
                [this, cb = std::move(cb)](std::span<const std::uint8_t> bytes, libremidi::timestamp) {
                  decoder_.feed(bytes, nowNs(), [&](Message&& m) { cb(m); });
                },
            // Everything through: the decoder filters by InputOptions. libremidi drops SysEx,
            // clock and active sensing by default, and its WinMM back end does (CoreMIDI's raw
            // path doesn't look), so on Windows no SysEx reply ever arrived.
            .ignore_sysex = false,
            .ignore_timing = false,
            .ignore_sensing = false,
            .timestamps = libremidi::timestamp_mode::NoTimestamp}
#if defined(_WIN32)
            ,
            // WinMM hands SysEx over in buffers it has to be given back; 4 of 1 KB (libremidi's
            // default) run dry when a synth sends a bulk dump. The decoder joins the pieces.
            libremidi::winmm_input_configuration{.sysex_buffer_size = 8192, .sysex_buffer_count = 16}
#elif defined(__linux__)
            ,
            alsaIn(client_.get())
#endif
        ) {}

  std::string open(const libremidi::input_port& p) {
    if (auto err = in_.open_port(p, localPortName(ref_, Direction::In)); err.is_set()) { const auto msg = err.message(); return std::string(msg.data(), msg.size()); }
    return {};
  }
  const PortRef& port() const override { return ref_; }

 private:
  PortRef ref_;
#if defined(__linux__)
  std::shared_ptr<AlsaClient> client_;  // before in_: the port closes before the client
#endif
  StreamDecoder decoder_;  // before in_: in place before its callbacks can come
  libremidi::midi_in in_;
};

class OutputImpl final : public Output {
 public:
#if defined(__linux__)
  explicit OutputImpl(PortRef ref)
      : ref_(std::move(ref)), client_(AlsaClient::get()), out_(libremidi::output_configuration{}, alsaOut(client_.get())) {}
#else
  explicit OutputImpl(PortRef ref) : ref_(std::move(ref)) {}
#endif

  std::string open(const libremidi::output_port& p) {
    if (auto err = out_.open_port(p, localPortName(ref_, Direction::Out)); err.is_set()) { const auto msg = err.message(); return std::string(msg.data(), msg.size()); }
    return {};
  }
  const PortRef& port() const override { return ref_; }
  bool send(const Message& m) override {
    if (m.bytes.empty()) return false;
#if defined(__linux__)
    std::unique_lock<std::mutex> lock;
    if (client_) lock = std::unique_lock(client_->sending());
#endif
    return !out_.send_message(m.bytes.data(), m.bytes.size()).is_set();
  }

 private:
  PortRef ref_;
#if defined(__linux__)
  std::shared_ptr<AlsaClient> client_;  // before out_: the port closes before the client
#endif
  libremidi::midi_out out_;
};

}  // namespace

struct Ports::Impl {
#if defined(__linux__)
  std::shared_ptr<AlsaClient> client = AlsaClient::get();  // before observer
#endif
  // The callbacks only make the observer create a CoreMIDI client, which keeps the
  // port lists current; poll() finds the changes by comparing lists.
  libremidi::observer observer{libremidi::observer_configuration{
      .input_added = [](const libremidi::input_port&) {},
      .input_removed = [](const libremidi::input_port&) {},
      .output_added = [](const libremidi::output_port&) {},
      .output_removed = [](const libremidi::output_port&) {},
      .track_hardware = true,
      .track_virtual = true,
      .notify_in_constructor = false,
  }
#if defined(__linux__)
  , alsaObserver(client.get())
#endif
  };
  std::vector<PortInfo> known;  // as of the last poll()
};

Ports::Ports() : impl_(std::make_unique<Impl>()) {}
Ports::~Ports() = default;

std::vector<PortInfo> Ports::inputs() const {
  std::vector<PortInfo> out;
  for (auto& [info, p] : number(impl_->observer.get_input_ports(), Direction::In)) out.push_back(std::move(info));
  return out;
}

std::vector<PortInfo> Ports::outputs() const {
  std::vector<PortInfo> out;
  for (auto& [info, p] : number(impl_->observer.get_output_ports(), Direction::Out)) out.push_back(std::move(info));
  return out;
}

void Ports::poll(std::vector<PortEvent>& events) {
  auto now = inputs();
  auto outs = outputs();
  now.insert(now.end(), std::make_move_iterator(outs.begin()), std::make_move_iterator(outs.end()));
  auto key = [](const PortInfo& p) { return std::tie(p.direction, p.ref); };
  auto less = [&](const PortInfo& a, const PortInfo& b) { return key(a) < key(b); };
  std::ranges::sort(now, less);
  auto& old = impl_->known;
  std::vector<PortInfo> gone, added;
  std::ranges::set_difference(old, now, std::back_inserter(gone), less);
  std::ranges::set_difference(now, old, std::back_inserter(added), less);
  for (auto& p : gone) events.push_back({PortEvent::Kind::Removed, std::move(p)});
  for (auto& p : added) events.push_back({PortEvent::Kind::Added, std::move(p)});
  old = std::move(now);
}

std::expected<std::unique_ptr<Input>, std::string> Ports::openInput(const PortRef& port, InputOptions options,
                                                                    MessageCallback callback) {
  for (auto& [info, p] : number(impl_->observer.get_input_ports(), Direction::In)) {
    if (info.ref != port) continue;
    auto in = std::make_unique<InputImpl>(port, options, std::move(callback));
    if (auto err = in->open(p); !err.empty()) return std::unexpected(std::format("{}: {}", port.label(), err));
    return in;
  }
  return std::unexpected(std::format("{}: not connected", port.label()));
}

std::expected<std::unique_ptr<Output>, std::string> Ports::openOutput(const PortRef& port) {
  for (auto& [info, p] : number(impl_->observer.get_output_ports(), Direction::Out)) {
    if (info.ref != port) continue;
    auto out = std::make_unique<OutputImpl>(port);
    if (auto err = out->open(p); !err.empty()) return std::unexpected(std::format("{}: {}", port.label(), err));
    return out;
  }
  return std::unexpected(std::format("{}: not connected", port.label()));
}

}  // namespace tormix::midi
