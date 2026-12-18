#include "rt_devices.hpp"
#include "tormix/audio/devices.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#endif

#include <algorithm>
#include <map>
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

std::vector<Device> devices() {
  std::vector<Device> out;
  auto rt = make(RtAudio::UNSPECIFIED);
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
