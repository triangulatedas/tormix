// macOS and Windows: Universal Control's service (ucdaemon) owns the Quantum's USB connection,
// and Tormix talks to it over UCNET instead (quantum_backend.cpp).

#include "tormix/quantum/usb.hpp"

namespace tormix::quantum::usb {

std::expected<Device, std::string> openUsb() {
  return std::unexpected("direct USB control of the Quantum is for Linux; here Universal Control's service has it");
}

}  // namespace tormix::quantum::usb
