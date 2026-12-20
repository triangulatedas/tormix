// Linux: a sound card's controls through alsa-lib, and the card's USB device in sysfs.

#include <alsa/asoundlib.h>

#include <cmath>
#include <format>
#include <map>

#include "tormix/mixer/alsa_card.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/text.hpp"

namespace tormix::mixer {

namespace fs = std::filesystem;

namespace {

std::string alsaError(int err) { return snd_strerror(err); }

class CardControls final : public AlsaControls {
 public:
  explicit CardControls(snd_ctl_t* ctl) : ctl_(ctl) {
    snd_ctl_elem_list_t* list = nullptr;
    snd_ctl_elem_list_alloca(&list);
    if (snd_ctl_elem_list(ctl_, list) < 0) return;
    const unsigned count = snd_ctl_elem_list_get_count(list);
    if (snd_ctl_elem_list_alloc_space(list, count) < 0) return;
    if (snd_ctl_elem_list(ctl_, list) == 0)
      for (unsigned i = 0; i < snd_ctl_elem_list_get_used(list); ++i)
        numids_.emplace(snd_ctl_elem_list_get_name(list, i), snd_ctl_elem_list_get_numid(list, i));
    snd_ctl_elem_list_free_space(list);
  }
  ~CardControls() override { snd_ctl_close(ctl_); }
  CardControls(const CardControls&) = delete;
  CardControls& operator=(const CardControls&) = delete;

  std::vector<std::string> names() override {
    std::vector<std::string> out;
    for (const auto& [name, id] : numids_) out.push_back(name);
    return out;
  }

  std::expected<std::vector<long>, std::string> read(std::string_view name) override {
    Elem e;
    if (auto ok = find(name, e); !ok) return std::unexpected(ok.error());
    if (int err = snd_ctl_elem_read(ctl_, e.value); err < 0)
      return std::unexpected(std::format("reading \"{}\": {}", name, alsaError(err)));
    std::vector<long> out;
    for (unsigned i = 0; i < e.count; ++i) {
      switch (e.type) {
        case SND_CTL_ELEM_TYPE_BOOLEAN: out.push_back(snd_ctl_elem_value_get_boolean(e.value, i)); break;
        case SND_CTL_ELEM_TYPE_INTEGER: out.push_back(snd_ctl_elem_value_get_integer(e.value, i)); break;
        case SND_CTL_ELEM_TYPE_ENUMERATED: out.push_back(static_cast<long>(snd_ctl_elem_value_get_enumerated(e.value, i))); break;
        default: return std::unexpected(std::format("\"{}\" isn't a number, a switch or a choice", name));
      }
    }
    return out;
  }

  std::expected<void, std::string> write(std::string_view name, long value) override {
    Elem e;
    if (auto ok = find(name, e); !ok) return std::unexpected(ok.error());
    for (unsigned i = 0; i < e.count; ++i) {
      switch (e.type) {
        case SND_CTL_ELEM_TYPE_BOOLEAN: snd_ctl_elem_value_set_boolean(e.value, i, value != 0); break;
        case SND_CTL_ELEM_TYPE_INTEGER: snd_ctl_elem_value_set_integer(e.value, i, value); break;
        case SND_CTL_ELEM_TYPE_ENUMERATED: snd_ctl_elem_value_set_enumerated(e.value, i, static_cast<unsigned>(value)); break;
        default: return std::unexpected(std::format("\"{}\" isn't a number, a switch or a choice", name));
      }
    }
    if (int err = snd_ctl_elem_write(ctl_, e.value); err < 0)
      return std::unexpected(std::format("setting \"{}\": {}", name, alsaError(err)));
    return {};
  }

  std::vector<std::string> items(std::string_view name) override {
    Elem e;
    if (!find(name, e) || e.type != SND_CTL_ELEM_TYPE_ENUMERATED) return {};
    std::vector<std::string> out;
    const unsigned n = snd_ctl_elem_info_get_items(e.info);
    for (unsigned i = 0; i < n; ++i) {
      snd_ctl_elem_info_set_item(e.info, i);
      if (snd_ctl_elem_info(ctl_, e.info) < 0) return {};
      out.emplace_back(snd_ctl_elem_info_get_item_name(e.info));
    }
    return out;
  }

  std::optional<double> toDb(std::string_view name, long value) override {
    Elem e;
    long centi = 0;
    if (!find(name, e) || snd_ctl_convert_to_dB(ctl_, e.id, value, &centi) < 0) return std::nullopt;
    return static_cast<double>(centi) / 100.0;
  }

