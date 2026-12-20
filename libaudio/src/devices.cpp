#include "tormix/audio/devices.hpp"
#include "tormix/platform/text.hpp"

#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#else
#include "rt_devices.hpp"
#endif
#if defined(__linux__)
#include "pipewire_graph.hpp"
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <propidl.h>
#include <endpointvolume.h>
#include <wrl/client.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <winusb.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::audio {

namespace {
struct CardNames {
  std::vector<std::string> inputs, outputs;
};
std::mutex cardNamesLock;
std::map<std::string, CardNames, std::less<>> cardNames;
std::atomic<unsigned> cardNamesVersion{0};

constexpr std::string_view kAlsaInput = "alsa_input.", kAlsaOutput = "alsa_output.";

#if defined(__linux__)
// An ALSA node's card (udev's ID_ID) and side, from its name ("alsa_input.<card>.<profile>",
// proAudioNodeName's); nullopt for other nodes.
struct AlsaNode {
  std::string_view card;
  bool input = false;
};
std::optional<AlsaNode> alsaNode(std::string_view name) {
  for (const bool input : {true, false}) {
    const auto prefix = input ? kAlsaInput : kAlsaOutput;
    if (!name.starts_with(prefix)) continue;
    name.remove_prefix(prefix.size());
    return AlsaNode{name.substr(0, name.find('.')), input};
  }
  return std::nullopt;
}
#endif
}  // namespace

std::string proAudioNodeName(std::string_view card, bool output) {
  return std::format("{}{}.pro-{}-0", output ? kAlsaOutput : kAlsaInput, card, output ? "output" : "input");
}

void setCardChannelNames(const std::string& card, std::vector<std::string> inputs, std::vector<std::string> outputs) {
  if (card.empty()) return;
  std::lock_guard lock(cardNamesLock);
  if (inputs.empty() && outputs.empty()) {
    if (cardNames.erase(card)) ++cardNamesVersion;
    return;
  }
  auto& n = cardNames[card];
  if (n.inputs == inputs && n.outputs == outputs) return;
  n = {std::move(inputs), std::move(outputs)};
  ++cardNamesVersion;
}

unsigned cardChannelNamesVersion() { return cardNamesVersion.load(); }

#ifdef __APPLE__
namespace {

std::string cfText(CFStringRef s) {
  if (!s) return {};
  std::string r;
  char buf[512];
  if (CFStringGetCString(s, buf, sizeof buf, kCFStringEncodingUTF8)) r = buf;
  CFRelease(s);
  return r;
}

std::string textOf(AudioObjectID id, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, UInt32 element) {
  AudioObjectPropertyAddress a{sel, scope, element};
  if (!AudioObjectHasProperty(id, &a)) return {};
  CFStringRef s = nullptr;
  UInt32 size = sizeof(s);
  if (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &s) != noErr) return {};
  return cfText(s);
}

UInt32 u32Of(AudioObjectID id, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope, UInt32 element = 0) {
  AudioObjectPropertyAddress a{sel, scope, element};
  UInt32 v = 0, size = sizeof(v);
  if (!AudioObjectHasProperty(id, &a) || AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &v) != noErr) return 0;
  return v;
}

int channelCount(AudioObjectID id, AudioObjectPropertyScope scope) {
  AudioObjectPropertyAddress cfg{kAudioDevicePropertyStreamConfiguration, scope, kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(id, &cfg, 0, nullptr, &size) != noErr || size == 0) return 0;
  std::vector<std::byte> raw(size);
  auto* list = reinterpret_cast<AudioBufferList*>(raw.data());
  if (AudioObjectGetPropertyData(id, &cfg, 0, nullptr, &size, list) != noErr) return 0;
  UInt32 n = 0;
  for (UInt32 b = 0; b < list->mNumberBuffers; ++b) n += list->mBuffers[b].mNumberChannels;
  return static_cast<int>(n);
}

std::vector<AudioObjectID> deviceIds() {
  AudioObjectPropertyAddress all{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &all, 0, nullptr, &size) != noErr) return {};
  std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, nullptr, &size, ids.data()) != noErr) return {};
  return ids;
}

