#pragma once
// What the App's source files (app*.cpp) share: how a mixer strip is named and coloured, a
// toggle parameter's state, a device's page and its settings rows.

#include <cctype>
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "tormix/mixer/device_settings.hpp"
#include "tormix/mixer/session.hpp"
#include "tormix/mixer/soft_model.hpp"
#include "tormix/surface/layout.hpp"
#include "ui_common.hpp"

namespace tormix::desktop {

// A strip's colour by channel kind, when the device sets none.
// A value as the screen shows it: formatValue's "-inf dB" with the infinity sign ("-∞ dB").
// The controllers' displays keep formatValue's text, as they have only ASCII.
inline std::string shownValue(const Param& p) {
  auto text = formatValue(p);
  if (text.starts_with("-inf")) text.replace(1, 3, "\xE2\x88\x9E");  // U+221E
  return text;
}

inline ImU32 kindColor(ChannelKind kind) {
  switch (kind) {
    case ChannelKind::Analog: return theme::kKindAnalog;
    case ChannelKind::Digital: return theme::kKindDigital;
    case ChannelKind::Playback: return theme::kKindPlayback;
    case ChannelKind::Other: break;
  }
  return theme::kKindOther;
}

// "Guitar L" + "Guitar R" -> "Guitar"; otherwise "A / B".
inline std::string pairLabel(const std::string& a, const std::string& b) {
  if (a.size() == b.size() && a.size() > 2 && a.ends_with(" L") && b.ends_with(" R") &&
      a.substr(0, a.size() - 2) == b.substr(0, b.size() - 2))
    return a.substr(0, a.size() - 2);
  return a == b ? a : std::format("{} / {}", a, b);
}

// "ADAT 3" + "ADAT 4" -> "ADAT 3/4"; "In 1" + "In 2" -> "In 1/2".
inline std::string pairHardwareLabel(const std::string& a, const std::string& b) {
  const auto space = b.find_last_of(' ');
  const auto prefixLen = a.find_last_of(' ');
  if (space != std::string::npos && prefixLen != std::string::npos && a.compare(0, prefixLen, b, 0, space) == 0)
    return a + "/" + b.substr(space + 1);
  return a + " + " + b;
}

// The channel sharing `ch`'s strip: its software-linked partner, else its stereo partner when
// pairs are merged and that one is shown; nullptr: a strip of its own.
inline const Channel* stripPartner(const DeviceModel& m, const surface::DeviceLayout& layout, const Channel& ch) {
  if (auto soft = layout.softPartner(m, ch.number)) return m.input(*soft);
  if (layout.mergeStereo && ch.stereoPartner && layout.isVisible(*ch.stereoPartner)) return m.input(*ch.stereoPartner);
  return nullptr;
}
// A strip's name and its source (the hardware inputs), both channels' for a pair.
inline std::string stripName(const surface::DeviceLayout& layout, const Channel& ch, const Channel* partner) {
  return partner ? pairLabel(layout.labelFor(ch), layout.labelFor(*partner)) : layout.labelFor(ch);
}
inline std::string stripSource(const Channel& ch, const Channel* partner) {
  return partner ? pairHardwareLabel(ch.hardwareLabel, partner->hardwareLabel) : ch.hardwareLabel;
}

inline constexpr ImU32 kControllerOn = theme::kStateOn;  // a controller connected / switched on

// The level bars beside a strip's link mark and in the routing view: a rounded well, a thin peak
// line, no clip colour.
inline constexpr ui::MeterStyle kRouteMeter{.rounding = 1.5f, .peakThickness = 1.5f, .clipColor = false};
inline void hMeter(ImDrawList* dl, ImVec2 a, ImVec2 b, const ui::MeterView& v) { ui::meterBar(dl, a, b, v, false, kRouteMeter); }

// A toggle parameter is on.
inline bool on(const MixerSession& s, const std::string& id) { return s.getFloat(id).value_or(0.0f) >= 0.5f; }

// What a device's view shows: routing (the matrix) or mixer (strips), never Default. Without
// a mixer always routing; with both, the layout's choice, else routing for an interface
// without preamps (an expander like the Scarlett 2nd gen) and mixer for the rest.
inline surface::DevicePage pageOf(const DeviceModel& m, const surface::DeviceLayout& l) {
  using P = surface::DevicePage;
  if (m.mixes.empty()) return P::Routing;
  if (!m.caps.routing) return P::Mixer;
  if (l.page != P::Default) return l.page;
  return m.caps.preamps ? P::Mixer : P::Routing;
}

// The Quantum's "Enable mixer" switch (Universal Control's): off is its mixer mode's "Mixer
// Bypass" choice, on any other. Bypassed, the device takes no change to faders, mutes or sends
// from any app, while still reporting them. {bypass choice, the choice to switch on with}, or
// nullopt for a mode without a bypass.
struct MixerSwitch {
  std::size_t bypass = 0;
  std::size_t on = 0;
};
inline std::optional<MixerSwitch> mixerSwitch(const Param& p, std::optional<std::size_t> lastOn) {
  const auto& labels = p.info.enumLabels;
  std::optional<std::size_t> bypass, firstOn;
  for (std::size_t i = 0; i < labels.size(); ++i) {
    std::string l = labels[i];
    for (auto& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!bypass && l.find("bypass") != std::string::npos) bypass = i;
    else if (!firstOn) firstOn = i;
  }
  if (!bypass || !firstOn) return std::nullopt;
  const bool lastOk = lastOn && *lastOn < labels.size() && *lastOn != *bypass;
  return MixerSwitch{*bypass, lastOk ? *lastOn : *firstOn};
}

// The device's mixer is switched off (bypassed): its faders, mutes and sends are shown but can't
// be changed.
inline bool mixerBypassed(const MixerSession& s) {
  const auto* p = s.param("device.mixerMode");
  if (!p || p->info.kind != ParamKind::Enum) return false;
  const auto sw = mixerSwitch(*p, std::nullopt);
  const auto current = sw ? enumIndex(*p) : std::nullopt;
  return current && *current == sw->bypass;
}
inline constexpr const char* kMixerOffWhy = "Mixer off: turn on Enable mixer in the device settings";

// Settings shown in the device settings window: known ones first, then any parameter the
// backend files under "Device" with a label. {param id, label}
inline std::vector<std::pair<std::string, std::string>> settingRows(const DeviceModel& m) {
  static constexpr std::pair<const char*, const char*> kKnown[] = {
      {"device.mixerMode", "Mixer mode"},
      {"device.spdifSource", "S/PDIF output plays"},
      {"device.mainOutVolumeLink", "Main Out knob controls"},
      {"device.adatEnable", "ADAT"},
      {"device.dimLevel", "Dim level"},
      {"device.muteButtonMode", "Mute button mode"},
      {"device.speakerSelectMode", "Speaker select mode"},
      {"device.ledBrightness", "LED brightness"},
  };
  std::vector<std::pair<std::string, std::string>> rows;
  for (const auto& [id, label] : kKnown)
    if (m.find(id)) rows.emplace_back(id, label);
  for (const auto& [id, p] : m.params)
    if (p.info.group == "Device" && !p.info.label.empty()) rows.emplace_back(id, p.info.label);
  return rows;
}

// A parameter as a person reads it, from the device's own labels: "LED brightness",
// "Mic / Line 1 gain", "Main: USB 1 level", "Out 3/4 master". The id when nothing names it.
// "route.adat.10" -> 10, for ordering numbered params; 0 when there is no number.
inline int trailingNumber(std::string_view id) {
  const auto dot = id.find_last_of('.');
  int n = 0;
  if (dot != std::string_view::npos) std::from_chars(id.data() + dot + 1, id.data() + id.size(), n);
  return n;
}

// An import's changes written to the device (Settings > Devices, Import rig): how many went, and
// the first that didn't ("" when all did). Straight to the session, the mix too while the mixer
// is off: the device has it when it's turned on.
struct ImportWritten {
  std::size_t done = 0;
  std::string failed;
};
inline ImportWritten writeImport(MixerSession& session, const ImportPlan& plan) {
  ImportWritten out;
  for (const auto& c : plan.changes) {
    if (auto r = session.set(c.id, c.value); r) ++out.done;
    else if (out.failed.empty()) out.failed = std::format("{}: {}", c.id, r.error().message);
  }
  return out;
}

// Up to `limit` lines, one per item as `line` gives it, then "... and N more": for a tooltip.
template <class T, class Line>
std::string briefList(const std::vector<T>& items, std::size_t limit, Line line) {
  std::string out;
  for (std::size_t i = 0; i < items.size() && i < limit; ++i) out += (i ? "\n" : "") + line(items[i]);
  if (items.size() > limit) out += std::format("\n... and {} more", items.size() - limit);
  return out;
}

inline std::string settingName(const DeviceModel& m, std::string_view id) {
  for (const auto& [rowId, label] : settingRows(m))
    if (rowId == id) return label;
  if (const auto* p = m.find(id); p && !p->info.label.empty()) return p->info.label;
  static constexpr std::pair<std::string_view, std::string_view> kWhat[] = {
      {"phantom", "48V"}, {"hpf", "low cut"}, {"link", "stereo link"}, {"autogain", "auto gain"}};
  auto what = [](std::string_view w) {
    for (const auto& [k, v] : kWhat)
      if (k == w) return std::string(v);
    return std::string(w);
  };
  auto channel = [&](int n, bool hardware) -> std::string {
    const auto* ch = m.input(n);
    if (!ch) return std::format("input {}", n);
    return !hardware && !ch->userLabel.empty() ? ch->userLabel : ch->hardwareLabel;
  };
  auto mixLabel = [&](std::string_view mixId) {
    for (const auto& mix : m.mixes)
      if (mix.id == mixId) return mix.label.empty() ? mix.hardwareLabel : mix.label;
    return std::string(mixId);
  };
  if (const auto in = splitInputParam(id)) {
    if (in->prefix.empty()) return std::format("{} {}", channel(in->channel, in->rest == "name"), what(in->rest));
    if (in->prefix.starts_with("mix.")) {
      const auto mixId = std::string_view(in->prefix).substr(4, in->prefix.size() - 5);  // "mix.main." -> "main"
      return std::format("{}: {} {}", mixLabel(mixId), channel(in->channel, false), what(in->rest));
    }
  }
  if (id.starts_with("mix.")) {
    const auto rest = id.substr(4);
    const auto dot = rest.find('.');
    if (dot != std::string_view::npos) {
      const auto setting = rest.substr(dot + 1);
      return std::format("{} {}", mixLabel(rest.substr(0, dot)), setting == "level" ? "master" : what(setting));
    }
  }
  return std::string(id);
}

}  // namespace tormix::desktop
