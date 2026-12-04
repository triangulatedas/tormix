#include "tormix/midi/message.hpp"

#include <algorithm>
#include <array>
#include <format>

namespace tormix::midi {

namespace {
std::uint8_t u7(int v) { return static_cast<std::uint8_t>(std::clamp(v, 0, 127)); }
std::uint8_t chan(int ch) { return static_cast<std::uint8_t>(std::clamp(ch, 1, 16) - 1); }
}  // namespace

Type Message::type() const {
  const auto s = status();
  if (s < 0x80) return Type::Invalid;
  if (s < 0xF0) {
    switch (s & 0xF0) {
      case 0x80: return Type::NoteOff;
      case 0x90: return data2() == 0 ? Type::NoteOff : Type::NoteOn;
      case 0xA0: return Type::PolyAftertouch;
      case 0xB0: return Type::ControlChange;
      case 0xC0: return Type::ProgramChange;
      case 0xD0: return Type::ChannelAftertouch;
      default: return Type::PitchBend;
    }
  }
  switch (s) {
    case 0xF0: return Type::SysEx;
    case 0xF1: return Type::TimeCode;
    case 0xF2: return Type::SongPosition;
    case 0xF3: return Type::SongSelect;
    case 0xF6: return Type::TuneRequest;
    case 0xF8: return Type::Clock;
    case 0xFA: return Type::Start;
    case 0xFB: return Type::Continue;
    case 0xFC: return Type::Stop;
    case 0xFE: return Type::ActiveSensing;
    case 0xFF: return Type::Reset;
    default: return Type::Other;
  }
}

void Message::setChannel(int ch) {
  if (isChannel()) bytes[0] = static_cast<std::uint8_t>((bytes[0] & 0xF0) | chan(ch));
}

Message Message::noteOn(int ch, int note, int velocity) {
  return {static_cast<std::uint8_t>(0x90 | chan(ch)), u7(note), u7(velocity)};
}
Message Message::noteOff(int ch, int note, int velocity) {
  return {static_cast<std::uint8_t>(0x80 | chan(ch)), u7(note), u7(velocity)};
}
Message Message::cc(int ch, int controller, int value) {
  return {static_cast<std::uint8_t>(0xB0 | chan(ch)), u7(controller), u7(value)};
}
Message Message::programChange(int ch, int program) {
  return {static_cast<std::uint8_t>(0xC0 | chan(ch)), u7(program)};
}
Message Message::pitchBend(int ch, int value) {
  const int v = std::clamp(value, -8192, 8191) + 8192;
  return {static_cast<std::uint8_t>(0xE0 | chan(ch)), static_cast<std::uint8_t>(v & 0x7F),
          static_cast<std::uint8_t>(v >> 7)};
}

std::string noteName(int note) {
  static constexpr std::array<std::string_view, 12> kNames{"C", "C#", "D", "D#", "E", "F",
                                                           "F#", "G", "G#", "A", "A#", "B"};
  if (note < 0 || note > 127) return "?";
  return std::format("{}{}", kNames[static_cast<std::size_t>(note % 12)], note / 12 - 1);
}

std::string_view controllerName(int controller) {
  switch (controller) {
    case 0: return "Bank MSB";
    case 1: return "Modulation";
    case 2: return "Breath";
    case 4: return "Foot";
    case 5: return "Portamento Time";
    case 6: return "Data Entry";
    case 7: return "Volume";
    case 8: return "Balance";
    case 10: return "Pan";
    case 11: return "Expression";
    case 32: return "Bank LSB";
    case 64: return "Sustain";
    case 65: return "Portamento";
    case 66: return "Sostenuto";
    case 67: return "Soft";
    case 71: return "Resonance";
    case 72: return "Release";
    case 73: return "Attack";
    case 74: return "Cutoff";
    case 91: return "Reverb";
    case 93: return "Chorus";
    case 98: return "NRPN LSB";
    case 99: return "NRPN MSB";
    case 100: return "RPN LSB";
    case 101: return "RPN MSB";
    case 120: return "All Sound Off";
    case 121: return "Reset All Controllers";
    case 123: return "All Notes Off";
    default: return {};
  }
}

std::string_view typeName(Type t) {
  switch (t) {
    case Type::Invalid: return "Invalid";
    case Type::NoteOff: return "Note Off";
    case Type::NoteOn: return "Note On";
    case Type::PolyAftertouch: return "Poly AT";
    case Type::ControlChange: return "CC";
    case Type::ProgramChange: return "Program";
    case Type::ChannelAftertouch: return "Chan AT";
    case Type::PitchBend: return "Pitch Bend";
    case Type::SysEx: return "SysEx";
    case Type::TimeCode: return "Time Code";
    case Type::SongPosition: return "Song Pos";
    case Type::SongSelect: return "Song Select";
    case Type::TuneRequest: return "Tune Request";
    case Type::Clock: return "Clock";
    case Type::Start: return "Start";
    case Type::Continue: return "Continue";
    case Type::Stop: return "Stop";
    case Type::ActiveSensing: return "Active Sensing";
    case Type::Reset: return "Reset";
    case Type::Other: break;
  }
  return "Other";
}

std::string Message::describe() const {
  const auto t = type();
  std::string head = isChannel() ? std::format("ch {:>2}  {:<10}", channel(), typeName(t))
                                 : std::format("       {:<10}", typeName(t));
  switch (t) {
    case Type::NoteOn:
    case Type::NoteOff:
      return std::format("{} {:<4} ({:>3})  vel {}", head, noteName(note()), note(), velocity());
    case Type::PolyAftertouch:
      return std::format("{} {:<4} ({:>3})  {}", head, noteName(note()), note(), data2());
    case Type::ControlChange: {
      const auto name = controllerName(controller());
      return std::format("{} {:>3} = {:>3}{}{}", head, controller(), value(), name.empty() ? "" : "  ", name);
    }
    case Type::ProgramChange: return std::format("{} {} (sent as {})", head, program() + 1, program());
    case Type::ChannelAftertouch: return std::format("{} {}", head, data1());
    case Type::PitchBend: return std::format("{} {:+}", head, pitchBend());
    case Type::SongPosition: return std::format("{} {}", head, data1() | (data2() << 7));
    case Type::SongSelect: return std::format("{} {}", head, data1());
    case Type::SysEx: {
      std::string s = std::format("{} {} bytes:", head, bytes.size());
      const std::size_t shown = std::min<std::size_t>(bytes.size(), 16);
      for (std::size_t i = 0; i < shown; ++i) s += std::format(" {:02X}", bytes[i]);
      if (shown < bytes.size()) s += " ...";
      return s;
    }
    case Type::Invalid:
    case Type::Other: {
      std::string s = head;
      for (auto b : bytes) s += std::format(" {:02X}", b);
      return s;
    }
    default: return head;
  }
}

void StreamDecoder::feed(std::span<const std::uint8_t> bytes, std::int64_t time, const std::function<void(Message&&)>& out) {
  auto emit = [&](std::vector<std::uint8_t> b) {
    Message m;
    m.bytes = std::move(b);
    m.time = time;
    out(std::move(m));
  };
  auto dropSysEx = [&] {
    if (inSysEx_) ++droppedSysEx_;
    inSysEx_ = false;
    sysex_.clear();
  };
  for (const std::uint8_t b : bytes) {
    if (b >= 0xF8) {  // realtime: anywhere, on its own, changes nothing
      const bool clock = b == 0xF8 || b == 0xFA || b == 0xFB || b == 0xFC;
      if ((clock && !filter_.clock) || (b == 0xFE && !filter_.activeSensing) || b == 0xF9 || b == 0xFD) continue;
      emit({b});
      continue;
    }
    if (b == 0xF0) {
      dropSysEx();  // one that never ended
      running_ = 0;
      inSysEx_ = true;
      sysex_.push_back(b);
      continue;
    }
    if (b == 0xF7) {
      if (!inSysEx_) continue;
      sysex_.push_back(b);
      inSysEx_ = false;
      if (filter_.sysex) emit(std::move(sysex_));
      sysex_.clear();
      continue;
    }
    if (b >= 0x80) {  // any other status ends a SysEx that hasn't (it was cut off)
      dropSysEx();
      if (b < 0xF0) {
        running_ = b;
        const auto hi = b & 0xF0;
        need_ = hi == 0xC0 || hi == 0xD0 ? 1 : 2;
      } else {  // system common: no running status
        running_ = 0;
        need_ = b == 0xF1 || b == 0xF3 ? 1 : b == 0xF2 ? 2 : 0;
        if (need_ == 0) {
          emit({b});
          continue;
        }
        running_ = b;
      }
      have_ = 0;
      continue;
    }
    // A data byte.
    if (inSysEx_) {
      if (sysex_.size() >= kMaxSysEx) dropSysEx();
      else sysex_.push_back(b);
      continue;
    }
    if (running_ == 0) continue;  // nothing it belongs to
    data_[have_++] = b;
    if (have_ < need_) continue;
    std::vector<std::uint8_t> m{running_};
    m.insert(m.end(), data_, data_ + need_);
    have_ = 0;
    if (running_ >= 0xF0) running_ = 0;  // system common: once
    emit(std::move(m));
  }
}

}  // namespace tormix::midi
