#include "rt_devices.hpp"
#include "tormix/audio/devices.hpp"

#if defined(__linux__)
#include <jack/jack.h>

#include "pipewire_graph.hpp"
#include "recent.hpp"
#include "tormix/audio/computer_sound.hpp"
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <map>
#include <optional>
#include <mutex>
#include <format>
#include <cctype>
#include <chrono>
#include <string_view>

#ifdef _WIN32
// Counted by RtAudio's ASIO part when a driver asks to be reset; asked before it loads a
// driver (cmake/patch_rtaudio.cmake).
extern "C" volatile long tormix_asio_resets;
extern "C" int (*tormix_asio_skip)(const char* name);
#endif

namespace tormix::audio::rt {

#ifdef _WIN32
namespace {
// ASIO drivers that wrap the system's own devices (Tormix has those through WASAPI), never
// loaded: loading Steinberg's Generic Low Latency driver brings up a Windows Installer window.
int skipAsio(const char* name) {
  constexpr std::string_view kWrappers[] = {"Generic Low Latency", "built-in ASIO", "ASIO4ALL", "FlexASIO",
                                            "Realtek", "ASIO2WASAPI"};
  const std::string_view n = name;
  return std::ranges::any_of(kWrappers, [&](std::string_view w) {
    return std::ranges::search(n, w, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) ==
                                                                 std::tolower(static_cast<unsigned char>(b)); })
        .begin() != n.end();
  });
}
}  // namespace
#endif

std::vector<std::pair<unsigned, RtAudio::DeviceInfo>> namedDevices(RtAudio& rt) {
  std::vector<std::pair<unsigned, RtAudio::DeviceInfo>> out;
  for (const unsigned id : rt.getDeviceIds()) out.emplace_back(id, rt.getDeviceInfo(id));
  std::vector<std::string> names;
  for (const auto& [id, info] : out) names.push_back(info.name);
  tormix::audio::numberTwins(names);
  for (std::size_t i = 0; i < out.size(); ++i) out[i].second.name = std::move(names[i]);
  return out;
}

std::unique_ptr<RtAudio> make(RtAudio::Api api) {
#ifdef _WIN32
  tormix_asio_skip = &skipAsio;  // before any ASIO driver list is read
#endif
  return std::make_unique<RtAudio>(api, [](RtAudioErrorType, const std::string&) {});
}

#ifdef _WIN32

namespace {

std::mutex asioMutex;  // RtAudio's ASIO driver global: one caller at a time
int asioStreams = 0;   // Tormix's open ASIO streams
std::vector<Device> asioLast;
std::chrono::steady_clock::time_point asioAt{};
bool asioLooked = false;
// Asked again no sooner than this: each look loads every installed driver (a dozen with
// PreSonus' software, 0.4 s), on the thread that asks, and the Devices page asks every 3 s
// and the system backend every second. An interface plugged in lists within half a minute.
constexpr auto kAsioFresh = std::chrono::seconds(30);

// ASIO drivers want a single-threaded COM apartment. RtAudio sets one up on a thread that
// has none; on a thread already in the multi-threaded one it can't (and would undo the
// thread's COM setup when done), so ASIO is skipped there.
bool asioHereImpl() {
  APTTYPE type{};
  APTTYPEQUALIFIER qualifier{};
  const HRESULT hr = CoGetApartmentType(&type, &qualifier);
  if (hr == CO_E_NOTINITIALIZED) return true;
  if (FAILED(hr)) return false;
  return type == APTTYPE_STA || type == APTTYPE_MAINSTA || qualifier == APTTYPEQUALIFIER_IMPLICIT_MTA;
}

std::vector<Device> lookAsio() {
  std::vector<Device> out;
  auto rt = make(RtAudio::WINDOWS_ASIO);
  for (auto& [id, info] : namedDevices(*rt)) {
    if (info.inputChannels == 0 && info.outputChannels == 0) continue;
    // ASIO has no default device (RtAudio calls the first one that): the system's is WASAPI's.
    info.isDefaultOutput = info.isDefaultInput = false;
    out.push_back({RtAudio::WINDOWS_ASIO, std::move(info)});
  }
  return out;
}

std::vector<Device> asioDevices() {
  std::scoped_lock lock(asioMutex);
  const auto now = std::chrono::steady_clock::now();
  if (asioStreams == 0 && (!asioLooked || now - asioAt >= kAsioFresh) && asioHereImpl()) {
    asioLast = lookAsio();
    asioAt = now;
    asioLooked = true;
  }
  return asioLast;
}

}  // namespace

