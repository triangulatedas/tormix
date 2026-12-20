#include "tormix/mixer/types.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

#include "tormix/mixer/taper.hpp"

namespace tormix {

const Param* DeviceModel::find(std::string_view id) const {
  auto it = params.find(id);
  return it == params.end() ? nullptr : &it->second;
}

Param* DeviceModel::find(std::string_view id) {
  auto it = params.find(id);
  return it == params.end() ? nullptr : &it->second;
}

const Channel* DeviceModel::input(int number) const {
  for (const auto& ch : inputs)
    if (ch.number == number) return &ch;
  return nullptr;
}

void DeviceModel::refreshStereoPairs() {
  auto linked = [&](int n) {
    const auto* p = find(std::format("input.{}.link", n));
    const auto* f = p ? std::get_if<float>(&p->value) : nullptr;
    return f && *f >= 0.5f;
  };
  for (auto& ch : inputs) {
    const int other = pairNeighbour(ch.number);
    const int first = std::min(ch.number, other);  // the odd channel's link state is authoritative
    if (linked(first) && input(other)) ch.stereoPartner = other;
    else ch.stereoPartner.reset();
  }
}

namespace {
std::string collapseSpaces(std::string_view s) {  // device names pad with double spaces ("ADAT  13")
  std::string out;
  for (char c : s) {
    if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
    out.push_back(c);
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}
}  // namespace

void DeviceModel::refreshLabel(std::string_view paramId) {
  if (!paramId.ends_with(".name")) return;
  const auto* p = find(paramId);
  const auto* text = p ? std::get_if<std::string>(&p->value) : nullptr;
  if (!text) return;
  const auto name = collapseSpaces(*text);
  for (auto& ch : inputs) {
    if (paramId == ch.id + ".name") {
      ch.userLabel = name == ch.hardwareLabel ? std::string{} : name;
      return;
    }
  }
  for (auto& mix : mixes) {
    if (paramId == "mix." + mix.id + ".name") {
      mix.label = name.empty() ? mix.hardwareLabel : name;
      return;
    }
  }
}

std::string blockedChoicesText(const std::vector<std::string>& reasons) {
  if (std::ranges::all_of(reasons, &std::string::empty)) return {};
  std::string out;
  for (std::size_t i = 0; i < reasons.size(); ++i) out += (i ? "\n" : "") + reasons[i];
  return out;
}

void DeviceModel::refreshBlockedChoices(std::string_view paramId) {
  if (!paramId.ends_with(kBlockedChoicesSuffix)) return;
  const auto* p = find(paramId);
  const auto* text = p ? std::get_if<std::string>(&p->value) : nullptr;
  auto* target = find(paramId.substr(0, paramId.size() - kBlockedChoicesSuffix.size()));
  if (!text || !target || target->info.kind != ParamKind::Enum) return;
  std::vector<std::string> reasons;
  if (!text->empty())
    for (std::size_t start = 0;;) {
      const auto end = text->find('\n', start);
      reasons.push_back(text->substr(start, end == std::string::npos ? std::string::npos : end - start));
      if (end == std::string::npos) break;
      start = end + 1;
    }
  reasons.resize(reasons.empty() ? 0 : target->info.enumLabels.size());
  target->info.enumBlocked = std::move(reasons);
}

float enumValue(std::size_t index, std::size_t count) {
  if (count <= 1) return 0.0f;
  return static_cast<float>(std::min(index, count - 1)) / static_cast<float>(count - 1);
}

std::optional<std::size_t> enumIndex(float value, std::size_t count) {
  if (count == 0) return std::nullopt;
  const auto idx = static_cast<std::size_t>(std::clamp(value, 0.0f, 1.0f) * static_cast<float>(count - 1) + 0.5f);
  return std::min(idx, count - 1);
}

std::optional<std::size_t> enumIndex(const Param& p) {
  const auto* f = std::get_if<float>(&p.value);
  if (!f || p.info.kind != ParamKind::Enum) return std::nullopt;
  return enumIndex(*f, p.info.enumLabels.size());
}

std::string toString(const ParamValue& v) {
  if (const auto* f = std::get_if<float>(&v)) return std::format("{:.4f}", *f);
  return std::get<std::string>(v);
}

bool valueFits(const ParamInfo& info, const ParamValue& value) {
  const bool text = info.kind == ParamKind::Text || info.kind == ParamKind::Color;
  return text == std::holds_alternative<std::string>(value);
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
        auto idx = static_cast<std::size_t>(std::clamp(*f, 0.0f, 1.0f) * static_cast<float>(n - 1) + 0.5f);
        if (idx < n) return p.info.enumLabels[idx];
      }
      break;
    case ParamKind::Continuous:
      if (p.info.curve == Curve::Linear && p.info.max > p.info.min && !p.info.units.empty()) {
        const double eng = p.info.min + static_cast<double>(*f) * (p.info.max - p.info.min);
        const bool db = p.info.units.starts_with("gain");
        if (p.info.units == "%") return std::format("{:.0f}%", eng);
        if (p.info.units == "Hz") return std::format("{:.0f} Hz", eng);
        return std::format("{:.1f}{}", eng, db ? " dB" : "");
      }
      if (p.info.curve == Curve::Fader || p.info.curve == Curve::Volume) {
        double db = p.info.curve == Curve::Fader ? faderToDb(*f) : volumeToDb(*f);
        if (std::abs(db) < 0.05) db = 0.0;  // no "-0.0 dB"
        return db <= kFaderFloorDb ? std::string("-inf dB") : std::format("{:.1f} dB", db);
      }
      break;
    case ParamKind::Text:
    case ParamKind::Color:
      break;
  }
  return std::format("{:.3f}", *f);
}

std::string colorText(std::uint32_t argb) {
  if ((argb >> 24) == 0) return {};
  return std::format("#{:06X}", argb & 0xFFFFFFu);
}

std::optional<std::uint32_t> parseColor(std::string_view text) {
  if (text.size() != 7 || text[0] != '#') return std::nullopt;
  std::uint32_t v = 0;
  auto [ptr, ec] = std::from_chars(text.data() + 1, text.data() + text.size(), v, 16);
  if (ec != std::errc{} || ptr != text.data() + text.size()) return std::nullopt;
  return v;
}

std::optional<std::uint32_t> colorOf(const Param* p) {
  if (!p) return std::nullopt;
  const auto* s = std::get_if<std::string>(&p->value);
  return s ? parseColor(*s) : std::nullopt;
}

}  // namespace tormix
