#include "tormix/surface/mackie.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

namespace tormix::surface::mackie {

namespace {

constexpr std::uint8_t kHeader[] = {0xF0, 0x00, 0x00, 0x66, 0x14};  // Mackie, MCU (the X-Touch answers as one)

// Relative encoder value: 1..63 = right by that many, 65..127 = left by (value - 64).
int relative(int v) { return v < 64 ? v : -(v - 64); }

std::uint8_t ascii(char c) {
  const auto u = static_cast<unsigned char>(c);
  return u >= 0x20 && u < 0x7F ? u : static_cast<std::uint8_t>('?');
}

}  // namespace

std::optional<Event> decode(const midi::Message& m) {
  using midi::Type;
  switch (m.type()) {
    case Type::NoteOn:
    case Type::NoteOff: {
      const bool down = m.type() == Type::NoteOn;
      const int n = m.note();
      if (n >= note::FaderTouch && n <= note::MasterTouch) return Event{Event::Kind::Touch, n - note::FaderTouch, down};
      return Event{Event::Kind::Button, n, down};
    }
    case Type::PitchBend: {
      const int index = m.channel() - 1;
      if (index < 0 || index > kMaster) return std::nullopt;
      // 16380 is the top a fader sends; some send up to 16383: still 1.
      return Event{Event::Kind::Fader, index, false, std::min(1.0f, static_cast<float>(m.pitchBend() + 8192) / 16380.0f)};
    }
    case Type::ControlChange: {
      const int c = m.controller();
      if (c >= 16 && c < 16 + kStrips) return Event{Event::Kind::Encoder, c - 16, false, 0.0f, relative(m.value())};
      if (c == 60) return Event{Event::Kind::Jog, 0, false, 0.0f, relative(m.value())};
      return std::nullopt;
    }
    default: return std::nullopt;
  }
}

midi::Message fader(int index, float value) {
  const int v = static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 16380.0f)) - 8192;
  return midi::Message::pitchBend(std::clamp(index, 0, kMaster) + 1, std::clamp(v, -8192, 8191));
}

midi::Message led(int note, bool on) { return midi::Message::noteOn(1, note, on ? 127 : 0); }

midi::Message meter(int strip, float level) {
  const int l = static_cast<int>(std::lround(std::clamp(level, 0.0f, 1.0f) * 12.0f));
  return midi::Message{0xD0, static_cast<std::uint8_t>((std::clamp(strip, 0, kStrips - 1) << 4) | l)};
}

midi::Message ring(int strip, float value, bool centred) {
  const int pos = 1 + static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 10.0f));  // 1..11
  const int mode = centred ? 0x10 : 0x00;  // boost/cut from the centre, else a single dot
  return midi::Message::cc(1, 48 + std::clamp(strip, 0, kStrips - 1), mode | pos);
}

int segmentChar(char c, bool dot) {
  int v = 0x20;  // space
  const auto u = static_cast<unsigned char>(std::toupper(static_cast<unsigned char>(c)));
  if (u >= '@' && u <= '_') v = u - 0x40;  // @ A..Z [ \ ] ^ _ -> 0x00..0x1F
  else if (u >= ' ' && u <= '?') v = u;    // space, digits and signs as they are
  return v | (dot ? 0x40 : 0);
}

std::vector<midi::Message> assignmentDisplay(std::string_view text, bool dot) {
  // CC 75 = left character, CC 74 = right.
  const char l = text.size() > 0 ? text[0] : ' ', r = text.size() > 1 ? text[1] : ' ';
  return {midi::Message::cc(1, 75, segmentChar(l)), midi::Message::cc(1, 74, segmentChar(r, dot))};
}

std::vector<midi::Message> timecodeDisplay(std::string_view text) {
  // Characters with their dots: a '.' after a character lights that character's dot.
  std::vector<int> chars;
  for (std::size_t i = 0; i < text.size() && chars.size() < 10; ++i) {
    const bool dot = i + 1 < text.size() && text[i + 1] == '.' && text[i] != '.';
    chars.push_back(segmentChar(text[i], dot));
    if (dot) ++i;
  }
  // CC 73 = leftmost .. CC 64 = rightmost.
  std::vector<midi::Message> out;
  for (int i = 0; i < 10; ++i)
    out.push_back(midi::Message::cc(1, 73 - i, static_cast<std::size_t>(i) < chars.size() ? chars[static_cast<std::size_t>(i)] : segmentChar(' ')));
  return out;
}

midi::Message ringOff(int strip) { return midi::Message::cc(1, 48 + std::clamp(strip, 0, kStrips - 1), 0); }

midi::Message scribble(int strip, bool bottomLine, std::string_view text) {
  midi::Message m;
  m.bytes.assign(std::begin(kHeader), std::end(kHeader));
  m.bytes.push_back(0x12);
  m.bytes.push_back(static_cast<std::uint8_t>((bottomLine ? 56 : 0) + std::clamp(strip, 0, kStrips - 1) * 7));
  for (std::size_t i = 0; i < 7; ++i) m.bytes.push_back(ascii(i < text.size() ? text[i] : ' '));
  m.bytes.push_back(0xF7);
  return m;
}

midi::Message scribbleColors(const std::array<Color, kStrips>& colors) {
  midi::Message m;
  m.bytes.assign(std::begin(kHeader), std::end(kHeader));
  m.bytes.push_back(0x72);
  for (auto c : colors) m.bytes.push_back(static_cast<std::uint8_t>(c));
  m.bytes.push_back(0xF7);
  return m;
}

Color nearestColor(std::uint32_t rgb) {
  // By hue, as people see colours; grey and very dark shades show as white (still readable).
  const float r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
              b = static_cast<float>(rgb & 0xFF) / 255.0f;
  const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
  if (mx < 0.15f || d < 0.2f * mx) return Color::White;
  float h = 0.0f;  // degrees
  if (mx == r) h = 60.0f * std::fmod((g - b) / d + 6.0f, 6.0f);
  else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
  else h = 60.0f * ((r - g) / d + 4.0f);
  // Boundaries set by eye for the 6 colours the unit has: pinks read as magenta, sky blue as cyan.
  if (h < 20.0f) return Color::Red;
  if (h < 75.0f) return Color::Yellow;
  if (h < 165.0f) return Color::Green;
  if (h < 215.0f) return Color::Cyan;
  if (h < 265.0f) return Color::Blue;
  if (h < 340.0f) return Color::Magenta;
  return Color::Red;
}

}  // namespace tormix::surface::mackie