std::vector<Device> devices() {
  auto out = asioDevices();
  auto rt = make(RtAudio::WINDOWS_WASAPI);
  for (auto& [id, info] : namedDevices(*rt)) {
    if (info.inputChannels == 0 && info.outputChannels == 0) continue;
    out.push_back({RtAudio::WINDOWS_WASAPI, std::move(info)});
  }
  return out;
}

bool asioHere() { return asioHereImpl(); }
std::unique_lock<std::mutex> asioLock() { return std::unique_lock(asioMutex); }

void asioOpened(const RtAudio::DeviceInfo& info) {
  ++asioStreams;
  // ID numbers are per RtAudio object; names are what the list is matched by.
  if (std::ranges::none_of(asioLast, [&](const Device& d) { return d.info.name == info.name; }))
    asioLast.insert(asioLast.begin(), {RtAudio::WINDOWS_ASIO, info});
  asioLooked = true;
}

void asioClosed() {
  if (asioStreams > 0) --asioStreams;
  asioLooked = false;  // asked again at the next look
}

long asioResets() { return InterlockedCompareExchange(&tormix_asio_resets, 0, 0); }

#else

#if defined(__linux__)
namespace {

struct JackLook {
  std::vector<Device> devices;
  std::map<std::string, JackCard> cards;  // by the devices' names
};

// The devices on the JACK side, or nothing when no JACK server (PipeWire's) runs. Only physical
// ports count: apps (a browser, Tormix itself), filters and monitor ports aren't devices.
std::optional<JackLook> lookJackNow() {
  static std::once_flag quiet;
  std::call_once(quiet, [] {
    jack_set_error_function([](const char*) {});  // "cannot connect to server" when there is none
    jack_set_info_function([](const char*) {});
  });
  jack_client_t* client = openJackClient("Tormix devices");
  if (!client) return std::nullopt;
  struct Client {
    std::string name;
    unsigned play = 0, record = 0;  // physical ports: JACK's inputs play, its outputs record
  };
  std::vector<Client> clients;
  if (const char** ports = jack_get_ports(client, nullptr, JACK_DEFAULT_AUDIO_TYPE, JackPortIsPhysical)) {
    for (int i = 0; ports[i]; ++i) {
      const std::string_view port = ports[i];
      const auto colon = port.find(':');
      if (colon == std::string_view::npos) continue;
      const auto name = port.substr(0, colon);
      auto it = std::ranges::find(clients, name, &Client::name);
      if (it == clients.end()) it = clients.insert(clients.end(), Client{std::string(name)});
      const auto* p = jack_port_by_name(client, ports[i]);
      if (p && (jack_port_flags(p) & JackPortIsInput)) ++it->play;
      else ++it->record;
    }
    jack_free(ports);
  }
  const unsigned rate = jack_get_sample_rate(client);
  jack_client_close(client);

  // The JACK clients of one PipeWire device together (a client is a node, named for its
  // node.description); without PipeWire, or a name two nodes share, each client is a device.
  const auto graph = pw::graph();
  // While Tormix's own output (computer_sound.hpp) is the default, the system output is still
  // the device it replaced: Tormix plays there.
  std::string defaultSink = graph ? graph->defaultSink : std::string{};
  // Tormix's own output for other programs: the one it replaced (this process's Tormix, else
  // the one another Tormix published).
  if (defaultSink == computer::kNodeName) {
    defaultSink = computer::replacedDefault();
    if (defaultSink.empty() && graph) defaultSink = graph->replacedSink;
  }
  struct Card {
    std::string key, name;
    const Client* play = nullptr;
    const Client* record = nullptr;
    bool isDefault = false;
  };
  std::vector<Card> cards;
  for (const auto& c : clients) {
    const pw::Node* node = nullptr;
    int same = 0;
    if (graph)
      for (const auto& n : graph->nodes)
        if (n.description == c.name) node = &n, ++same;
    std::string key = "client " + c.name, name = c.name;
    if (same == 1 && node->device != 0) {
      key = std::format("device {}", node->device);
      if (const auto d = graph->devices.find(node->device); d != graph->devices.end() && !d->second.empty()) name = d->second;
    }
    auto card = std::ranges::find(cards, key, &Card::key);
    if (card == cards.end()) card = cards.insert(cards.end(), Card{key, name});
    if (c.play > (card->play ? card->play->play : 0)) {
      card->play = &c;
      card->isDefault = same == 1 && node->name == defaultSink;
    }
    if (c.record > (card->record ? card->record->record : 0)) card->record = &c;
  }

  JackLook out;
  std::vector<std::string> names;
  for (const auto& c : cards) names.push_back(c.name);
  tormix::audio::numberTwins(names);
  for (std::size_t i = 0; i < cards.size(); ++i) {
    const auto& c = cards[i];
    JackCard jc{.play = c.play ? c.play->name : std::string{},
                .record = c.record ? c.record->name : std::string{},
                .outputs = c.play ? c.play->play : 0,
                .inputs = c.record ? c.record->record : 0,
                .rate = rate};
    RtAudio::DeviceInfo info;
    info.name = names[i];
    info.outputChannels = jc.outputs;
    info.inputChannels = jc.inputs;
    info.currentSampleRate = info.preferredSampleRate = rate;
    info.sampleRates = {rate};
    info.isDefaultOutput = c.isDefault;
    out.devices.push_back({RtAudio::UNIX_JACK, std::move(info)});
    out.cards.emplace(names[i], std::move(jc));
  }
  return out;
}

}  // namespace

