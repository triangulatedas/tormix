// Other systems: on Linux the kernel's own Scarlett driver holds the control interface
// (use its ALSA controls). Not supported here yet.

#include "tormix/scarlett2/client.hpp"

namespace tormix::scarlett2 {

std::expected<UsbDevice, std::string> openUsb() {
  return std::unexpected("direct Scarlett control is only available on macOS and Windows for now");
}

}  // namespace tormix::scarlett2
