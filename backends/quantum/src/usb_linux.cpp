// Linux: the Quantum's control interface through usbfs (/dev/bus/usb), the kernel's own USB
// access for programs. No library: the device node, read() for the descriptors and a few
// ioctls. snd-usb-audio keeps the audio and MIDI interfaces; the control interface has no
// kernel driver, so claiming it takes nothing away. Access for the logged-in user comes from
// Tormix's udev rule (installer/linux/70-tormix.rules).
//
// The clock and the rate belong to snd-usb-audio (its interfaces): read from its ALSA card,
// its controls (readClock) and /proc (the rate of an open stream).

#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <systemd/sd-device.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>

#include "tormix/mixer/alsa_card.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/quantum/usb.hpp"

namespace tormix::quantum::usb {

namespace {

namespace fs = std::filesystem;

constexpr unsigned kControlTimeoutMs = 1000;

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

// ---- the ALSA card ----

class AlsaSide final : public AudioSide {
 public:
  explicit AlsaSide(int card) : card_(card) {}

  std::expected<AudioState, std::string> read() override {
    const auto controls = mixer::openAlsaControls(card_);
    if (!controls) return std::unexpected(std::format("can't open sound card {}'s controls", card_));
    AudioState st = readClock(*controls);
    st.rate = openRate();
    return st;
  }

 private:
  // The rate of a stream open on the card ("rate: 48000 (48000/1)" in its hw_params); 0 when
  // none is (the file says "closed").
  unsigned openRate() const {
    std::error_code ec;
    for (const auto& pcm : fs::directory_iterator(std::format("/proc/asound/card{}", card_), ec)) {
      if (!pcm.path().filename().string().starts_with("pcm")) continue;
      std::ifstream f(pcm.path() / "sub0" / "hw_params");
      for (std::string line; std::getline(f, line);) {
        constexpr std::string_view kRate = "rate: ";
        if (!line.starts_with(kRate)) continue;
        const auto number = std::string_view(line).substr(kRate.size());
        if (const auto rate = platform::parseUnsigned(number.substr(0, number.find(' '))); rate && *rate > 0)
          return static_cast<unsigned>(*rate);
      }
    }
    return 0;
  }

