#include "tormix/surface/calibration.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace tormix::surface {

const CalibratedInput* Calibration::input(int number) const {
  auto it = std::ranges::find(inputs, number, &CalibratedInput::number);
  return it == inputs.end() ? nullptr : &*it;
}

CalibratedInput* Calibration::input(int number) {
  auto it = std::ranges::find(inputs, number, &CalibratedInput::number);
  return it == inputs.end() ? nullptr : &*it;
}

const HandKnob* Calibration::knobFor(int number) const {
  if (number <= 0) return nullptr;
  auto it = std::ranges::find(knobs, number, &HandKnob::input);
  return it == knobs.end() ? nullptr : &*it;
}

HandKnob* Calibration::knobFor(int number) {
  if (number <= 0) return nullptr;
  auto it = std::ranges::find(knobs, number, &HandKnob::input);
  return it == knobs.end() ? nullptr : &*it;
}

const DeviceLevel* Calibration::levelFor(int number) const {
  if (number <= 0) return nullptr;
  auto it = std::ranges::find(levels, number, &DeviceLevel::input);
  return it == levels.end() ? nullptr : &*it;
}

double levelDb(int value, int max) {
  if (value <= 0 || max <= 0) return -120.0;
  return 40.0 * std::log10(static_cast<double>(value) / max);
}

std::optional<int> levelCorrection(int value, int max, double offDb) {
  if (value <= 0 || max <= 0) return std::nullopt;
  const double want = static_cast<double>(max) * std::pow(10.0, (levelDb(value, max) - offDb) / 40.0);
  const int to = std::clamp(static_cast<int>(std::lround(want)), 1, max);
  if (to == value) return std::nullopt;
  return to;
}

std::vector<std::string> levelKeys(const MixerSession& session, const Channel& ch) {
  std::vector<std::string> keys;
  if (ch.kind != ChannelKind::Analog) return keys;  // ADAT reports a trim, but it does nothing
  auto has = [&](std::string_view key) { return session.param(std::format("{}.{}", ch.id, key)) != nullptr; };
  // A jack in a combo socket is a line input: the preamp (gain, PAD) is out of the path.
  const auto active = std::format("{}.x.preampactive", ch.id);
  const bool preamp = !session.param(active) || session.getFloat(active).value_or(1.0f) > 0.5f;
  if (preamp && has("gain")) keys.emplace_back("gain");
  if (has("trim")) keys.emplace_back("trim");
  if (preamp && has("pad")) keys.emplace_back("pad");
  return keys;
}

Calibration capture(const MixerSession& session, const Calibration& base, std::string stored) {
  Calibration cal = base;
  cal.stored = std::move(stored);
  cal.inputs.clear();
  const auto& m = session.model();
  if (!m) return cal;
  for (const auto& ch : m->inputs) {
    if (ch.kind == ChannelKind::Playback) continue;
    CalibratedInput in{.number = ch.number, .name = ch.userLabel.empty() ? ch.hardwareLabel : ch.userLabel};
    if (const auto* old = base.input(ch.number)) in.targetDb = old->targetDb;
    for (const auto& key : levelKeys(session, ch))
      if (auto v = session.getFloat(std::format("{}.{}", ch.id, key))) in.values[key] = *v;
    cal.inputs.push_back(std::move(in));
  }
  return cal;
}

std::vector<LevelChange> differences(const Calibration& cal, const MixerSession& session) {
  std::vector<LevelChange> out;
  const auto& m = session.model();
  if (!m) return out;
  for (const auto& ch : m->inputs) {
    const auto* in = cal.input(ch.number);
    if (!in) continue;
    for (const auto& key : levelKeys(session, ch)) {
      auto want = in->values.find(key);
      if (want == in->values.end()) continue;  // stored while the input was something else (line vs XLR)
      const auto id = std::format("{}.{}", ch.id, key);
      const float now = session.getFloat(id).value_or(want->second);
      if (std::abs(now - want->second) > 0.002f) out.push_back({ch.number, key, id, now, want->second});
    }
  }
  return out;
}

int apply(const Calibration& cal, MixerSession& session) {
  int n = 0;
  for (const auto& c : differences(cal, session))
    if (session.set(c.id, c.to)) ++n;
  return n;
}

namespace {
const char* howMuch(double db) {
  db = std::abs(db);
  return db <= 3.0 ? "a little" : db <= 8.0 ? "a bit" : "a lot";
}
}  // namespace

Advice advise(double peakDb, double targetDb, std::string_view what) {
  const std::string thing = what.empty() ? std::string("the source") : std::string(what);
  Advice a;
  if (!std::isfinite(peakDb) || peakDb <= kSilenceDb) {
    a.text = "Play your loudest";
    return a;
  }
  a.offDb = peakDb - targetDb;
  if (peakDb >= -0.5) {
    a.verdict = Advice::Verdict::Clipping;
    a.text = std::format("Clipping: turn {} down, then play again", thing);
  } else if (std::abs(a.offDb) <= kToleranceDb) {
    a.verdict = Advice::Verdict::Ok;
    a.text = std::format("OK ({:.1f} dBFS)", peakDb);
  } else if (a.offDb > 0) {
    a.verdict = Advice::Verdict::High;
    a.text = std::format("{:.0f} dB too loud: turn {} down {}", a.offDb, thing, howMuch(a.offDb));
  } else {
    a.verdict = Advice::Verdict::Low;
    a.text = std::format("{:.0f} dB too quiet: turn {} up {}", -a.offDb, thing, howMuch(a.offDb));
  }
  return a;
}

std::optional<Correction> correction(const MixerSession& session, const Channel& ch, double offDb) {
  const auto keys = levelKeys(session, ch);
  // XLR: the preamp's gain; a line input: the trim.
  std::string key;
  if (std::ranges::contains(keys, "gain")) key = "gain";
  else if (std::ranges::contains(keys, "trim")) key = "trim";
  else return std::nullopt;
  const auto id = std::format("{}.{}", ch.id, key);
  const auto* p = session.param(id);
  const auto now = session.getFloat(id);
  if (!p || !now || p->info.curve != Curve::Linear || p->info.max <= p->info.min) return std::nullopt;
  const double range = p->info.max - p->info.min;
  const double db = p->info.min + *now * range;
  const double want = std::clamp(db - offDb, p->info.min, p->info.max);
  if (std::abs(want - db) < 0.25) return std::nullopt;
  const double step = key == "trim" ? 0.5 : 1.0;  // the device's own steps
  const double rounded = std::clamp(std::round(want / step) * step, p->info.min, p->info.max);
  return Correction{key, id, static_cast<float>((rounded - p->info.min) / range), db - rounded};
}

std::string clockText(float position) {
  // 0 = 7 o'clock, 0.5 = 12, 1 = 5; to the nearest half hour.
  const double halfHours = std::round((7.0 + std::clamp(position, 0.0f, 1.0f) * 10.0) * 2.0);
  int hour = static_cast<int>(halfHours) / 2 % 12;
  if (hour == 0) hour = 12;
  return static_cast<int>(halfHours) % 2 ? std::format("{}:30", hour) : std::format("{} o'clock", hour);
}

}  // namespace tormix::surface