// "Maker: Name", as RtAudio names it.
std::string fullName(AudioObjectID id) {
  return textOf(id, kAudioObjectPropertyManufacturer, kAudioObjectPropertyScopeGlobal, 0) + ": " +
         textOf(id, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, 0);
}

// By name; the last ids found are kept (checked to still carry that name), so a volume or
// mute call doesn't go through every device of the system.
AudioObjectID findId(std::string_view name) {
  static std::mutex m;
  static std::map<std::string, AudioObjectID, std::less<>> known;
  {
    std::lock_guard lock(m);
    if (const auto it = known.find(name); it != known.end() && fullName(it->second) == name) return it->second;
  }
  for (const auto id : deviceIds())
    if (fullName(id) == name) {
      std::lock_guard lock(m);
      known.insert_or_assign(std::string(name), id);
      return id;
    }
  return kAudioObjectUnknown;
}

AudioObjectPropertyScope scopeOf(bool input) { return input ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput; }

bool settable(AudioObjectID id, const AudioObjectPropertyAddress& a) {
  Boolean s = false;
  return AudioObjectHasProperty(id, &a) && AudioObjectIsPropertySettable(id, &a, &s) == noErr && s;
}

}  // namespace

std::vector<SystemDevice> systemDevices() {
  std::vector<SystemDevice> out;
  const AudioObjectID def = [] {
    AudioObjectPropertyAddress a{kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof(id);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, &id);
    return id;
  }();
  for (const auto id : deviceIds()) {
    const int ins = channelCount(id, kAudioDevicePropertyScopeInput), outs = channelCount(id, kAudioDevicePropertyScopeOutput);
    if (ins == 0 && outs == 0) continue;
    SystemDevice d;
    d.shortName = textOf(id, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, 0);
    d.name = fullName(id);
    d.uid = textOf(id, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, 0);
    for (int ch = 1; ch <= ins; ++ch)
      d.inputNames.push_back(textOf(id, kAudioObjectPropertyElementName, kAudioDevicePropertyScopeInput, static_cast<UInt32>(ch)));
    for (int ch = 1; ch <= outs; ++ch)
      d.outputNames.push_back(textOf(id, kAudioObjectPropertyElementName, kAudioDevicePropertyScopeOutput, static_cast<UInt32>(ch)));
    Float64 rate = 0;
    UInt32 size = sizeof(rate);
    AudioObjectPropertyAddress r{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(id, &r, 0, nullptr, &size, &rate) == noErr) d.rate = static_cast<unsigned>(rate);
    d.isDefaultOutput = id == def;
    out.push_back(std::move(d));
  }
  return out;
}

bool systemDevicePresent(std::string_view setting) {
  return std::ranges::any_of(deviceIds(), [&](AudioObjectID id) { return matchDevice(fullName(id), setting); });
}

std::uint32_t coreAudioId(std::string_view device) {
  const auto id = findId(device);
  return id == kAudioObjectUnknown ? 0 : id;
}

