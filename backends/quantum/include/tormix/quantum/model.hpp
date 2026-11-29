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

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "tormix/mixer/types.hpp"

namespace tormix::quantum {

[[nodiscard]] std::optional<std::string> canonicalFromNative(std::string_view nativePath);

// A color as the device stores it (u32 0xAABBGGRR; R in the low byte, the same
// in Synchronize and PC) -> "#RRGGBB", or "" when alpha is 0 (no color).
[[nodiscard]] std::string colorFromDevice(std::uint32_t abgr);
// "#RRGGBB" -> device u32 (alpha 0xFF); "" -> 0 (no color). nullopt for anything else.
[[nodiscard]] std::optional<std::uint32_t> colorToDevice(std::string_view text);

// Canonical id of meter slot `index` in an MS datagram (see PROTOCOL.md "Meters"):
// inputs, then each aux mix L/R ("mix.auxK.l"/".r"), then the main mix L/R.
[[nodiscard]] std::string meterId(std::size_t index, std::size_t inputCount, std::size_t auxCount);
[[nodiscard]] std::optional<std::string> nativeFromCanonical(std::string_view canonicalId);

// `synchronize` is the parsed JSON of the ZM "Synchronize" message.
[[nodiscard]] std::expected<DeviceModel, Error> buildModel(const nlohmann::json& synchronize, DeviceInfo info);

}  // namespace tormix::quantum
