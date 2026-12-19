// Linux: the Quantum's control interface through usbfs (/dev/bus/usb), the kernel's own USB
// access for programs. No library: the device node, read() for the descriptors and a few
// ioctls. snd-usb-audio keeps the audio and MIDI interfaces; the control interface has no
// kernel driver, so claiming it takes nothing away. Access for the logged-in user comes from
// Tormix's udev rule (installer/linux/70-tormix.rules).
//
// The clock and the rate belong to snd-usb-audio (its interfaces): read from its ALSA card,
// the control device's ioctls (the clock selector, each clock's validity) and /proc (the rate
// of an open stream). Also no library.

#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <systemd/sd-device.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>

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

// ---- the ALSA card ----

std::string elemName(const snd_ctl_elem_id& id) {
  const auto* n = reinterpret_cast<const char*>(id.name);
  return std::string(n, strnlen(n, sizeof(id.name)));
}

class AlsaSide final : public AudioSide {
 public:
  explicit AlsaSide(int card) : card_(card) {}

  std::expected<AudioState, std::string> read() override {
    const auto path = std::format("/dev/snd/controlC{}", card_);
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::unexpected(std::format("can't open {}: {}", path, errnoText(errno)));
    AudioState st;
    const auto ids = list(fd);
    // The clock selector: snd-usb-audio names it "<name> Clock Source", its items after the clocks.
    for (const auto& id : ids) {
      if (id.iface != SNDRV_CTL_ELEM_IFACE_MIXER || !elemName(id).ends_with("Clock Source")) continue;
      snd_ctl_elem_info info{};
      info.id = id;
      if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0 || info.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) continue;
      for (unsigned i = 0; i < info.value.enumerated.items; ++i) {
        snd_ctl_elem_info item{};
        item.id = id;
        item.value.enumerated.item = i;
        if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &item) < 0) break;
        st.clocks.emplace_back(item.value.enumerated.name, strnlen(item.value.enumerated.name, sizeof(item.value.enumerated.name)));
      }
      snd_ctl_elem_value v{};
      v.id = id;
      if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &v) == 0) st.clock = static_cast<int>(v.value.enumerated.item[0]);
      break;
    }
    // "<clock> Validity" (card interface): whether that clock has a signal.
    for (const auto& clock : st.clocks) {
      std::optional<bool> valid;
      for (const auto& id : ids) {
        if (id.iface != SNDRV_CTL_ELEM_IFACE_CARD || elemName(id) != clock + " Validity") continue;
        snd_ctl_elem_value v{};
        v.id = id;
        if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &v) == 0) valid = v.value.integer.value[0] != 0;
      }
      st.clockValid.push_back(valid);
    }
    ::close(fd);
    st.rate = openRate();
    return st;
  }

 private:
  static std::vector<snd_ctl_elem_id> list(int fd) {
    snd_ctl_elem_list l{};
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) < 0 || l.count == 0) return {};
    std::vector<snd_ctl_elem_id> ids(l.count);
    l.space = l.count;
    l.pids = ids.data();
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) < 0) return {};
    ids.resize(l.used);
    return ids;
  }

  // The rate of a stream open on the card ("rate: 48000 (48000/1)" in its hw_params); 0 when
  // none is (the file says "closed").
  unsigned openRate() const {
    std::error_code ec;
    for (const auto& pcm : fs::directory_iterator(std::format("/proc/asound/card{}", card_), ec)) {
      if (!pcm.path().filename().string().starts_with("pcm")) continue;
      std::ifstream f(pcm.path() / "sub0" / "hw_params");
      for (std::string line; std::getline(f, line);) {
        if (!line.starts_with("rate: ")) continue;
        unsigned rate = 0;
        std::istringstream(line.substr(6)) >> rate;
        if (rate) return rate;
      }
    }
    return 0;
  }

  int card_;
};

// The ALSA card of the device's audio control interface: <device>/<device>:<config>.<if>/sound/cardN.
std::optional<std::pair<int, fs::path>> alsaCard(const fs::path& sysfs, int audioInterface) {
  std::error_code ec;
  const auto suffix = std::format(".{}", audioInterface);
  for (const auto& intf : fs::directory_iterator(sysfs, ec)) {
    const auto name = intf.path().filename().string();
    if (!name.contains(':') || !name.ends_with(suffix)) continue;
    std::error_code ec2;
    for (const auto& snd : fs::directory_iterator(intf.path() / "sound", ec2)) {
      const auto card = snd.path().filename().string();
      if (card.starts_with("card")) {
        int n = -1;
        std::istringstream(card.substr(4)) >> n;
        if (n >= 0) return std::pair{n, snd.path()};
      }
    }
  }
  return std::nullopt;
}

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
    const auto vendor = hexValue(readSysfs(e.path() / "idVendor"));
    const auto product = hexValue(readSysfs(e.path() / "idProduct"));
    if (!vendor || !product || (*vendor != kVendorFender && *vendor != kVendorPreSonus)) continue;
    const auto bus = readSysfs(e.path() / "busnum");
    const auto dev = readSysfs(e.path() / "devnum");
    if (bus.empty() || dev.empty()) continue;
    out.push_back({e.path(), std::format("/dev/bus/usb/{:03}/{:03}", std::stoi(bus), std::stoi(dev)),
                   static_cast<std::uint16_t>(*vendor), static_cast<std::uint16_t>(*product)});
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
  if (a.interfaceNumber >= 0)
    if (const auto card = alsaCard(c.sysfs, a.interfaceNumber)) {
      d.audio = std::make_unique<AlsaSide>(card->first);
      d.audioId = udevProperty(card->second, "ID_ID");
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