  int card_;
};

struct Candidate {
  fs::path sysfs;
  fs::path node;
  std::uint16_t vendor = 0;
  std::uint16_t product = 0;
};

std::vector<Candidate> candidates() {
  std::vector<Candidate> out;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator("/sys/bus/usb/devices", ec)) {
    const auto ids = mixer::usbIds(e.path());
    if (!ids || (ids->vendor != kVendorFender && ids->vendor != kVendorPreSonus)) continue;
    const auto bus = platform::parseUnsigned(mixer::sysfsValue(e.path() / "busnum"));
    const auto dev = platform::parseUnsigned(mixer::sysfsValue(e.path() / "devnum"));
    if (!bus || !dev) continue;
    out.push_back({e.path(), std::format("/dev/bus/usb/{:03}/{:03}", *bus, *dev), ids->vendor, ids->product});
  }
  std::ranges::sort(out, {}, &Candidate::node);
  return out;
}

// A udev property of a device ("" when it has none): what udev's rules worked out, which
// PipeWire names things after.
std::string udevProperty(const fs::path& syspath, const char* key) {
  sd_device* d = nullptr;
  if (sd_device_new_from_syspath(&d, syspath.c_str()) < 0) return {};
  const char* v = nullptr;
  std::string out;
  if (sd_device_get_property_value(d, key, &v) >= 0 && v) out = v;
  sd_device_unref(d);
  return out;
}

int openNode(const Candidate& c, std::string& why) {
  const int fd = ::open(c.node.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0)
    why = errno == EACCES ? std::format("no permission to open {} (Tormix's udev rule, 70-tormix.rules, gives it)", c.node.string())
                          : std::format("can't open {}: {}", c.node.string(), errnoText(errno));
  return fd;
}

// What the device tells about itself, from its open node: its descriptors and their strings
// (names, clocks, the control interface; Device::control.number is -1 without one) and its
// ALSA card. Sends only standard GET_DESCRIPTOR requests; claims nothing.
std::expected<Device, std::string> readDevice(const Candidate& c, int fd) {
  // read() gives the device descriptor, then each configuration with everything in it.
  std::vector<std::uint8_t> desc(65536);
  const auto n = ::read(fd, desc.data(), desc.size());
  if (n < 18 + 9) return std::unexpected(std::format("{}: can't read its descriptors", c.node.string()));
  desc.resize(static_cast<std::size_t>(n));
  auto config = parseConfiguration(std::span(desc).subspan(desc[0]));
  if (!config) return std::unexpected(std::format("{}: {}", c.node.string(), config.error()));

  Device d;
  d.vendorId = c.vendor;
  d.productId = c.product;
  d.path = c.node.string();
  d.sysfsPath = c.sysfs.string();
  if (const auto control = findControlInterface(*config)) d.control = *control;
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
  if (a.interfaceNumber >= 0) {
    d.findAudio = [sysfs = c.sysfs, number = a.interfaceNumber]() -> std::unique_ptr<AudioSide> {
      const auto card = mixer::cardOfUsbInterface(sysfs, number);
      return card ? std::make_unique<AlsaSide>(card->number) : nullptr;
    };
    if (const auto card = mixer::cardOfUsbInterface(c.sysfs, a.interfaceNumber)) {
      d.audio = std::make_unique<AlsaSide>(card->number);
      d.audioId = udevProperty(card->sysfs, "ID_ID");
    }
  }
  return d;
}

}  // namespace

std::expected<Device, std::string> openUsb() {
  const auto found = candidates();
  if (found.empty()) return std::unexpected("no Quantum (Fender or PreSonus USB device) is connected");
  std::string why;
  for (const auto& c : found) {
    const int fd = openNode(c, why);
    if (fd < 0) continue;
    auto d = readDevice(c, fd);
    if (!d || d->control.number < 0) {
      ::close(fd);
      why = d ? std::format("{} has no control interface", c.node.string()) : d.error();
      continue;
    }
    unsigned number = static_cast<unsigned>(d->control.number);
    if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &number) < 0) {
      const int e = errno;
      ::close(fd);
      why = e == EBUSY ? std::format("another program holds the control interface of {}", c.node.string())
                       : std::format("can't claim the control interface of {}: {}", c.node.string(), errnoText(e));
      continue;
    }
    usbdevfs_setinterface alt{number, static_cast<unsigned>(d->control.altSetting)};
    if (ioctl(fd, USBDEVFS_SETINTERFACE, &alt) < 0) {
      const int e = errno;
      (void)ioctl(fd, USBDEVFS_RELEASEINTERFACE, &number);  // giving up on this device anyway
      ::close(fd);
      why = std::format("can't select the control interface's altsetting: {}", errnoText(e));
      continue;
    }
    d->link = std::make_unique<UsbfsLink>(fd, d->control);
    return std::move(*d);
  }
  return std::unexpected(why);
}

std::expected<Device, std::string> describeUsb(std::string_view sysfsPath) {
  std::string why = sysfsPath.empty() ? "no Quantum (Fender or PreSonus USB device) is connected"
                                      : std::format("no Fender or PreSonus USB device at {}", sysfsPath);
  for (const auto& c : candidates()) {
    std::error_code ec;
    if (!sysfsPath.empty() && !fs::equivalent(c.sysfs, fs::path(sysfsPath), ec)) continue;
    const int fd = openNode(c, why);
    if (fd < 0) continue;
    auto d = readDevice(c, fd);
    ::close(fd);
    if (d) return d;
    why = d.error();
  }
  return std::unexpected(why);
}

}  // namespace tormix::quantum::usb
