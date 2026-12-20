#include <algorithm>

#include "tormix/quantum/usb.hpp"

namespace tormix::quantum::usb {

AudioState readClock(mixer::AlsaControls& controls) {
  AudioState st;
  const auto names = controls.names();
  for (const auto& name : names) {
    if (!name.ends_with("Clock Source")) continue;
    auto clocks = controls.items(name);
    if (clocks.empty()) continue;  // not a choice
    st.clocks = std::move(clocks);
    if (const auto value = controls.read(name); value && !value->empty()) st.clock = static_cast<int>(value->front());
    break;
  }
  for (const auto& clock : st.clocks) {
    const auto validity = clock + " Validity";
    std::optional<bool> valid;
    if (std::ranges::contains(names, validity))
      if (const auto value = controls.read(validity); value && !value->empty()) valid = value->front() != 0;
    st.clockValid.push_back(valid);
  }
  return st;
}

}  // namespace tormix::quantum::usb