Latency latencyOf(std::string_view device, unsigned frames) {
  Latency l;
  const auto id = findId(device);
  if (id == kAudioObjectUnknown) return l;
  Float64 rate = 0;
  UInt32 size = sizeof(rate);
  AudioObjectPropertyAddress r{kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  if (AudioObjectGetPropertyData(id, &r, 0, nullptr, &size, &rate) != noErr || rate <= 0) return l;
  auto side = [&](bool input) -> double {
    const auto scope = scopeOf(input);
    if (channelCount(id, scope) == 0) return 0.0;
    UInt32 total = u32Of(id, kAudioDevicePropertyLatency, scope) + u32Of(id, kAudioDevicePropertySafetyOffset, scope) + frames;
    // The first stream's own latency (converters), where the driver tells it.
    AudioObjectPropertyAddress s{kAudioDevicePropertyStreams, scope, kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(id, &s, 0, nullptr, &sz) == noErr && sz >= sizeof(AudioStreamID)) {
      std::vector<AudioStreamID> streams(sz / sizeof(AudioStreamID));
      if (AudioObjectGetPropertyData(id, &s, 0, nullptr, &sz, streams.data()) == noErr)
        total += u32Of(streams.front(), kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
    }
    return 1000.0 * total / rate;
  };
  l.outputMs = side(false);
  l.inputMs = side(true);
  return l;
}

std::vector<VolumeControl> volumeControls(std::string_view device) {
  std::vector<VolumeControl> out;
  const auto id = findId(device);
  if (id == kAudioObjectUnknown) return out;
  for (const bool input : {false, true}) {
    const auto scope = scopeOf(input);
    const int n = channelCount(id, scope);
    if (n == 0) continue;
    for (int ch = 0; ch <= n; ++ch) {
      VolumeControl c{.channel = ch, .input = input};
      AudioObjectPropertyAddress v{kAudioDevicePropertyVolumeDecibels, scope, static_cast<UInt32>(ch)};
      AudioObjectPropertyAddress m{kAudioDevicePropertyMute, scope, static_cast<UInt32>(ch)};
      c.hasVolume = settable(id, v);
      c.hasMute = settable(id, m);
      if (c.hasVolume) {
        AudioObjectPropertyAddress rg{kAudioDevicePropertyVolumeRangeDecibels, scope, static_cast<UInt32>(ch)};
        AudioValueRange range{};
        UInt32 size = sizeof(range);
        if (AudioObjectGetPropertyData(id, &rg, 0, nullptr, &size, &range) == noErr && range.mMaximum > range.mMinimum) {
          c.minDb = range.mMinimum;
          c.maxDb = range.mMaximum;
        } else {
          c.hasVolume = false;
        }
      }
      if (c.hasVolume || c.hasMute) out.push_back(c);
    }
  }
  return out;
}

std::optional<double> volumeDb(std::string_view device, bool input, int channel) {
  const auto id = findId(device);
  AudioObjectPropertyAddress a{kAudioDevicePropertyVolumeDecibels, scopeOf(input), static_cast<UInt32>(channel)};
  Float32 v = 0;
  UInt32 size = sizeof(v);
  if (id == kAudioObjectUnknown || !AudioObjectHasProperty(id, &a) || AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &v) != noErr)
    return std::nullopt;
  return v;
}

bool setVolumeDb(std::string_view device, bool input, int channel, double db) {
  const auto id = findId(device);
  AudioObjectPropertyAddress a{kAudioDevicePropertyVolumeDecibels, scopeOf(input), static_cast<UInt32>(channel)};
  Float32 v = static_cast<Float32>(db);
  return id != kAudioObjectUnknown && settable(id, a) && AudioObjectSetPropertyData(id, &a, 0, nullptr, sizeof(v), &v) == noErr;
}

std::optional<bool> muted(std::string_view device, bool input, int channel) {
  const auto id = findId(device);
  AudioObjectPropertyAddress a{kAudioDevicePropertyMute, scopeOf(input), static_cast<UInt32>(channel)};
  UInt32 v = 0, size = sizeof(v);
  if (id == kAudioObjectUnknown || !AudioObjectHasProperty(id, &a) || AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &v) != noErr)
    return std::nullopt;
  return v != 0;
}

bool setMuted(std::string_view device, bool input, int channel, bool on) {
  const auto id = findId(device);
  AudioObjectPropertyAddress a{kAudioDevicePropertyMute, scopeOf(input), static_cast<UInt32>(channel)};
  UInt32 v = on ? 1 : 0;
  return id != kAudioObjectUnknown && settable(id, a) && AudioObjectSetPropertyData(id, &a, 0, nullptr, sizeof(v), &v) == noErr;
}

#else  // Windows, Linux: RtAudio's list (channel names, latency and controls come with the port)

