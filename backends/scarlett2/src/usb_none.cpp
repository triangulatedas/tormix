// Systems without direct USB control. On Linux the kernel's own Scarlett driver holds the
// control interface: the backend uses its ALSA controls there (alsa_linux.cpp).

#include "tormix/scarlett2/client.hpp"

namespace tormix::scarlett2 {

std::expected<UsbDevice, std::string> openUsb() {
  return std::unexpected("direct USB control of the Scarlett is only available on macOS and Windows; on Linux Tormix works through its "
                         "ALSA driver: tormix-cli list --backend scarlett2");
}

}  // namespace tormix::scarlett2
