#pragma once
// A device's settings in a file, to carry them to another computer or onto another device:
// every value the device takes (not read-only, not transient), by parameter id. Works from
// the model, so any backend's device has it. An import compares the file with the connected
// device and lists what would change, in the order to write it; the caller writes it.

#include <expected>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "tormix/mixer/types.hpp"

namespace tormix {

// As the file holds a value: a toggle as true/false, a choice by its name, a level as its
// normalized 0..1, text and colours as text.
using StoredValue = std::variant<bool, double, std::string>;

struct DeviceSettings {
  DeviceInfo device;    // the device they came from
  std::string exported;  // when, UTC ("2026-12-19T14:02:23Z"); "" if the file doesn't say
  std::map<std::string, StoredValue, std::less<>> values;
};

[[nodiscard]] DeviceSettings captureSettings(const DeviceModel& m);
[[nodiscard]] std::string settingsJson(const DeviceSettings& s);
[[nodiscard]] std::expected<DeviceSettings, std::string> parseSettings(std::string_view json);

struct SettingChange {
  std::string id;
  ParamValue value;  // to set
  std::string from;  // as shown: "-6.0 dB"
  std::string to;
};
struct SettingSkipped {
  std::string id;
  std::string why;
};
struct ImportPlan {
  std::vector<SettingChange> changes;  // in the order to write: device settings, links, the rest
  std::vector<SettingSkipped> skipped;
  std::size_t same = 0;  // values the device already has
};

// What writing `s` to the device of `m` changes. With a filter, only ids that contain it.
[[nodiscard]] ImportPlan planImport(const DeviceModel& m, const DeviceSettings& s, std::string_view filter = {});

}  // namespace tormix