// On Windows ASIO's devices first, so a setting ("Quantum HD 8") finds the interface's
// ASIO driver, with all its channels, before its WASAPI endpoints.
std::vector<SystemDevice> systemDevices() {
  std::vector<SystemDevice> out;
  for (const auto& [api, info] : rt::devices()) {
    SystemDevice d;
    d.name = info.name;
    d.shortName = info.name.contains(": ") ? info.name.substr(info.name.find(": ") + 2) : info.name;
    d.uid = info.name;
    d.inputNames.assign(info.inputChannels, std::string{});
    d.outputNames.assign(info.outputChannels, std::string{});
    d.rate = info.currentSampleRate;
    d.isDefaultOutput = info.isDefaultOutput;
    out.push_back(std::move(d));
  }
#if defined(__linux__)
  // Names a mixer backend read from the device (setCardChannelNames), by the card in PipeWire's
  // node names: "alsa_input.<card>.pro-input-0".
  std::map<std::string, CardNames, std::less<>> known;
  {
    std::lock_guard lock(cardNamesLock);
    known = cardNames;
  }
  if (known.empty()) return out;
  const auto graph = pw::graph();
  if (!graph) return out;
  for (auto& d : out)
    for (const auto& node : graph->nodes) {
      const auto alsa = graph->belongsTo(node, d.name) ? alsaNode(node.name) : std::nullopt;
      const auto it = alsa ? known.find(alsa->card) : known.end();
      if (it == known.end()) continue;
      if (alsa->input && it->second.inputs.size() == d.inputNames.size()) d.inputNames = it->second.inputs;
      if (!alsa->input && it->second.outputs.size() == d.outputNames.size()) d.outputNames = it->second.outputs;
    }
#endif
  return out;
}
#if defined(__linux__)
// Through PipeWire: a block (Tormix's) plus what PipeWire adds on the device's side, now.
Latency latencyOf(std::string_view device, unsigned frames) {
  const auto extra = rt::jackExtra(std::string(device));
  if (!extra || extra->rate == 0) return {};
  const double ms = 1000.0 / extra->rate;
  return {.outputMs = extra->hasPlay ? (frames + extra->play) * ms : 0.0, .inputMs = extra->hasRecord ? (frames + extra->record) * ms : 0.0};
}
#else
Latency latencyOf(std::string_view, unsigned) { return {}; }
#endif
#ifdef _WIN32
namespace {
std::string utf8(const wchar_t* w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return {};
  std::string s(static_cast<std::size_t>(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}
}  // namespace

// The system's active audio endpoints, by name ("Main L/R (2- Quantum HD 8)"): a device that
// is switched off or unplugged has none. Where Windows can't be asked: true (taken as there).
bool systemDevicePresent(std::string_view setting) {
  constexpr PROPERTYKEY kFriendlyName{{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
  const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // already set up another way: usable all the same
  bool asked = false, found = false;
  IMMDeviceEnumerator* devices = nullptr;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                 reinterpret_cast<void**>(&devices)))) {
    IMMDeviceCollection* list = nullptr;
    if (SUCCEEDED(devices->EnumAudioEndpoints(eAll, DEVICE_STATE_ACTIVE, &list))) {
      asked = true;
      UINT count = 0;
      list->GetCount(&count);
      for (UINT i = 0; i < count && !found; ++i) {
        IMMDevice* d = nullptr;
        if (FAILED(list->Item(i, &d))) continue;
        IPropertyStore* props = nullptr;
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props))) {
          PROPVARIANT v;
          PropVariantInit(&v);
          if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) found = matchDevice(utf8(v.pwszVal), setting);
          PropVariantClear(&v);
          props->Release();
        }
        d->Release();
      }
      list->Release();
    }
    devices->Release();
  }
  if (SUCCEEDED(init)) CoUninitialize();
  return found || !asked;
}
#else
bool systemDevicePresent(std::string_view) { return true; }
#endif
std::uint32_t coreAudioId(std::string_view) { return 0; }
#ifdef _WIN32
namespace {
// COM for one call on this thread (any apartment the thread already has will do).
struct ComOnce {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ~ComOnce() {
    if (SUCCEEDED(hr)) CoUninitialize();
  }
};

// The active endpoint a setting means, on one side (render: outputs, capture: inputs): the one
// of that very name, else the first matchDevice() finds. Its volume control, or null.
Microsoft::WRL::ComPtr<IAudioEndpointVolume> endpointVolume(std::string_view setting, bool input) {
  constexpr PROPERTYKEY kFriendlyName{{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)))) return nullptr;
  Microsoft::WRL::ComPtr<IMMDeviceCollection> list;
  if (FAILED(devices->EnumAudioEndpoints(input ? eCapture : eRender, DEVICE_STATE_ACTIVE, &list))) return nullptr;
  UINT count = 0;
  list->GetCount(&count);
  Microsoft::WRL::ComPtr<IMMDevice> found;
  for (const bool exact : {true, false}) {
    for (UINT i = 0; i < count && !found; ++i) {
      Microsoft::WRL::ComPtr<IMMDevice> d;
      Microsoft::WRL::ComPtr<IPropertyStore> props;
      if (FAILED(list->Item(i, &d)) || FAILED(d->OpenPropertyStore(STGM_READ, &props))) continue;
      PROPVARIANT v;
      PropVariantInit(&v);
      if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) {
        const std::string name = utf8(v.pwszVal);
        if (exact ? name == setting : matchDevice(name, setting)) found = d;
      }
      PropVariantClear(&v);
    }
    if (found) break;
  }
  Microsoft::WRL::ComPtr<IAudioEndpointVolume> volume;
  if (found) found->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &volume);
  return volume;
}
}  // namespace

