// Windows transport: through Focusrite's own driver, which holds the whole USB device (no
// WinUSB or libusb on any interface) and runs the Scarlett 2 session itself: the init, the
// sequence numbers and the notification endpoint. Its software root device has a user-mode
// interface ({ac4d0455-50d7-4498-b3cd-9a41d130b759}, reference string "PAL", open to every
// user) that Focusrite's own library (FocusritePal64.dll) uses. IOCTL 0x222008 on it takes
//   {u64 device handle, u16 category, u16 op, u32 0} + payload
// and answers {u32 status, u32 length} + data. Category and op are the two halves of a
// Scarlett 2 command (GET_METER 0x1001 is category 1, op 1); the driver adds the packet header,
// sends it on the control interface, waits for the ACK and reads the answer. Category 0x400 with
// handle 0 talks to the driver itself; op 4 is its state, which starts with the device's handle.
//
// The Transport interface is packet level (it is the USB side on the Mac), so this one turns
// each command packet into one IOCTL and hands the answer back as a response packet, with the
// ACK queued. Init 1 isn't sent: the driver has done the init and owns the sequence numbers.
// Writes go the same way (checked: SET_DATA/DATA_CMD, SET_MIX, SET_MUX). Device notifications
// aren't read: waitNotification only gives ACKs, and the backend reads the state every 2 s. The
// driver has them on IOCTL 0x22200C if ever needed: a pending read that gives 16 bytes,
// {u32 kind, u32 bits, u64 device handle}, kind 0x20 being a device's notification word.

#include "tormix/scarlett2/client.hpp"

#include <windows.h>
#include <cfgmgr32.h>

#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <string_view>

namespace tormix::scarlett2 {

namespace {

constexpr GUID kPalInterface = {0xac4d0455, 0x50d7, 0x4498, {0xb3, 0xcd, 0x9a, 0x41, 0xd1, 0x30, 0xb7, 0x59}};
constexpr DWORD kIoctlVersion = 0x222000;
constexpr DWORD kIoctlTransact = 0x222008;
constexpr std::uint16_t kDriverCategory = 0x400;
constexpr std::uint16_t kDriverStateOp = 4;
constexpr std::size_t kDriverStateSize = 0x58;
constexpr DWORD kTimeoutMs = 2000;

std::string lastError(std::string_view what) {
  const DWORD e = GetLastError();
  char buf[256] = {};
  FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, sizeof buf, nullptr);
  std::string text = buf;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) text.pop_back();
  return std::format("{}: {} (error {})", what, text, e);
}

std::string narrow(const std::wstring& w) {
  std::string s;
  for (wchar_t c : w) s += c < 0x80 ? static_cast<char>(c) : '?';
  return s;
}

