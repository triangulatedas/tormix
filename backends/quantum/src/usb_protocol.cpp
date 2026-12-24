#include "tormix/quantum/usb_protocol.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <format>

#include "tormix/platform/bytes.hpp"

namespace tormix::quantum::usb {

namespace {

using bytes::appendLe16;
using bytes::appendLe32;
using bytes::readLe16;
using bytes::readLe32;

constexpr std::uint8_t kFromHost = 0x01;
constexpr std::uint8_t kFromDevice = 0x81;
constexpr std::size_t kHeader = 8;     // len, 01, direction, seq
constexpr std::size_t kFullHeader = 28;  // + op, target, section, kind, size

float readFloat(std::span<const std::uint8_t> b, std::size_t at) { return std::bit_cast<float>(readLe32(b, at)); }
void appendFloat(std::vector<std::uint8_t>& out, float v) { appendLe32(out, std::bit_cast<std::uint32_t>(v)); }

Message makeSet(std::uint32_t seq, std::uint32_t target, std::uint32_t section, std::uint32_t kind) {
  Message m;
  m.seq = seq;
  m.op = kSet;
  m.target = target;
  m.section = section;
  m.kind = kind;
  return m;
}

}  // namespace

std::string fourccText(std::uint32_t code) {
  std::string s;
  for (int shift = 24; shift >= 0; shift -= 8) {
    const auto c = static_cast<char>((code >> shift) & 0xFF);
    s += (c >= 0x20 && c < 0x7f) ? c : '.';
  }
  return s;
}

std::vector<std::uint8_t> encode(const Message& m) {
  std::vector<std::uint8_t> out;
  const bool ack = isAck(m);
  const std::size_t total = ack ? kHeader : kFullHeader + m.body.size();
  out.reserve(total);
  appendLe16(out, static_cast<std::uint16_t>(total));
  out.push_back(0x01);
  out.push_back(m.fromDevice ? kFromDevice : kFromHost);
  appendLe32(out, m.seq);
  if (ack) return out;
  appendLe32(out, m.op);
  appendLe32(out, m.target);
  appendLe32(out, m.section);
  appendLe32(out, m.kind);
  appendLe32(out, static_cast<std::uint32_t>(8 + m.body.size()));  // counts kind and size too
  out.insert(out.end(), m.body.begin(), m.body.end());
  return out;
}

std::expected<Message, std::string> decode(std::span<const std::uint8_t> b) {
  if (b.size() < kHeader) return std::unexpected(std::format("message too short ({} bytes)", b.size()));
  const std::size_t len = readLe16(b, 0);
  if (len < kHeader || len > b.size()) return std::unexpected(std::format("bad length {} in {} bytes", len, b.size()));
  if (b[2] != 0x01 || (b[3] != kFromHost && b[3] != kFromDevice))
    return std::unexpected(std::format("unknown header bytes {:02x} {:02x}", b[2], b[3]));
  Message m;
  m.fromDevice = b[3] == kFromDevice;
  m.seq = readLe32(b, 4);
  if (len == kHeader) return m;  // an ack
  if (len < kFullHeader) return std::unexpected(std::format("message of {} bytes: neither an ack nor complete", len));
  m.op = readLe32(b, 8);
  m.target = readLe32(b, 12);
  m.section = readLe32(b, 16);
  m.kind = readLe32(b, 20);
  const std::size_t size = readLe32(b, 24);
  if (size < 8 || 20 + size > len)
    return std::unexpected(std::format("{} {}: size {} doesn't fit {} bytes", fourccText(m.op), fourccText(m.kind), size, len));
  m.body.assign(b.begin() + kFullHeader, b.begin() + static_cast<std::ptrdiff_t>(20 + size));
  return m;
}

Message makeStatusRequest(std::uint32_t seq, std::size_t statusSize) {
  Message m;
  m.seq = seq;
  m.op = kGet;
  m.target = kAppl;
  m.section = kSectionGlobal;
  m.kind = kStatus;
  m.body.assign(statusSize, 0);
  return m;
}

Message makeSetInt(std::uint32_t seq, std::uint32_t section, std::uint32_t ch, std::uint32_t id, std::int32_t v) {
  Message m = makeSet(seq, kAppl, section, kInt);
  appendLe32(m.body, ch);
  appendLe32(m.body, id);
  appendLe32(m.body, static_cast<std::uint32_t>(v));
  return m;
}

Message makeSetFloat(std::uint32_t seq, std::uint32_t section, std::uint32_t ch, std::uint32_t id, float v) {
  Message m = makeSet(seq, kAppl, section, kFloat);
  appendLe32(m.body, ch);
  appendLe32(m.body, id);
  appendFloat(m.body, v);
  return m;
}

Message makeSetName(std::uint32_t seq, std::uint32_t section, std::uint32_t ch, std::uint32_t id, std::string_view name) {
  Message m = makeSet(seq, kAppl, section, kName);
  appendLe32(m.body, ch);
  appendLe32(m.body, id);
  auto text = name.substr(0, 31);
  if (text.size() < name.size())  // not inside a UTF-8 character
    while (!text.empty() && (static_cast<unsigned char>(name[text.size()]) & 0xC0) == 0x80) text.remove_suffix(1);
  m.body.insert(m.body.end(), text.begin(), text.end());
  m.body.resize(m.body.size() + (32 - text.size()), 0);
  return m;
}

// body: u32 0 | kGainsPerMessage slots of {source, 0, mix, side, f32 dB} | u32 count. Always the
// full size; the count says how many slots count.
std::vector<Message> makeSetGains(std::uint32_t firstSeq, std::span<const Gain> gains) {
  std::vector<Message> out;
  for (std::size_t at = 0; at < gains.size(); at += kGainsPerMessage) {
    const auto n = std::min(kGainsPerMessage, gains.size() - at);
    Message m = makeSet(firstSeq + static_cast<std::uint32_t>(out.size()), 0, kSectionGlobal, kGains);
    appendLe32(m.body, 0);
    for (std::size_t k = 0; k < kGainsPerMessage; ++k) {
      if (k < n) {
        const Gain& g = gains[at + k];
        m.body.insert(m.body.end(), {g.source, 0, g.mix, g.side});
        appendFloat(m.body, g.db);
      } else {
        m.body.resize(m.body.size() + 8, 0);
      }
    }
    appendLe32(m.body, static_cast<std::uint32_t>(n));
    out.push_back(std::move(m));
  }
  return out;
}

std::expected<std::vector<Gain>, std::string> parseGains(const Message& m) {
  if (m.kind != kGains) return std::unexpected("not a gains message");
  const auto& b = m.body;
  if (b.size() < 8) return std::unexpected("gains message too short");
  const std::size_t n = readLe32(b, b.size() - 4);
  if (4 + n * 8 + 4 > b.size()) return std::unexpected(std::format("{} gains don't fit {} bytes", n, b.size()));
  std::vector<Gain> out;
  out.reserve(n);
  for (std::size_t k = 0; k < n; ++k) {
    const std::size_t o = 4 + 8 * k;
    out.push_back({b[o], b[o + 2], b[o + 3], readFloat(b, o + 4)});
  }
  return out;
}

std::expected<Setting, std::string> parseSetting(const Message& m) {
  if (m.op != kSet || m.target != kAppl) return std::unexpected("not a setting");
  const auto& b = m.body;
  Setting s;
  s.section = m.section;
  s.kind = m.kind;
  if (b.size() < 12) return std::unexpected("setting too short");
  s.ch = readLe32(b, 0);
  s.id = readLe32(b, 4);
  if (m.kind == kInt) {
    s.i = static_cast<std::int32_t>(readLe32(b, 8));
  } else if (m.kind == kFloat) {
    s.f = readFloat(b, 8);
  } else if (m.kind == kName) {
    const auto text = std::span(b).subspan(8);
    s.name.assign(text.begin(), std::find(text.begin(), text.end(), std::uint8_t{0}));
  } else {
    return std::unexpected(std::format("unknown setting kind {}", fourccText(m.kind)));
  }
  return s;
}

// ---- status ----

namespace {
// `count` inputs in a row: channels from `first`, gain matrix sources from `mixSource`.
void addInputs(std::vector<StatusLayout::Input>& in, bool capture, int first, int count, StatusLayout::Source kind,
               std::string_view name, int mixSource, bool pair) {
  for (int i = 0; i < count; ++i)
    in.push_back({{capture, static_cast<std::uint8_t>(first + i)}, kind, std::format("{}  {}", name, i + 1),
                  static_cast<std::uint8_t>(mixSource + i), pair});
}
std::vector<StatusLayout::Input> hd8Inputs() {
  using S = StatusLayout::Source;
  std::vector<StatusLayout::Input> in;
  // The names as Universal Control writes them at connect (capture 01). The gain matrix numbers
  // its sources In, S/PDIF, USB, ADAT (captures 05, 07, 12); S/PDIF and USB are always pairs.
  addInputs(in, true, 0, 8, S::Analog, "In", 0, false);
  addInputs(in, true, 12, 2, S::Digital, "S/PDIF", 8, true);
  addInputs(in, true, 14, 16, S::Digital, "ADAT", 20, false);
  addInputs(in, false, 0, 10, S::Computer, "USB", 10, true);
  return in;
}
// Universal Control's mix when the mixer is turned on (capture 04): USB 1/2 into Main, 3/4 into
// Out 3/4, .. 9/10 into Out 9/10.
std::vector<StatusLayout::DefaultSend> hd8DefaultSends() {
  std::vector<StatusLayout::DefaultSend> out;
  for (std::uint8_t k = 0; k < 5; ++k) {
    out.push_back({.input = 26u + 2u * k, .mix = k});
    out.push_back({.input = 27u + 2u * k, .mix = k});
  }
  return out;
}
std::vector<StatusLayout::MeterPair> hd8OutputMeters() {
  std::vector<StatusLayout::MeterPair> out;
  for (std::uint8_t k = 0; k < 15; ++k) out.push_back({.spdif = false, .mix = k});
  out.push_back({.spdif = true, .mix = 0});
  return out;
}
std::vector<StatusLayout::Input> hd2Inputs() {
  using S = StatusLayout::Source;
  std::vector<StatusLayout::Input> in;
  addInputs(in, true, 0, 2, S::Analog, "In", 0, false);
  addInputs(in, true, 6, 2, S::Digital, "S/PDIF", 8, true);
  addInputs(in, true, 8, 16, S::Digital, "ADAT", 20, false);
  addInputs(in, false, 0, 4, S::Computer, "USB", 10, true);
  return in;
}
// The HD 2's ADAT In and Out (capture and playback 8..23) from the `from`th on, off above a rate.
StatusLayout::RateLimit adatOff(unsigned aboveHz, std::uint8_t from) {
  StatusLayout::RateLimit r{.aboveHz = aboveHz};
  for (std::uint8_t i = from; i < 16; ++i) {
    r.off.push_back({true, static_cast<std::uint8_t>(8 + i)});
    r.off.push_back({false, static_cast<std::uint8_t>(8 + i)});
  }
  return r;
}
StatusLayout::RateLimit hd8AdatAbove96k() {
  StatusLayout::RateLimit r{.aboveHz = 96000};
  for (std::uint8_t i = 22; i < 30; ++i) {
    r.off.push_back({true, i});
    r.off.push_back({false, i});
  }
  return r;
}
}  // namespace

const StatusLayout* findLayout(std::uint16_t productId) {
  // Quantum HD 8, firmware 3.03 (captured 2026-12-19).
  static const StatusLayout hd8{
      .productId = 0x0210,
      .size = 724,
      .inputMeterCount = 36,
      .outputMeterOffset = 144,
      .outputMeterCount = 32,
      .globals = {{0, 280, false}, {2, 284, true}, {3, 288, true}, {1, 292, false}, {7, 296, true}, {9, 300, true},
                  {4, 304, false}, {5, 308, false}, {6, 312, false}, {15, 316, false}, {8, 336, false},
                  {10, 340, false}, {11, 344, false}},
      .firmwareOffset = 320,
      .firmwareLength = 16,
      .inputOffset = 348,
      .inputStride = 19,
      .inputCount = 8,
      // Main, Output 3/4 .. 9/10 (playback 0..9), ADAT Out 1/2 .. 15/16 (playback 14..29),
      // Loopback 1, 2 (capture 8..11).
      .mixes = {{false, 0}, {false, 2}, {false, 4}, {false, 6}, {false, 8}, {false, 14}, {false, 16}, {false, 18},
                {false, 20}, {false, 22}, {false, 24}, {false, 26}, {false, 28}, {true, 8}, {true, 10}},
      .mixNumbers = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14},
      // Universal Control's menu (None, All, 1-2 .. 1-8, All + ADAT), picked from the top, sent
      // 0, 5, 1, 2, 3, 4, 6 (capture 09).
      .mainEncoder = {{0, "None"}, {1, "1-2"}, {2, "1-4"}, {3, "1-6"}, {4, "1-8"}, {5, "All"}, {6, "All + ADAT"}},
      // In 1-8 (capture 0..7), S/PDIF 1-2 (capture 12, 13), ADAT 1-16 (capture 14..29), the
      // computer's 1-10 (playback 0..9).
      .inputs = hd8Inputs(),
      .defaultSends = hd8DefaultSends(),
      // Output meters: the 15 mixes in order (Main .. Loopback 2), then the S/PDIF output. Found in
      // captures 05, 09 and 12: a send to mix k moved meters 2k, 2k+1; 30, 31 follow the S/PDIF
      // source and read 0 when it is "S/PDIF Out".
      .outputMeterPairs = hd8OutputMeters(),
      // Universal Control's "Sends": in Analog Out the ADAT Out mixes (5..12) are silent (capture 09).
      .mixerModes = {{.value = 1, .label = "Mixer Bypass", .bypass = true, .silentMixes = {}},
                     {.value = 3, .label = "Analog + ADAT", .bypass = false, .silentMixes = {}},
                     {.value = 5, .label = "Analog Out", .bypass = false, .silentMixes = {5, 6, 7, 8, 9, 10, 11, 12}}},
      // Above 96 kHz, ADAT In and Out 9-16 (capture and playback 22..29) are off.
      .rateLimits = {hd8AdatAbove96k()},
      // Speaker switching on (5 isn't 0): the main encoder (4) is greyed out and keeps its value.
      .settingRules = {{.setting = 4, .when = 5, .whenOff = 0, .why = "Off while speaker switching is on"}},
  };
  // Quantum HD 2, firmware 3.03 (captured 2026-12-22): the HD 8's status and numbers, without
  // the channels it doesn't have.
  static const StatusLayout hd2 = [] {
    StatusLayout l = hd8;
    l.productId = 0x020c;
    l.inputMeterCount = 24;
    // In 1-2, S/PDIF, ADAT, USB 1-4 at the HD 8's places (a tone on USB 1 showed on meter 26).
    l.inputMeterPlaces = {0, 1};
    for (std::uint8_t i = 8; i < 30; ++i) l.inputMeterPlaces.push_back(i);
    std::erase_if(l.globals, [](const auto& g) { return g.id == global::kPhones2 || g.id == global::kPhones2Source; });
    l.inputCount = 2;
    // Main, Output 3/4 (playback 0, 2), ADAT Out 1/2 .. 15/16 (playback 8..23), Loopback 1, 2
    // (capture 2..5); no mixes 2-4.
    l.mixes = {{false, 0},  {false, 2},  {false, 8},  {false, 10}, {false, 12}, {false, 14},
               {false, 16}, {false, 18}, {false, 20}, {false, 22}, {true, 2},   {true, 4}};
    l.mixNumbers = {0, 1, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
    // Universal Control's menu, picked from the top, sent 0, 5, 1, 6.
    l.mainEncoder = {{0, "None"}, {1, "1-2"}, {5, "All"}, {6, "All + ADAT"}};
    l.inputs = hd2Inputs();
    // USB 1/2 into Main, 3/4 into Output 3/4.
    l.defaultSends = {{.input = 20, .mix = 0}, {.input = 21, .mix = 0}, {.input = 22, .mix = 1}, {.input = 23, .mix = 1}};
    // The meters keep the HD 8's places; those of the mixes it doesn't have read 0.
    for (auto& p : l.outputMeterPairs)
      if (!p.spdif) {
        const auto at = mixIndex(l, p.mix);
        p.mix = at < 0 ? StatusLayout::kNoMix : static_cast<std::uint8_t>(at);
      }
    for (auto& mode : l.mixerModes)
      if (!mode.silentMixes.empty()) mode.silentMixes = {2, 3, 4, 5, 6, 7, 8, 9};  // ADAT Out
    // Fewer channels at higher rates (its altsettings: 24, 16, 8): the last ones, ADAT.
    l.rateLimits = {adatOff(48000, 8), adatOff(96000, 0)};
    return l;
  }();
  for (const auto* l : {&hd8, &hd2})
    if (l->productId == productId) return l;
  return nullptr;
}

std::int32_t mixIndex(const StatusLayout& l, std::int32_t number) {
  const auto at = std::ranges::find(l.mixNumbers, number);
  return at == l.mixNumbers.end() ? -1 : static_cast<std::int32_t>(at - l.mixNumbers.begin());
}

std::int32_t mainEncoderIndex(const StatusLayout& l, std::int32_t value) {
  const auto at = std::ranges::find(l.mainEncoder, value, &StatusLayout::Choice::value);
  return at == l.mainEncoder.end() ? -1 : static_cast<std::int32_t>(at - l.mainEncoder.begin());
}

std::vector<std::size_t> mixerModesFromMeters(const StatusLayout& l, const Status& s) {
  std::vector<bool> playing(l.mixes.size(), false);
  auto silentSomewhere = [&](std::uint8_t mix) {
    return std::ranges::any_of(l.mixerModes, [&](const auto& mode) { return std::ranges::contains(mode.silentMixes, mix); });
  };
  std::size_t fed = 0, zero = 0;  // sides of the mixes every mode but bypass feeds
  for (std::size_t p = 0; p < l.outputMeterPairs.size() && 2 * p + 1 < s.outputMeters.size(); ++p) {
    const auto& pair = l.outputMeterPairs[p];
    if (pair.spdif || pair.mix >= playing.size()) continue;
    const bool left = s.outputMeters[2 * p] > 0.0f, right = s.outputMeters[2 * p + 1] > 0.0f;
    if (left || right) playing[pair.mix] = true;
    if (silentSomewhere(pair.mix)) continue;
    fed += 2;
    zero += (left ? 0u : 1u) + (right ? 0u : 1u);
  }
  const bool any = std::ranges::contains(playing, true);
  // A mixer that is on puts at least its noise floor on every mix it feeds. In bypass a channel
  // without audio reads exactly 0, also while others play.
  const bool bypass = !any || 2 * zero >= fed;
  std::vector<std::size_t> out;
  for (std::size_t i = 0; i < l.mixerModes.size(); ++i) {
    const auto& mode = l.mixerModes[i];
    if (mode.bypass ? !bypass : !any) continue;
    if (std::ranges::all_of(mode.silentMixes, [&](std::uint8_t m) { return m >= playing.size() || !playing[m]; }))
      out.push_back(i);
  }
  std::ranges::stable_sort(out, std::greater{}, [&](std::size_t i) {
    return std::pair(l.mixerModes[i].bypass, l.mixerModes[i].silentMixes.size());
  });
  return out;
}

std::expected<Status, std::string> parseStatus(std::span<const std::uint8_t> b, const StatusLayout& l) {
  if (b.size() < l.size) return std::unexpected(std::format("status of {} bytes, expected {}", b.size(), l.size));
  Status s;
  for (std::size_t i = 0; i < l.inputMeterCount; ++i) 
    s.inputMeters.push_back(readFloat(b, 4 * (i < l.inputMeterPlaces.size() ? l.inputMeterPlaces[i] : i)));
  for (std::size_t i = 0; i < l.outputMeterCount; ++i) s.outputMeters.push_back(readFloat(b, l.outputMeterOffset + 4 * i));
  for (const auto& g : l.globals) {
    GlobalValue v{g.id, g.isFloat};
    if (g.isFloat) v.f = readFloat(b, g.offset);
    else v.i = static_cast<std::int32_t>(readLe32(b, g.offset));
    s.globals.push_back(v);
  }
  const auto fw = b.subspan(l.firmwareOffset, l.firmwareLength);
  s.firmware.assign(fw.begin(), std::find(fw.begin(), fw.end(), std::uint8_t{0}));
  for (std::size_t i = 0; i < l.inputCount; ++i) {
    const std::size_t o = l.inputOffset + l.inputStride * i;
    s.inputs.push_back({.gain = readFloat(b, o),
                        .trim = readFloat(b, o + 4),
                        .phantom = b[o + 9] != 0,
                        .hpf = b[o + 11] != 0,
                        .pad = b[o + 12] != 0,
                        .link = b[o + 13] != 0,
                        .autoGain = b[o + 18] != 0,
                        .autoGainState = b[o + 15],
                        .trimInput = b[o + 8] != 0});
  }
  return s;
}

std::string pairName(std::string_view left, std::string_view right) {
  std::size_t common = 0;
  while (common < left.size() && common < right.size() && left[common] == right[common]) ++common;
  // Back to the last word boundary, so "Output 3"/"Output 4" share "Output ", not "Output 3".
  while (common > 0 && left[common - 1] != ' ') --common;
  const auto prefix = left.substr(0, common);
  const auto a = left.substr(common);
  const auto b = right.substr(common);
  const auto trimmed = prefix.substr(0, prefix.empty() ? 0 : prefix.size() - 1);
  if (!prefix.empty() && a == "Left" && b == "Right") return std::string(trimmed);
  auto digits = [](std::string_view t) { return !t.empty() && std::ranges::all_of(t, [](char c) { return c >= '0' && c <= '9'; }); };
  if (!prefix.empty() && digits(a) && digits(b)) return std::format("{}{}/{}", prefix, a, b);
  return std::format("{} + {}", left, right);
}

std::string channelName(const StatusLayout::ChannelRef& c, const std::vector<std::string>& capture,
                        const std::vector<std::string>& playback) {
  const auto& names = c.capture ? capture : playback;
  return c.index < names.size() ? names[c.index] : std::string();
}

std::vector<std::string> mixNames(const StatusLayout& layout, const std::vector<std::string>& capture,
                                  const std::vector<std::string>& playback) {
  std::vector<std::string> out;
  for (std::size_t k = 0; k < layout.mixes.size(); ++k) {
    const auto& pair = layout.mixes[k];
    const auto& names = pair.capture ? capture : playback;
    const std::size_t i = pair.index;
    out.push_back(i + 1 < names.size() ? pairName(names[i], names[i + 1]) : std::format("Mix {}", k));
  }
  return out;
}

std::string_view globalName(std::uint32_t id) {
  switch (id) {
    case global::kDimMute: return "dim/mute";
    case global::kMuteButton: return "mute button";
    case global::kMainOut: return "main out";
    case global::kDimAmount: return "dim amount";
    case global::kMainEncoder: return "main encoder";
    case global::kSpeakerMode: return "speaker switching";
    case global::kSpeakers: return "speakers";
    case global::kPhones1: return "phones 1";
    case global::kPhones1Source: return "phones 1 source";
    case global::kPhones2: return "phones 2";
    case global::kPhones2Source: return "phones 2 source";
    case global::kSpdifSource: return "S/PDIF source";
    case global::kMixerMode: return "mixer mode";
    case global::kLedBrightness: return "LED brightness";
    default: return "";
  }
}

std::string_view inputSettingName(std::uint32_t id) {
  switch (id) {
    case input::kName: return "name";
    case input::kLink: return "link";
    case input::kGain: return "gain";
    case input::kTrim: return "trim";
    case input::kHpf: return "HPF";
    case input::kPad: return "pad";
    case input::kAutoGain: return "auto gain";
    case input::kPhantom: return "48V";
    default: return "";
  }
}

std::string globalValueText(const GlobalValue& v, const std::vector<std::string>& mixNames, const StatusLayout& layout) {
  if (v.isFloat) return std::format("{:.1f} dB", v.f);
  const auto i = v.i;
  auto pick = [&](std::span<const std::string_view> labels) -> std::string {
    return i >= 0 && static_cast<std::size_t>(i) < labels.size() ? std::string(labels[static_cast<std::size_t>(i)]) : std::to_string(i);
  };
  auto mix = [&]() -> std::string {
    const auto at = mixIndex(layout, i);
    return at >= 0 && static_cast<std::size_t>(at) < mixNames.size() ? mixNames[static_cast<std::size_t>(at)] : std::to_string(i);
  };
  switch (v.id) {
    case global::kDimMute: {
      if (i == 0) return "off";
      std::string t = (i & 1) ? "dim" : "";
      if (i & 2) t += t.empty() ? "mute" : " + mute";
      return t;
    }
    case global::kMuteButton: return pick(kMuteButtonLabels);
    case global::kMainEncoder: {
      const auto at = mainEncoderIndex(layout, i);
      return at < 0 ? std::to_string(i) : layout.mainEncoder[static_cast<std::size_t>(at)].label;
    }
    case global::kSpeakerMode: {
      const auto at = std::ranges::find(kSpeakerModes, i);
      return at == kSpeakerModes.end() ? std::to_string(i) : std::string(kSpeakerModeLabels[static_cast<std::size_t>(at - kSpeakerModes.begin())]);
    }
    case global::kSpeakers: return i == 0 ? "-" : std::format("{}{}", (i & 1) ? "A" : "", (i & 2) ? "B" : "");
    case global::kPhones1Source:
    case global::kPhones2Source: return mix();
    case global::kSpdifSource: return i == kSpdifOwnSource ? std::string(kSpdifOwnLabel) : mix();
    case global::kMixerMode: {
      const auto at = std::ranges::find(layout.mixerModes, i, &StatusLayout::MixerMode::value);
      return at == layout.mixerModes.end() ? std::to_string(i) : at->label;
    }
    default: return std::to_string(i);
  }
}

// ---- descriptors ----

std::expected<Configuration, std::string> parseConfiguration(std::span<const std::uint8_t> d) {
  if (d.size() < 9 || d[1] != 2) return std::unexpected("not a configuration descriptor");
  const std::size_t total = std::min<std::size_t>(readLe16(d, 2), d.size());
  Configuration c;
  Interface* current = nullptr;
  bool inAudioControl = false;
  for (std::size_t at = d[0]; at + 2 <= total;) {
    const std::size_t len = d[at];
    if (len < 2 || at + len > total) return std::unexpected(std::format("broken descriptor at byte {}", at));
    const auto x = d.subspan(at, len);
    const std::uint8_t type = x[1];
    if (type == 4 && len >= 9) {  // interface
      c.interfaces.push_back({.number = x[2], .altSetting = x[3], .interfaceClass = x[5], .nameIndex = x[8]});
      current = &c.interfaces.back();
      // Audio control: the first one. USB MIDI has one of its own (before its MIDI streaming
      // interface), without clocks or terminals.
      inAudioControl = x[5] == 1 && x[6] == 1 && (c.audio.interfaceNumber < 0 || c.audio.interfaceNumber == x[2]);
      if (inAudioControl) c.audio.interfaceNumber = x[2];
    } else if (type == 5 && len >= 7 && current) {  // endpoint
      if ((x[3] & 0x03) == 2) {                     // bulk
        if (x[2] & 0x80) current->bulkIn = x[2];
        else current->bulkOut = x[2];
        current->bulkMaxPacket = readLe16(x, 4);
      }
    } else if (type == 0x24 && inAudioControl && len >= 3) {  // class-specific, audio control (UAC2)
      const std::uint8_t sub = x[2];
      if (sub == 0x0A && len >= 8) {  // clock source
        c.audio.clocks.push_back({.id = x[3], .internal = (x[4] & 0x03) != 0, .nameIndex = x[7]});
      } else if (sub == 0x0B && len >= 5) {  // clock selector
        c.audio.clockSelector = x[3];
        const std::size_t pins = x[4];
        for (std::size_t p = 0; p < pins && 5 + p < len; ++p) c.audio.clockSelectorInputs.push_back(x[5 + p]);
      } else if (sub == 0x02 && len >= 17) {  // input terminal
        c.audio.terminals.push_back({.id = x[3], .type = readLe16(x, 4), .input = true, .channels = x[8],
                                     .firstChannelName = x[13]});
      } else if (sub == 0x03 && len >= 12) {  // output terminal
        c.audio.terminals.push_back({.id = x[3], .type = readLe16(x, 4), .input = false});
      }
    }
    at += len;
  }
  return c;
}

std::optional<Interface> findControlInterface(const Configuration& c) {
  for (const auto& i : c.interfaces)
    if (i.interfaceClass == 0xff && i.bulkIn && i.bulkOut) return i;
  return std::nullopt;
}

std::optional<Terminal> captureTerminal(const AudioControl& a) {
  for (const auto& t : a.terminals)
    if (t.input && t.type != 0x0101 && t.channels) return t;
  return std::nullopt;
}

std::optional<Terminal> playbackTerminal(const AudioControl& a) {
  for (const auto& t : a.terminals)
    if (t.input && t.type == 0x0101 && t.channels) return t;
  return std::nullopt;
}

std::string stringDescriptorText(std::span<const std::uint8_t> d) {
  std::string out;
  if (d.size() < 2 || d[1] != 3) return out;
  const std::size_t len = std::min<std::size_t>(d[0], d.size());
  for (std::size_t at = 2; at + 1 < len; at += 2) {
    char32_t c = readLe16(d, at);
    if (c >= 0xD800 && c < 0xDC00 && at + 3 < len) {  // a surrogate pair
      const char32_t lo = readLe16(d, at + 2);
      c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
      at += 2;
    }
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else if (c < 0x800) {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      out += static_cast<char>(0xE0 | (c >> 12));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (c >> 18));
      out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  return out;
}

}  // namespace tormix::quantum::usb
