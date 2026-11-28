#include "oqm/mixer/types.hpp"

#include <format>

namespace oqm {

const Param* DeviceModel::find(std::string_view id) const {
  auto it = params.find(id);
  return it == params.end() ? nullptr : &it->second;
}

Param* DeviceModel::find(std::string_view id) {
  auto it = params.find(id);
  return it == params.end() ? nullptr : &it->second;
}

std::string toString(const ParamValue& v) {
  if (const auto* f = std::get_if<float>(&v)) return std::format("{:.4f}", *f);
  return std::get<std::string>(v);
}

std::string formatValue(const Param& p) {
  const auto* f = std::get_if<float>(&p.value);
  if (!f) return std::get<std::string>(p.value);
  switch (p.info.kind) {
    case ParamKind::Toggle:
      return *f >= 0.5f ? "on" : "off";
    case ParamKind::Enum:
      if (!p.info.enumLabels.empty()) {
        const auto n = p.info.enumLabels.size();
        auto idx = static_cast<std::size_t>(*f * static_cast<float>(n - 1) + 0.5f);
        if (idx < n) return p.info.enumLabels[idx];
      }
      break;
    case ParamKind::Continuous:
      if (p.info.curve == Curve::Linear && p.info.max > p.info.min && !p.info.units.empty()) {
        const double eng = p.info.min + static_cast<double>(*f) * (p.info.max - p.info.min);
        const bool db = p.info.units.starts_with("gain");
        return std::format("{:.1f}{}", eng, db ? " dB" : "");
      }
      break;
    case ParamKind::Text:
      break;
  }
  return std::format("{:.3f}", *f);
}

}  // namespace oqm