  std::optional<long> fromDb(std::string_view name, double db) override {
    Elem e;
    if (!find(name, e)) return std::nullopt;
    const long centi = std::lround(db * 100.0);
    long down = 0, up = 0;
    if (snd_ctl_convert_from_dB(ctl_, e.id, centi, &down, -1) < 0) return std::nullopt;
    if (snd_ctl_convert_from_dB(ctl_, e.id, centi, &up, 1) < 0) return down;
    // The nearer of the two values around `db`.
    const auto dDown = toDb(name, down), dUp = toDb(name, up);
    if (!dDown || !dUp) return down;
    return std::abs(*dUp - db) < std::abs(*dDown - db) ? up : down;
  }

 private:
  // A control's id, info and a value buffer.
  struct Elem {
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_info_t* info = nullptr;
    snd_ctl_elem_value_t* value = nullptr;
    snd_ctl_elem_type_t type = SND_CTL_ELEM_TYPE_NONE;
    unsigned count = 0;
    Elem() {
      snd_ctl_elem_id_malloc(&id);
      snd_ctl_elem_info_malloc(&info);
      snd_ctl_elem_value_malloc(&value);
    }
    ~Elem() {
      snd_ctl_elem_value_free(value);
      snd_ctl_elem_info_free(info);
      snd_ctl_elem_id_free(id);
    }
    Elem(const Elem&) = delete;
    Elem& operator=(const Elem&) = delete;
  };

  std::expected<void, std::string> find(std::string_view name, Elem& e) {
    const auto it = numids_.find(name);
    if (it == numids_.end()) return std::unexpected(std::format("no control \"{}\"", name));
    snd_ctl_elem_id_set_numid(e.id, it->second);
    snd_ctl_elem_info_set_id(e.info, e.id);
    if (int err = snd_ctl_elem_info(ctl_, e.info); err < 0)
      return std::unexpected(std::format("\"{}\": {}", name, alsaError(err)));
    snd_ctl_elem_info_get_id(e.info, e.id);
    snd_ctl_elem_value_set_id(e.value, e.id);
    e.type = snd_ctl_elem_info_get_type(e.info);
    e.count = snd_ctl_elem_info_get_count(e.info);
    return {};
  }

  snd_ctl_t* ctl_;
  std::map<std::string, unsigned, std::less<>> numids_;
};

}  // namespace

std::vector<int> alsaCards() {
  std::vector<int> out;
  for (int card = -1; snd_card_next(&card) == 0 && card >= 0;) out.push_back(card);
  return out;
}

std::unique_ptr<AlsaControls> openAlsaControls(int card) {
  snd_ctl_t* ctl = nullptr;
  if (snd_ctl_open(&ctl, std::format("hw:{}", card).c_str(), 0) < 0) return nullptr;
  return std::make_unique<CardControls>(ctl);
}

std::string sysfsValue(const fs::path& attribute) {
  const auto text = platform::readFile(attribute);
  return text ? std::string(platform::trim(*text)) : std::string{};
}

std::optional<UsbIds> usbIds(const fs::path& usbDevice) {
  const auto vendor = platform::parseUnsigned(sysfsValue(usbDevice / "idVendor"), 16);
  const auto product = platform::parseUnsigned(sysfsValue(usbDevice / "idProduct"), 16);
  if (!vendor || !product || *vendor > 0xFFFF || *product > 0xFFFF) return std::nullopt;
  return UsbIds{static_cast<std::uint16_t>(*vendor), static_cast<std::uint16_t>(*product)};
}

std::optional<fs::path> usbDeviceOfCard(int card) {
  std::error_code ec;
  const auto intf = fs::canonical(std::format("/sys/class/sound/card{}/device", card), ec);
  if (ec || !intf.filename().string().contains(':')) return std::nullopt;  // not a USB interface
  return intf.parent_path();
}

std::optional<CardOfUsb> cardOfUsbInterface(const fs::path& usbDevice, int interfaceNumber) {
  std::error_code ec;
  const auto suffix = std::format(".{}", interfaceNumber);
  for (const auto& intf : fs::directory_iterator(usbDevice, ec)) {
    const auto name = intf.path().filename().string();
    if (!name.contains(':') || !name.ends_with(suffix)) continue;
    std::error_code inner;
    for (const auto& sound : fs::directory_iterator(intf.path() / "sound", inner)) {
      const auto card = sound.path().filename().string();
      if (!card.starts_with("card")) continue;
      if (const auto n = platform::parseUnsigned(std::string_view(card).substr(4)))
        return CardOfUsb{static_cast<int>(*n), sound.path()};
    }
  }
  return std::nullopt;
}

}  // namespace tormix::mixer