// Through the endpoint's IAudioEndpointVolume (WASAPI devices; ASIO devices have none): the
// whole side (channel 0, with mute) and each channel (1-based, volume only).
std::vector<VolumeControl> volumeControls(std::string_view device) {
  ComOnce com;
  std::vector<VolumeControl> out;
  for (const bool input : {false, true}) {
    const auto volume = endpointVolume(device, input);
    if (!volume) continue;
    float minDb = 0, maxDb = 0, step = 0;
    if (FAILED(volume->GetVolumeRange(&minDb, &maxDb, &step)) || maxDb <= minDb) continue;
    out.push_back({0, input, minDb, maxDb, true, true});
    UINT channels = 0;
    volume->GetChannelCount(&channels);
    for (UINT c = 0; c < channels && channels > 1; ++c) out.push_back({static_cast<int>(c) + 1, input, minDb, maxDb, true, false});
  }
  return out;
}

std::optional<double> volumeDb(std::string_view device, bool input, int channel) {
  ComOnce com;
  const auto volume = endpointVolume(device, input);
  float db = 0;
  if (!volume || FAILED(channel == 0 ? volume->GetMasterVolumeLevel(&db)
                                     : volume->GetChannelVolumeLevel(static_cast<UINT>(channel - 1), &db)))
    return std::nullopt;
  return db;
}

bool setVolumeDb(std::string_view device, bool input, int channel, double db) {
  ComOnce com;
  const auto volume = endpointVolume(device, input);
  const auto v = static_cast<float>(db);
  return volume && SUCCEEDED(channel == 0 ? volume->SetMasterVolumeLevel(v, nullptr)
                                          : volume->SetChannelVolumeLevel(static_cast<UINT>(channel - 1), v, nullptr));
}

std::optional<bool> muted(std::string_view device, bool input, int channel) {
  if (channel != 0) return std::nullopt;  // the endpoint mutes as a whole
  ComOnce com;
  const auto volume = endpointVolume(device, input);
  BOOL on = FALSE;
  if (!volume || FAILED(volume->GetMute(&on))) return std::nullopt;
  return on != FALSE;
}

bool setMuted(std::string_view device, bool input, int channel, bool on) {
  if (channel != 0) return false;
  ComOnce com;
  const auto volume = endpointVolume(device, input);
  return volume && SUCCEEDED(volume->SetMute(on ? TRUE : FALSE, nullptr));
}
#else
std::vector<VolumeControl> volumeControls(std::string_view) { return {}; }
std::optional<double> volumeDb(std::string_view, bool, int) { return std::nullopt; }
bool setVolumeDb(std::string_view, bool, int, double) { return false; }
std::optional<bool> muted(std::string_view, bool, int) { return std::nullopt; }
bool setMuted(std::string_view, bool, int, bool) { return false; }
#endif

#endif

namespace {
// An ASIO driver's name without "ASIO" and "Driver": "Quantum HD ASIO" -> "Quantum HD",
// "AudioBox ASIO Driver" -> "AudioBox". Empty for a name without "ASIO".
std::string asioStem(std::string_view name) {
  if (!platform::containsNoCase(name, "ASIO")) return {};
  std::string out;
  std::size_t i = 0;
  while (i < name.size()) {
    while (i < name.size() && name[i] == ' ') ++i;
    std::size_t j = i;
    while (j < name.size() && name[j] != ' ') ++j;
    const std::string_view word = name.substr(i, j - i);
    if (!word.empty() && platform::lower(word) != "asio" && platform::lower(word) != "driver") {
      if (!out.empty()) out += ' ';
      out += word;
    }
    i = j;
  }
  return out;
}
}  // namespace

