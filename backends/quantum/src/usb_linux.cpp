// Linux: the Quantum's control interface through usbfs (/dev/bus/usb), the kernel's own USB
// access for programs. No library: the device node, read() for the descriptors and a few
// ioctls. snd-usb-audio keeps the audio and MIDI interfaces; the control interface has no
// kernel driver, so claiming it takes nothing away. Access for the logged-in user comes from
// Tormix's udev rule (installer/linux/70-tormix.rules).

#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>

#include "tormix/quantum/usb.hpp"

namespace tormix::quantum::usb {

namespace {

namespace fs = std::filesystem;

constexpr unsigned kControlTimeoutMs = 1000;

std::string readSysfs(const fs::path& p) {
  std::ifstream f(p);
  std::string s;
  std::getline(f, s);
  return s;
}

std::optional<unsigned> hexValue(const std::string& s) {
  if (s.empty()) return std::nullopt;
  char* end = nullptr;
  const auto v = std::strtoul(s.c_str(), &end, 16);
  return end && *end == '\0' ? std::optional<unsigned>(static_cast<unsigned>(v)) : std::nullopt;
}

std::string errnoText(int e) { return std::strerror(e); }

class UsbfsLink final : public Link {
 public:
  UsbfsLink(int fd, const Interface& control) : fd_(fd), control_(control) {}
  ~UsbfsLink() override {
    unsigned n = static_cast<unsigned>(control_.number);
    (void)ioctl(fd_, USBDEVFS_RELEASEINTERFACE, &n);  // closing releases it too
    ::close(fd_);
  }
  UsbfsLink(const UsbfsLink&) = delete;
  UsbfsLink& operator=(const UsbfsLink&) = delete;

  std::expected<std::vector<std::uint8_t>, std::string> vendorIn(std::uint8_t request, std::uint16_t value,
                                                                std::uint16_t length) override {
    std::vector<std::uint8_t> buf(length);
    usbdevfs_ctrltransfer t{};
    t.bRequestType = 0xC1;  // IN, vendor, interface
    t.bRequest = request;
    t.wValue = value;
    t.wIndex = static_cast<std::uint16_t>(control_.number);
    t.wLength = length;
    t.timeout = kControlTimeoutMs;
    t.data = buf.data();
    const int n = ioctl(fd_, USBDEVFS_CONTROL, &t);
    if (n < 0) return std::unexpected(std::format("vendor request {}: {}", request, errnoText(errno)));
    buf.resize(static_cast<std::size_t>(n));
    return buf;
  }

  std::expected<void, std::string> send(std::span<const std::uint8_t> data) override {
    usbdevfs_bulktransfer t{};
    t.ep = control_.bulkOut;
    t.len = static_cast<unsigned>(data.size());
    t.timeout = kControlTimeoutMs;
    t.data = const_cast<std::uint8_t*>(data.data());  // the kernel only reads it for OUT
    const int n = ioctl(fd_, USBDEVFS_BULK, &t);
    if (n < 0) return std::unexpected(std::format("sending to the device: {}", errnoText(errno)));
    if (static_cast<std::size_t>(n) != data.size())
      return std::unexpected(std::format("sent {} of {} bytes", n, data.size()));
    return {};
  }

  std::expected<std::vector<std::uint8_t>, std::string> receive(std::size_t maxLength,
                                                               std::chrono::milliseconds timeout) override {
    std::vector<std::uint8_t> buf(maxLength);
    usbdevfs_bulktransfer t{};
    t.ep = control_.bulkIn;
    t.len = static_cast<unsigned>(buf.size());
    t.timeout = static_cast<unsigned>(timeout.count());
    t.data = buf.data();
    const int n = ioctl(fd_, USBDEVFS_BULK, &t);
    if (n < 0) {
      if (errno == ETIMEDOUT) return std::unexpected("the device didn't answer");
      return std::unexpected(std::format("reading from the device: {}", errnoText(errno)));
    }
    buf.resize(static_cast<std::size_t>(n));
    return buf;
  }

