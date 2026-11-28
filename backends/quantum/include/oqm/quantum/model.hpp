#pragma once
// Translation between the Quantum's native parameter paths and the canonical
// device-independent IDs, plus building a DeviceModel from "Synchronize".
//
//   line/chN/volume       <-> mix.main.input.N.level
//   line/chN/{mute,solo,pan} <-> mix.main.input.N.{mute,solo,pan}
//   line/chN/auxM         <-> mix.auxM.input.N.level
//   line/chN/preampgain   <-> input.N.gain       (also trim, 48v->phantom, pad, hpf, link, ...)
//   aux/chM/volume        <-> mix.auxM.level     (mute, mono, username->name)
//   main/ch1/volume       <-> mix.main.level
//   global/<key>          <-> device.<key>
//   anything else         <-> <scope>.x.<key>    (device-specific, kept 1:1)

#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "oqm/mixer/types.hpp"

namespace oqm::quantum {

[[nodiscard]] std::optional<std::string> canonicalFromNative(std::string_view nativePath);
[[nodiscard]] std::optional<std::string> nativeFromCanonical(std::string_view canonicalId);

// `synchronize` is the parsed JSON of the ZM "Synchronize" message.
[[nodiscard]] std::expected<DeviceModel, Error> buildModel(const nlohmann::json& synchronize, DeviceInfo info);

}  // namespace oqm::quantum