void numberTwins(std::vector<std::string>& names) {
  std::map<std::string, int> seen;
  for (auto& n : names)
    if (const int count = ++seen[n]; count > 1) n = std::format("{} #{}", n, count);
}

bool matchDevice(std::string_view name, std::string_view setting) {
  if (name == setting || platform::containsNoCase(name, setting)) return true;
#if defined(__linux__)
  // A setting from when Tormix reached devices through ALSA, which names a card's PCM device
  // "Card (Part)": "Steinberg UR22mkII (USB Audio)" for "Steinberg UR22mkII" through PipeWire.
  if (setting.size() > name.size() + 2 && setting.ends_with(')') && setting.substr(name.size(), 2) == " (" &&
      platform::containsNoCase(setting.substr(0, name.size()), name))
    return true;
#endif
  // An ASIO driver is named for a family ("Quantum HD ASIO"), a setting often for the device
  // ("Quantum HD 8", the mixer's name): the driver when the setting holds its stem. Focusrite's
  // drivers ("Focusrite USB ASIO") serve the Scarletts and Claretts.
  const std::string stem = asioStem(name);
  if (stem.size() >= 6 && platform::containsNoCase(setting, stem)) return true;
  return platform::containsNoCase(stem, "Focusrite") &&
         (platform::containsNoCase(setting, "Scarlett") || platform::containsNoCase(setting, "Clarett"));
}

bool isInterface(std::string_view device, std::string_view name, std::string_view serial) {
  if (device.empty()) return false;
  if (!name.empty() && matchDevice(device, name)) return true;
#if defined(__linux__)
  if (serial.size() < 4) return false;  // too short to tell one apart
  const auto graph = pw::graph();
  if (!graph) return false;
  for (const auto& node : graph->nodes)
    if (graph->belongsTo(node, device))
      if (const auto alsa = alsaNode(node.name); alsa && alsa->card.contains(serial)) return true;
#else
  (void)serial;
#endif
  return false;
}

std::optional<SystemDevice> findSystemDevice(std::string_view setting) {
  auto all = systemDevices();
  if (auto it = std::ranges::find(all, setting, &SystemDevice::name); it != all.end()) return std::move(*it);
  if (auto it = std::ranges::find_if(all, [&](const SystemDevice& d) { return matchDevice(d.name, setting); }); it != all.end())
    return std::move(*it);
  return std::nullopt;
}

