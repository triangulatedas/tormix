// Linux: a Scarlett's controls through alsa-lib (the kernel driver's, see alsa_connection.hpp).

#include <format>

#include "tormix/mixer/alsa_card.hpp"
#include "tormix/scarlett2/alsa_connection.hpp"

namespace tormix::scarlett2 {

std::expected<std::unique_ptr<Connection>, std::string> openAlsa() {
  std::string problem = "no supported Scarlett is connected";
  for (const int card : mixer::alsaCards()) {
    const auto usb = mixer::usbDeviceOfCard(card);
    const auto ids = usb ? mixer::usbIds(*usb) : std::nullopt;
    const Model* model = ids && ids->vendor == kFocusriteVendorId ? findModel(ids->product) : nullptr;
    if (!model) continue;
    auto controls = mixer::openAlsaControls(card);
    if (!controls) continue;
    auto c = connectAlsa(std::move(controls), *model, mixer::sysfsValue(*usb / "serial"));
    if (c) return c;
    problem = std::format("{}: {}", model->name, c.error());
  }
  return std::unexpected(problem);
}

}  // namespace tormix::scarlett2
