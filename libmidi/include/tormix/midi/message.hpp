#pragma once
// A MIDI 1.0 message: raw bytes plus a timestamp, with helpers to read it.
// Channel voice messages are 1-3 bytes; sysex carries the whole F0 ... F7 block.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tormix::midi {

enum class Type : std::uint8_t {
  Invalid,
  NoteOff,          // 8n, or 9n with velocity 0
  NoteOn,           // 9n with velocity > 0
  PolyAftertouch,   // An
  ControlChange,    // Bn
  ProgramChange,    // Cn
  ChannelAftertouch,// Dn
  PitchBend,        // En
  SysEx,            // F0 ... F7
  TimeCode,         // F1
  SongPosition,     // F2
  SongSelect,       // F3
  TuneRequest,      // F6
  Clock,            // F8
  Start,            // FA
  Continue,         // FB
  Stop,             // FC
  ActiveSensing,    // FE
  Reset,            // FF
  Other,
};

struct Message {
  std::vector<std::uint8_t> bytes;
  std::int64_t time = 0;  // nanoseconds on std::chrono::steady_clock

  Message() = default;
  Message(std::initializer_list<std::uint8_t> b, std::int64_t t = 0) : bytes(b), time(t) {}

  // Same bytes; the timestamp is not compared.
  bool operator==(const Message& o) const { return bytes == o.bytes; }

  [[nodiscard]] std::uint8_t status() const { return bytes.empty() ? 0 : bytes[0]; }
  [[nodiscard]] std::uint8_t data1() const { return bytes.size() > 1 ? bytes[1] : 0; }
  [[nodiscard]] std::uint8_t data2() const { return bytes.size() > 2 ? bytes[2] : 0; }

  [[nodiscard]] Type type() const;
  [[nodiscard]] bool isChannel() const { return status() >= 0x80 && status() < 0xF0; }
  [[nodiscard]] bool isRealtime() const { return status() >= 0xF8; }
  [[nodiscard]] bool isNoteOn() const { return type() == Type::NoteOn; }
  [[nodiscard]] bool isNoteOff() const { return type() == Type::NoteOff; }
  [[nodiscard]] bool isNote() const { return isNoteOn() || isNoteOff(); }

  // 1..16 for channel messages, 0 otherwise.
  [[nodiscard]] int channel() const { return isChannel() ? (status() & 0x0F) + 1 : 0; }
  void setChannel(int ch);  // 1..16; ignored for system messages

  [[nodiscard]] int note() const { return data1(); }        // note messages and poly aftertouch
  [[nodiscard]] int velocity() const { return data2(); }    // note messages
  [[nodiscard]] int controller() const { return data1(); }  // CC number
  [[nodiscard]] int value() const { return data2(); }       // CC value
  [[nodiscard]] int program() const { return data1(); }     // 0..127
  [[nodiscard]] int pitchBend() const { return (data1() | (data2() << 7)) - 8192; }  // -8192..8191

  // Builders. Channels are 1..16; values are clamped to their 7/14-bit ranges.
  static Message noteOn(int ch, int note, int velocity);
  static Message noteOff(int ch, int note, int velocity = 0);
  static Message cc(int ch, int controller, int value);
  static Message programChange(int ch, int program);
  static Message pitchBend(int ch, int value);  // -8192..8191

  // One line for the monitor, e.g. "ch  1  Note On    C4 (60)  vel 100".
  [[nodiscard]] std::string describe() const;
};

// Bytes as they come from a MIDI port, into whole messages. More forgiving than the wire
// needs: realtime bytes (clock, start, stop, active sensing) inside a SysEx come out on their
// own and the SysEx stays whole; a SysEx cut off by a status byte (an aborted dump, a device
// that froze mid-message) is dropped, not left to swallow the notes after it; running status
// carries across packets. One decoder per input; not thread-safe.
struct StreamFilter {
  bool sysex = true, clock = true, activeSensing = false;
};
class StreamDecoder {
 public:
  using Filter = StreamFilter;
  static constexpr std::size_t kMaxSysEx = 1 << 20;  // longer: dropped (no device sends that)
  explicit StreamDecoder(Filter f = {}) : filter_(f) {}
  void feed(std::span<const std::uint8_t> bytes, std::int64_t time, const std::function<void(Message&&)>& out);
  [[nodiscard]] std::size_t droppedSysEx() const { return droppedSysEx_; }

 private:
  Filter filter_;
  std::vector<std::uint8_t> sysex_;
  bool inSysEx_ = false;
  std::uint8_t running_ = 0;  // the status of the channel message being read (or running)
  std::uint8_t data_[2]{};
  int have_ = 0, need_ = 0;
  std::size_t droppedSysEx_ = 0;
};

// "C4" for 60 (middle C, the common convention; Yamaha calls it C3), "C#-1" for 1.
std::string noteName(int note);
// "Volume" for 7, "Sustain" for 64; empty when the controller has no common name.
std::string_view controllerName(int controller);
std::string_view typeName(Type t);

}  // namespace tormix::midi