#ifdef __APPLE__
std::expected<void, std::string> usbVendorOut(std::uint16_t vendor, std::uint16_t product, std::uint8_t request,
                                              std::uint16_t value, std::uint16_t index, std::span<const std::uint8_t> data) {
  CFMutableDictionaryRef match = IOServiceMatching(kIOUSBDeviceClassName);
  const int vid = vendor, pid = product;
  CFNumberRef v = CFNumberCreate(nullptr, kCFNumberIntType, &vid), p = CFNumberCreate(nullptr, kCFNumberIntType, &pid);
  CFDictionarySetValue(match, CFSTR(kUSBVendorID), v);
  CFDictionarySetValue(match, CFSTR(kUSBProductID), p);
  CFRelease(v);
  CFRelease(p);
  const io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, match);  // takes `match`
  if (!service) return std::unexpected(std::string("not plugged in"));
  IOCFPlugInInterface** plug = nullptr;
  SInt32 score = 0;
  const kern_return_t kr = IOCreatePlugInInterfaceForService(service, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
  IOObjectRelease(service);
  if (kr != KERN_SUCCESS || !plug) return std::unexpected(std::format("can't reach it over USB (0x{:x})", kr));
  IOUSBDeviceInterface** dev = nullptr;
  (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), reinterpret_cast<LPVOID*>(&dev));
  (*plug)->Release(plug);
  if (!dev) return std::unexpected(std::string("can't reach it over USB"));
  std::vector<std::uint8_t> bytes(data.begin(), data.end());
  IOUSBDevRequest r{};
  r.bmRequestType = 0x40;  // USBmakebmRequestType(kUSBOut, kUSBVendor, kUSBDevice): host to device, vendor, device
  r.bRequest = request;
  r.wValue = value;
  r.wIndex = index;
  r.wLength = static_cast<UInt16>(bytes.size());
  r.pData = bytes.data();
  const IOReturn e = (*dev)->DeviceRequest(dev, &r);
  (*dev)->Release(dev);
  if (e != kIOReturnSuccess) return std::unexpected(std::format("the device refused it (0x{:x})", static_cast<unsigned>(e)));
  return {};
}
#elif defined(_WIN32)
// Through WinUSB, on whichever of the device's interfaces Windows gave WinUSB to (the audio
// ones belong to Windows' own audio driver). The request goes to the device as a whole.
std::expected<void, std::string> usbVendorOut(std::uint16_t vendor, std::uint16_t product, std::uint8_t request,
                                              std::uint16_t value, std::uint16_t index, std::span<const std::uint8_t> data) {
  const std::wstring want = std::format(L"VID_{:04X}&PID_{:04X}", vendor, product);
  HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
  if (set == INVALID_HANDLE_VALUE) return std::unexpected(std::string("Windows didn't list its USB devices"));
  bool plugged = false;
  std::wstring path;
  SP_DEVINFO_DATA dev{sizeof dev};
  for (DWORD i = 0; path.empty() && SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
    wchar_t id[512]{};
    if (!SetupDiGetDeviceInstanceIdW(set, &dev, id, 512, nullptr) || !std::wstring_view(id).contains(want)) continue;
    plugged = true;
    wchar_t service[64]{};
    if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_SERVICE, nullptr, reinterpret_cast<BYTE*>(service), sizeof service, nullptr) ||
        _wcsicmp(service, L"WinUSB") != 0)
      continue;
    // The interface class its WinUSB driver registered (DeviceInterfaceGUIDs, from its INF).
    HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) continue;
    wchar_t guids[256]{};
    DWORD size = sizeof guids - sizeof(wchar_t);
    if (RegQueryValueExW(key, L"DeviceInterfaceGUIDs", nullptr, nullptr, reinterpret_cast<BYTE*>(guids), &size) != ERROR_SUCCESS) {
      size = sizeof guids - sizeof(wchar_t);
      RegQueryValueExW(key, L"DeviceInterfaceGUID", nullptr, nullptr, reinterpret_cast<BYTE*>(guids), &size);
    }
    RegCloseKey(key);
    GUID guid{};
    if (CLSIDFromString(guids, &guid) != NOERROR) continue;
    ULONG chars = 0;
    if (CM_Get_Device_Interface_List_SizeW(&chars, &guid, id, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || chars < 2) continue;
    std::wstring list(chars, L'\0');
    if (CM_Get_Device_Interface_ListW(&guid, id, list.data(), chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS)
      path = list.c_str();
  }
  SetupDiDestroyDeviceInfoList(set);
  if (!plugged) return std::unexpected(std::string("it isn't plugged in"));
  if (path.empty())
    return std::unexpected(std::string("Windows gives Tormix no way to it: none of its USB interfaces has Windows' WinUSB "
                                       "driver"));
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OVERLAPPED, nullptr);
  if (file == INVALID_HANDLE_VALUE) return std::unexpected(std::format("couldn't open it (error {})", GetLastError()));
  WINUSB_INTERFACE_HANDLE usb = nullptr;
  if (!WinUsb_Initialize(file, &usb)) {
    const DWORD e = GetLastError();
    CloseHandle(file);
    return std::unexpected(std::format("WinUSB didn't take it (error {})", e));
  }
  WINUSB_SETUP_PACKET setup{};
  setup.RequestType = 0x40;  // host to device, vendor, device
  setup.Request = request;
  setup.Value = value;
  setup.Index = index;
  setup.Length = static_cast<USHORT>(data.size());
  ULONG sent = 0;
  const BOOL ok = WinUsb_ControlTransfer(usb, setup, const_cast<UCHAR*>(data.data()), setup.Length, &sent, nullptr);
  const DWORD e = GetLastError();
  WinUsb_Free(usb);
  CloseHandle(file);
  if (!ok) return std::unexpected(std::format("the device refused it (error {})", e));
  return {};
}
#else
std::expected<void, std::string> usbVendorOut(std::uint16_t, std::uint16_t, std::uint8_t, std::uint16_t, std::uint16_t,
                                              std::span<const std::uint8_t>) {
  return std::unexpected(std::string("not on this system yet"));
}
#endif

}  // namespace tormix::audio