// lookJackNow(), at most kKeepLook old.
std::optional<JackLook> lookJack() {
  static Recent<std::optional<JackLook>> recent(kKeepLook);
  return recent.get(lookJackNow);
}

std::string jackClientPattern(const std::string& client) {
  std::string out = "^";
  for (const char c : client) {
    if (std::string_view("()[]{}*+?$^.|\\").contains(c)) out += '\\';
    out += c;
  }
  return out + ':';
}

void Relinker::start(jack_client_t* client, std::function<void()> link) {
  stop();
  link_ = std::move(link);
  wanted_ = false;
  jack_set_port_registration_callback(client, &Relinker::onPort, this);
  thread_ = std::jthread([this](std::stop_token st) {
    std::unique_lock lock(mutex_);
    while (!st.stop_requested()) {
      if (!wake_.wait(lock, st, [this] { return wanted_; })) break;
      // Ports come in a burst: a moment for the rest.
      wake_.wait_for(lock, st, std::chrono::milliseconds(150), [] { return false; });
      wanted_ = false;
      lock.unlock();
      if (!st.stop_requested()) link_();
      lock.lock();
    }
  });
}

void Relinker::stop() {
  if (thread_.joinable()) {
    thread_.request_stop();
    thread_.join();
  }
  thread_ = {};
}

void Relinker::onPort(jack_port_id_t, int registered, void* self) {
  if (!registered) return;
  auto& r = *static_cast<Relinker*>(self);
  {
    std::scoped_lock lock(r.mutex_);
    r.wanted_ = true;
  }
  r.wake_.notify_all();
}

