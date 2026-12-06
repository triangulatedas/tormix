#include "winmm_names.hpp"

#include "tormix/midi/ports.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// Before the KS headers: they declare the GUIDs this file uses, defined here.
#include <initguid.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <ks.h>
#include <ksmedia.h>

#include <chrono>
#include <mutex>
#include <string_view>
#endif

namespace tormix::midi::detail {

#if defined(_WIN32)
namespace {

std::string utf8(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

// A multi-string ("a\0b\0\0") as its parts.
std::vector<std::wstring> parts(const std::vector<wchar_t>& multi) {
  std::vector<std::wstring> out;
  for (const wchar_t* p = multi.data(); p < multi.data() + multi.size() && *p; p += wcslen(p) + 1) out.emplace_back(p);
  return out;
}

std::wstring friendlyName(DEVINST dn) {
  DEVPROPTYPE type = 0;
  ULONG size = 0;
  CM_Get_DevNode_PropertyW(dn, &DEVPKEY_Device_FriendlyName, &type, nullptr, &size, 0);
  if (size == 0) return {};
  std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1);
  if (CM_Get_DevNode_PropertyW(dn, &DEVPKEY_Device_FriendlyName, &type, reinterpret_cast<BYTE*>(buf.data()), &size, 0) !=
          CR_SUCCESS ||
      type != DEVPROP_TYPE_STRING)
    return {};
  return buf.data();
}

bool pinProperty(HANDLE filter, ULONG id, ULONG pin, void* out, ULONG size) {
  KSP_PIN p{};
  p.Property.Set = KSPROPSETID_Pin;
  p.Property.Id = id;
  p.Property.Flags = KSPROPERTY_TYPE_GET;
  p.PinId = pin;
  DWORD got = 0;
  return DeviceIoControl(filter, IOCTL_KS_PROPERTY, &p, sizeof p, out, size, &got, nullptr) != FALSE;
}

bool isMidiPin(HANDLE filter, ULONG pin) {
  std::vector<BYTE> buf(4096);
  if (!pinProperty(filter, KSPROPERTY_PIN_DATARANGES, pin, buf.data(), static_cast<ULONG>(buf.size()))) return false;
  const auto* multi = reinterpret_cast<const KSMULTIPLE_ITEM*>(buf.data());
  const BYTE* at = buf.data() + sizeof(KSMULTIPLE_ITEM);
  for (ULONG k = 0; k < multi->Count && at + sizeof(KSDATARANGE) <= buf.data() + buf.size(); ++k) {
    const auto* range = reinterpret_cast<const KSDATARANGE*>(at);
    if (IsEqualGUID(range->MajorFormat, KSDATAFORMAT_TYPE_MUSIC)) return true;
    at += (range->FormatSize + 7) & ~7u;
  }
  return false;
}

// The names of a USB MIDI device's ports, in its driver's pin order: what WinMM numbers 1, 2,
// 3 ... "from" = ports that send to the computer (WinMM inputs).
struct DevicePins {
  std::vector<std::string> from, to;
};

DevicePins devicePins(const std::wstring& instanceId) {
  DevicePins out;
  ULONG len = 0;
  auto* category = const_cast<GUID*>(&KSCATEGORY_AUDIO);
  if (CM_Get_Device_Interface_List_SizeW(&len, category, const_cast<wchar_t*>(instanceId.c_str()),
                                         CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || len <= 1)
    return out;
  std::vector<wchar_t> list(len);
  if (CM_Get_Device_Interface_ListW(category, const_cast<wchar_t*>(instanceId.c_str()), list.data(), len,
                                    CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
    return out;
  for (const auto& path : parts(list)) {
    // Only properties are read; no pin is opened, so nothing changes for the apps using it.
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) continue;
    ULONG pins = 0;
    if (pinProperty(h, KSPROPERTY_PIN_CTYPES, 0, &pins, sizeof pins))
      for (ULONG p = 0; p < pins && p < 256; ++p) {
        KSPIN_COMMUNICATION comm{};
        KSPIN_DATAFLOW flow{};
        // The streaming pins are the ports; bridge pins stand for the jacks behind them.
        if (!pinProperty(h, KSPROPERTY_PIN_COMMUNICATION, p, &comm, sizeof comm) || comm == KSPIN_COMMUNICATION_NONE ||
            comm == KSPIN_COMMUNICATION_BRIDGE || !pinProperty(h, KSPROPERTY_PIN_DATAFLOW, p, &flow, sizeof flow) ||
            !isMidiPin(h, p))
          continue;
        wchar_t name[256]{};
        const bool named = pinProperty(h, KSPROPERTY_PIN_NAME, p, name, sizeof name - sizeof(wchar_t));
        (flow == KSPIN_DATAFLOW_OUT ? out.from : out.to).push_back(named ? utf8(name) : std::string{});
      }
    CloseHandle(h);
  }
  return out;
}

std::uint64_t locationOf(std::wstring_view instanceId) {
  std::uint64_t h = 1469598103934665603ull;  // FNV-1a
  for (wchar_t c : instanceId) {
    h ^= static_cast<std::uint64_t>(towupper(c));
    h *= 1099511628211ull;
  }
  return h == 0 ? 1 : h;
}

std::map<std::string, WinmmPort> lookUp(bool inputs) {
  std::map<std::string, WinmmPort> out;
  ULONG len = 0;
  constexpr ULONG kFlags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
  if (CM_Get_Device_ID_List_SizeW(&len, L"SWD", kFlags) != CR_SUCCESS || len <= 1) return out;
  std::vector<wchar_t> list(len);
  if (CM_Get_Device_ID_ListW(L"SWD", list.data(), len, kFlags) != CR_SUCCESS) return out;
  std::map<std::wstring, DevicePins> pinsOf;  // by the device's instance id
  for (const auto& id : parts(list)) {
    // WinMM's ports under Windows 11's MIDI service: SWD\MMDEVAPI\MIDIU_KSA_<n>_<0 in | 1 out>_<index>.
    if (!id.starts_with(L"SWD\\MMDEVAPI\\MIDIU_")) continue;
    const auto bar2 = id.find_last_of(L'_');
    const auto bar1 = bar2 == std::wstring::npos || bar2 == 0 ? std::wstring::npos : id.find_last_of(L'_', bar2 - 1);
    if (bar1 == std::wstring::npos || bar2 != bar1 + 2 || (id[bar1 + 1] != L'0' && id[bar1 + 1] != L'1')) continue;
    if ((id[bar1 + 1] == L'0') != inputs) continue;
    const auto index = static_cast<std::size_t>(_wtoi(id.c_str() + bar2 + 1));
    DEVINST dn = 0, parent = 0;
    if (CM_Locate_DevNodeW(&dn, const_cast<wchar_t*>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
        CM_Get_Parent(&parent, dn, 0) != CR_SUCCESS)
      continue;
    wchar_t parentId[MAX_DEVICE_ID_LEN]{};
    if (CM_Get_Device_IDW(parent, parentId, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) continue;
    // Windows' own USB MIDI driver only: vendors' drivers (Focusrite's, the Quantum's) name
    // their ports themselves, in the WinMM name already.
    if (!std::wstring_view(parentId).starts_with(L"USB\\")) continue;
    auto it = pinsOf.find(parentId);
    if (it == pinsOf.end()) it = pinsOf.emplace(parentId, devicePins(parentId)).first;
    const auto& names = inputs ? it->second.from : it->second.to;
    if (index >= names.size() || names[index].empty()) continue;
    const auto device = utf8(friendlyName(parent));
    const auto winmm = utf8(friendlyName(dn));
    if (device.empty() || winmm.empty()) continue;
    out[winmm] = {devicePortName(device, names[index]), device, locationOf(parentId)};
  }
  return out;
}

}  // namespace

std::map<std::string, WinmmPort> winmmPortNames(bool inputs, const std::vector<std::string>& winmmNames) {
  struct Cache {
    std::vector<std::string> names;
    std::chrono::steady_clock::time_point at{};
    std::map<std::string, WinmmPort> ports;
  };
  static std::mutex mutex;
  static Cache caches[2];
  std::scoped_lock lock(mutex);
  auto& c = caches[inputs ? 0 : 1];
  const auto now = std::chrono::steady_clock::now();
  if (c.names != winmmNames || now - c.at > std::chrono::seconds(3)) {
    c.ports = lookUp(inputs);
    c.names = winmmNames;
    c.at = now;
  }
  return c.ports;
}
#else
std::map<std::string, WinmmPort> winmmPortNames(bool, const std::vector<std::string>&) { return {}; }
#endif

}  // namespace tormix::midi::detail