// Every present device interface of `guid`, as paths for CreateFile.
std::vector<std::wstring> interfacePaths(const GUID& guid) {
  std::vector<std::wstring> out;
  ULONG len = 0;
  auto* g = const_cast<GUID*>(&guid);
  if (CM_Get_Device_Interface_List_SizeW(&len, g, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
    return out;
  std::vector<wchar_t> buf(len);
  if (CM_Get_Device_Interface_ListW(g, nullptr, buf.data(), len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
    return out;
  for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) out.emplace_back(p);
  return out;
}

struct UsbId {
  const Model* model = nullptr;
  std::string serial;
};

// The first present Focusrite USB device of a known model, from its instance id
// (USB\VID_1235&PID_8201\<serial>).
std::optional<UsbId> findScarlett() {
  ULONG len = 0;
  if (CM_Get_Device_ID_List_SizeW(&len, L"USB", CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT) !=
      CR_SUCCESS)
    return std::nullopt;
  std::vector<wchar_t> buf(len);
  if (CM_Get_Device_ID_ListW(L"USB", buf.data(), len, CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT) !=
      CR_SUCCESS)
    return std::nullopt;
  const std::wstring vid = std::format(L"USB\\VID_{:04X}&PID_", kFocusriteVendorId);
  for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) {
    std::wstring id = p;
    for (auto& c : id) c = static_cast<wchar_t>(towupper(c));
    if (!id.starts_with(vid) || id.size() < vid.size() + 4) continue;
    if (id.find(L"&MI_") != std::wstring::npos) continue;  // an interface, not the device
    const auto pid = static_cast<std::uint16_t>(std::wcstoul(id.substr(vid.size(), 4).c_str(), nullptr, 16));
    if (const Model* m = findModel(pid)) {
      const auto slash = id.rfind(L'\\');
      return UsbId{m, slash == std::wstring::npos ? std::string() : narrow(std::wstring(p).substr(slash + 1))};
    }
  }
  return std::nullopt;
}

class Pal {
 public:
  explicit Pal(HANDLE h) : h_(h) {}
  ~Pal() { CloseHandle(h_); }
  Pal(const Pal&) = delete;
  Pal& operator=(const Pal&) = delete;

  // One request; `out` gets what the driver wrote.
  std::expected<DWORD, std::string> ioctl(DWORD code, std::span<const std::uint8_t> in, std::span<std::uint8_t> out) {
    std::lock_guard lock(m_);
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return std::unexpected(lastError("CreateEvent"));
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h_, code, const_cast<std::uint8_t*>(in.data()), static_cast<DWORD>(in.size()), out.data(),
                              static_cast<DWORD>(out.size()), &got, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResultEx(h_, &ov, &got, kTimeoutMs, FALSE);
    std::string err;
    if (!ok) {
      err = lastError(std::format("Focusrite driver request {:#x}", code));
      CancelIoEx(h_, &ov);
      (void)GetOverlappedResult(h_, &ov, &got, TRUE);  // wait for the cancel before the buffers go
    }
    CloseHandle(ov.hEvent);
    if (!ok) return std::unexpected(err);
    return got;
  }

  // A message on the driver's transact channel: the answer's data, or why not. Device answers
  // carry their length; the driver's own ops leave it 0, so `whole` takes all it wrote.
  std::expected<std::vector<std::uint8_t>, std::string> transact(std::uint64_t handle, std::uint16_t category,
                                                                 std::uint16_t op, std::span<const std::uint8_t> payload,
                                                                 std::size_t responseSize, bool whole = false) {
    std::vector<std::uint8_t> in(16 + payload.size(), 0);
    std::memcpy(in.data(), &handle, 8);
    std::memcpy(in.data() + 8, &category, 2);
    std::memcpy(in.data() + 10, &op, 2);
    if (!payload.empty()) std::memcpy(in.data() + 16, payload.data(), payload.size());
    std::vector<std::uint8_t> out(8 + responseSize, 0);
    auto got = ioctl(kIoctlTransact, in, out);
    if (!got) return std::unexpected(got.error());
    if (*got < 8) return std::unexpected(std::format("Focusrite driver answered {} bytes", *got));
    const std::uint32_t status = readLe32(out, 0);
    if (status != 0) return std::unexpected(std::format("Focusrite driver reports error {:#x}", status));
    const std::size_t len = whole ? *got - 8 : std::min<std::size_t>(readLe32(out, 4), *got - 8);
    return std::vector<std::uint8_t>(out.begin() + 8, out.begin() + 8 + static_cast<std::ptrdiff_t>(len));
  }

 private:
  HANDLE h_;
  std::mutex m_;
};

class WinTransport final : public Transport {
 public:
  WinTransport(std::unique_ptr<Pal> pal, std::uint64_t handle) : pal_(std::move(pal)), handle_(handle) {}

  // The command is kept and sent when its answer is read: the driver does both in one request,
  // and the answer's size is only known then.
  std::expected<void, std::string> controlOut(std::uint8_t request, std::span<const std::uint8_t> data) override {
    if (request != kRequestCommand) return std::unexpected(std::format("request {} isn't passed on by the driver", request));
    auto pkt = decodePacket(data);
    if (!pkt) return std::unexpected(pkt.error());
    {
      std::lock_guard lock(m_);
      pending_ = std::move(*pkt);
      notes_.push_back(kNotifyAck);
    }
    cv_.notify_all();
    return {};
  }

  std::expected<std::vector<std::uint8_t>, std::string> controlIn(std::uint8_t request, std::uint16_t length) override {
    if (request == kRequestInit) return std::vector<std::uint8_t>(length, 0);  // the driver did this step
    if (request != kRequestResponse) return std::unexpected(std::format("request {} isn't passed on by the driver", request));
    std::optional<Packet> pkt;
    {
      std::lock_guard lock(m_);
      pkt.swap(pending_);
    }
    if (!pkt) return std::unexpected("no command waiting for its answer");
    const std::size_t size = length > kHeaderSize ? length - kHeaderSize : 0;
    std::vector<std::uint8_t> data;
    if (pkt->cmd != cmd::Init1) {  // Init 1 stays local: the driver's session keeps its sequence numbers
      auto r = pal_->transact(handle_, static_cast<std::uint16_t>(pkt->cmd >> 12),
                              static_cast<std::uint16_t>(pkt->cmd & 0xfff), pkt->data, size);
      if (!r) return std::unexpected(r.error());
      data = std::move(*r);
    }
    return encodeRequest(pkt->cmd, pkt->seq, data);
  }

  std::optional<std::uint32_t> waitNotification(std::chrono::milliseconds timeout) override {
    std::unique_lock lock(m_);
    if (!cv_.wait_for(lock, timeout, [&] { return !notes_.empty(); })) return std::nullopt;
    const auto v = notes_.front();
    notes_.pop_front();
    return v;
  }

 private:
  std::unique_ptr<Pal> pal_;
  std::uint64_t handle_;
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::uint32_t> notes_;
  std::optional<Packet> pending_;
};

}  // namespace

bool knownModelPlugged() { return findScarlett().has_value(); }

std::expected<UsbDevice, std::string> openUsb() {
  const auto usb = findScarlett();
  if (!usb) return std::unexpected("no supported Focusrite Scarlett is connected (known: Scarlett 18i20 2nd Gen)");
  const Model& model = *usb->model;

  std::wstring path;
  for (auto& p : interfacePaths(kPalInterface))
    if (p.size() >= 4 && _wcsicmp(p.c_str() + p.size() - 4, L"\\PAL") == 0) path = p;
  if (path.empty())
    return std::unexpected(std::format("{} found, but Focusrite's driver offers no control channel. Is the "
                                       "Focusrite USB driver (4.x) installed?",
                                       model.name));
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
  if (h == INVALID_HANDLE_VALUE) return std::unexpected(lastError(std::format("{}: can't open Focusrite's driver", model.name)));
  auto pal = std::make_unique<Pal>(h);

  std::uint8_t version[16] = {};
  if (auto r = pal->ioctl(kIoctlVersion, {}, version); !r) return std::unexpected(std::format("{}: {}", model.name, r.error()));
  if (readLe32(version, 0) < 0x7000)
    return std::unexpected(std::format("{}: Focusrite's driver is too old (interface {:#x}, needs 0x7000)", model.name,
                                       readLe32(version, 0)));

  auto state = pal->transact(0, kDriverCategory, kDriverStateOp, {}, kDriverStateSize, true);
  if (!state) return std::unexpected(std::format("{}: {}", model.name, state.error()));
  std::uint64_t handle = 0;
  if (state->size() >= 8) std::memcpy(&handle, state->data(), 8);
  if (handle == 0) return std::unexpected(std::format("{} found, but Focusrite's driver has no device open", model.name));

  UsbDevice dev;
  dev.model = &model;
  dev.serial = usb->serial;
  dev.transport = std::make_unique<WinTransport>(std::move(pal), handle);
  return dev;
}

}  // namespace tormix::scarlett2