jack_client_t* openJackClient(const char* name, unsigned frames, unsigned rate) {
  const auto env = pw::environmentLock();
  if (frames == 0 || rate == 0) return jack_client_open(name, JackNoStartServer, nullptr);
  // PipeWire's JACK side reads the block a client wants from this when it connects; set for
  // this client only, then as it was (the user's own, or none).
  constexpr const char* kLatency = "PIPEWIRE_LATENCY";
  const char* was = std::getenv(kLatency);
  const std::optional<std::string> before = was ? std::optional<std::string>(was) : std::nullopt;
  setenv(kLatency, std::format("{}/{}", frames, rate).c_str(), 1);
  jack_client_t* client = jack_client_open(name, JackNoStartServer, nullptr);
  if (before) setenv(kLatency, before->c_str(), 1);
  else unsetenv(kLatency);
  return client;
}

std::optional<JackExtra> jackExtra(const std::string& name) {
  const auto card = jackCard(name);
  if (!card) return std::nullopt;
  jack_client_t* client = openJackClient("Tormix latency");
  if (!client) return std::nullopt;
  const unsigned block = jack_get_buffer_size(client);
  // The first physical port of a client that way: its latency on the device's side.
  auto side = [&](const std::string& owner, unsigned long flags, jack_latency_callback_mode_t mode) -> std::optional<unsigned> {
    if (owner.empty()) return std::nullopt;
    const char** ports = jack_get_ports(client, jackClientPattern(owner).c_str(), JACK_DEFAULT_AUDIO_TYPE, flags | JackPortIsPhysical);
    if (!ports) return std::nullopt;
    std::optional<unsigned> out;
    if (ports[0])
      if (auto* port = jack_port_by_name(client, ports[0])) {
        jack_latency_range_t range{};
        jack_port_get_latency_range(port, mode, &range);
        out = range.max > block ? range.max - block : 0;
      }
    jack_free(ports);
    return out;
  };
  JackExtra extra;
  extra.rate = jack_get_sample_rate(client);
  if (const auto p = side(card->play, JackPortIsInput, JackPlaybackLatency)) extra.play = *p, extra.hasPlay = true;
  if (const auto r = side(card->record, JackPortIsOutput, JackCaptureLatency)) extra.record = *r, extra.hasRecord = true;
  jack_client_close(client);
  return extra;
}

std::optional<JackCard> jackCard(const std::string& name) {
  auto look = lookJack();
  if (!look) return std::nullopt;
  const auto it = look->cards.find(name);
  if (it == look->cards.end()) return std::nullopt;
  return it->second;
}
#endif

std::vector<Device> devices() {
  std::vector<Device> out;
#if defined(__linux__)
  if (auto jack = lookJack()) return std::move(jack->devices);
  // No PipeWire: ALSA. One RtAudio for every look, kept: ALSA can't open a device that is
  // playing (Tormix's own stream on it included) to ask it its channels, and RtAudio then
  // leaves it out of a fresh list. A kept one knows the devices it has asked before and doesn't
  // ask them again (one unplugged goes, and is asked anew when it comes back).
  static std::mutex lock;
  static const auto rt = make(RtAudio::LINUX_ALSA);
  std::scoped_lock held(lock);
#else
  auto rt = make(RtAudio::UNSPECIFIED);
#endif
  for (auto& [id, info] : namedDevices(*rt)) {
    if (info.inputChannels == 0 && info.outputChannels == 0) continue;
    out.push_back({rt->getCurrentApi(), std::move(info)});
  }
  return out;
}

std::unique_lock<std::mutex> asioLock() {
  static std::mutex unused;
  return std::unique_lock(unused);
}
bool asioHere() { return false; }
void asioOpened(const RtAudio::DeviceInfo&) {}
void asioClosed() {}
long asioResets() { return 0; }

#endif

}  // namespace tormix::audio::rt