 private:
  int fd_;
  Interface control_;
};

// GET_DESCRIPTOR (string), standard, from the device; "" when it has none.
std::string readString(int fd, std::uint8_t index, std::uint16_t lang) {
  if (index == 0) return {};
  std::vector<std::uint8_t> buf(255);
  usbdevfs_ctrltransfer t{};
  t.bRequestType = 0x80;
  t.bRequest = 6;
  t.wValue = static_cast<std::uint16_t>(0x0300 | index);
  t.wIndex = lang;
  t.wLength = static_cast<std::uint16_t>(buf.size());
  t.timeout = kControlTimeoutMs;
  t.data = buf.data();
  const int n = ioctl(fd, USBDEVFS_CONTROL, &t);
  if (n < 2) return {};
  buf.resize(static_cast<std::size_t>(n));
  return stringDescriptorText(buf);
}

std::uint16_t firstLanguage(int fd) {
  std::vector<std::uint8_t> buf(255);
  usbdevfs_ctrltransfer t{};
  t.bRequestType = 0x80;
  t.bRequest = 6;
  t.wValue = 0x0300;
  t.wLength = static_cast<std::uint16_t>(buf.size());
  t.timeout = kControlTimeoutMs;
  t.data = buf.data();
  const int n = ioctl(fd, USBDEVFS_CONTROL, &t);
  return n >= 4 ? static_cast<std::uint16_t>(buf[2] | (buf[3] << 8)) : 0x0409;
}

std::vector<std::string> channelNames(int fd, std::uint16_t lang, const std::optional<Terminal>& t) {
  std::vector<std::string> names;
  if (!t) return names;
  for (int c = 0; c < t->channels; ++c) {
    const int index = t->firstChannelName + c;
    names.push_back(t->firstChannelName && index < 256 ? readString(fd, static_cast<std::uint8_t>(index), lang) : "");
  }
  return names;
}

struct Candidate {
  fs::path node;
  std::uint16_t vendor = 0;
  std::uint16_t product = 0;
};

std::vector<Candidate> candidates() {
  std::vector<Candidate> out;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator("/sys/bus/usb/devices", ec)) {
    const auto vendor = hexValue(readSysfs(e.path() / "idVendor"));
    const auto product = hexValue(readSysfs(e.path() / "idProduct"));
    if (!vendor || !product || (*vendor != kVendorFender && *vendor != kVendorPreSonus)) continue;
    const auto bus = readSysfs(e.path() / "busnum");
    const auto dev = readSysfs(e.path() / "devnum");
    if (bus.empty() || dev.empty()) continue;
    out.push_back({std::format("/dev/bus/usb/{:03}/{:03}", std::stoi(bus), std::stoi(dev)),
                   static_cast<std::uint16_t>(*vendor), static_cast<std::uint16_t>(*product)});
  }
  std::ranges::sort(out, {}, &Candidate::node);
  return out;
}

}  // namespace

std::expected<Device, std::string> openUsb() {
  const auto found = candidates();
  if (found.empty()) return std::unexpected("no Quantum (Fender or PreSonus USB device) is connected");
  std::string why;
  for (const auto& c : found) {
    const int fd = ::open(c.node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
      why = errno == EACCES ? std::format("no permission to open {} (Tormix's udev rule, 70-tormix.rules, gives it)", c.node.string())
                            : std::format("can't open {}: {}", c.node.string(), errnoText(errno));
      continue;
    }
    // read() gives the device descriptor, then each configuration with everything in it.
    std::vector<std::uint8_t> desc(65536);
    const auto n = ::read(fd, desc.data(), desc.size());
    if (n < 18 + 9) {
      ::close(fd);
      why = std::format("{}: can't read its descriptors", c.node.string());
      continue;
    }
    desc.resize(static_cast<std::size_t>(n));
    auto config = parseConfiguration(std::span(desc).subspan(desc[0]));
    if (!config) {
      ::close(fd);
      why = std::format("{}: {}", c.node.string(), config.error());
      continue;
    }
    const auto control = findControlInterface(*config);
    if (!control) {
      ::close(fd);
      why = std::format("{} has no control interface", c.node.string());
      continue;
    }

    unsigned number = static_cast<unsigned>(control->number);
    if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &number) < 0) {
      const int e = errno;
      ::close(fd);
      why = e == EBUSY ? std::format("another program holds the control interface of {}", c.node.string())
                       : std::format("can't claim the control interface of {}: {}", c.node.string(), errnoText(e));
      continue;
    }
    usbdevfs_setinterface alt{number, static_cast<unsigned>(control->altSetting)};
    if (ioctl(fd, USBDEVFS_SETINTERFACE, &alt) < 0) {
      const int e = errno;
      (void)ioctl(fd, USBDEVFS_RELEASEINTERFACE, &number);  // giving up on this device anyway
      ::close(fd);
      why = std::format("can't select the control interface's altsetting: {}", errnoText(e));
      continue;
    }

    Device d;
    d.vendorId = c.vendor;
    d.productId = c.product;
    d.path = c.node.string();
    d.control = *control;
    const auto lang = firstLanguage(fd);
    d.product = readString(fd, desc[15], lang);
    d.serial = readString(fd, desc[16], lang);
    d.captureChannels = channelNames(fd, lang, captureTerminal(config->audio));
    d.playbackChannels = channelNames(fd, lang, playbackTerminal(config->audio));
    const auto& a = config->audio;
    for (const auto& clock : a.clocks) {
      const auto pin = std::ranges::find(a.clockSelectorInputs, clock.id);
      d.clocks.push_back({.selectorValue = pin == a.clockSelectorInputs.end()
                                               ? 0
                                               : static_cast<int>(pin - a.clockSelectorInputs.begin()) + 1,
                          .id = clock.id,
                          .internal = clock.internal,
                          .name = readString(fd, clock.nameIndex, lang)});
    }
    d.link = std::make_unique<UsbfsLink>(fd, *control);
    return d;
  }
  return std::unexpected(why);
}

}  // namespace tormix::quantum::usb
