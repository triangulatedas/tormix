#include "tormix/midi/midi_clock.hpp"

#include <algorithm>
#include <cmath>

namespace tormix::midi {

namespace {

constexpr long kPerSixteenth = 6;  // clocks: 24 a quarter note
constexpr long kCatchUp = 24;      // at most this many clocks at once (after a stall)

}  // namespace

void MidiClock::begin(double at, std::vector<Message>& out) {
  // `at`: clocks from 0:00. The next 16th from here: Song Position now, Start/Continue there.
  long sixteenth = static_cast<long>(std::ceil(at / kPerSixteenth - 1e-9));
  if (sixteenth < 0) sixteenth = 0;
  fromTop_ = sixteenth == 0;
  startPulse_ = sixteenth * kPerSixteenth;
  if (!fromTop_) {
    const auto spp = static_cast<int>(std::min<long>(sixteenth, 16383));
    out.push_back(Message{0xF2, static_cast<std::uint8_t>(spp & 0x7F), static_cast<std::uint8_t>((spp >> 7) & 0x7F)});
  }
  nextPulse_ = static_cast<long>(std::ceil(at - 1e-9));
  state_ = State::Waiting;
}

void MidiClock::update(bool playing, double position, const TapeTempo& tempo, std::vector<Message>& out) {
  if (!playing) {
    if (state_ != State::Stopped) out.push_back(Message{0xFC});
    state_ = State::Stopped;
    return;
  }
  const double at = tempo.quarterAt(position) * 24.0;  // clocks from 0:00, on the tempo map
  const bool regrid = state_ != State::Stopped && !tempo.sameGrid(grid_);
  const bool moved = regrid && std::abs(at - grid_.quarterAt(position) * 24.0) > 0.5;  // to another place in the bars
  if (state_ == State::Stopped || regrid) grid_ = tempo;
  if (state_ == State::Stopped) {
    begin(at, out);
  } else if (moved || position < last_ - 0.001 || position > last_ + 0.25) {  // a jump: locate, or a loop going round
    if (state_ == State::Running) out.push_back(Message{0xFC});
    begin(at, out);
  }
  last_ = position;
  // The clocks up to here; Start/Continue just before the one it belongs to.
  const auto upTo = static_cast<long>(std::floor(at + 1e-9));
  if (upTo - nextPulse_ >= kCatchUp) nextPulse_ = upTo - kCatchUp + 1;
  for (; nextPulse_ <= upTo; ++nextPulse_) {
    if (state_ == State::Waiting && nextPulse_ >= startPulse_) {
      out.push_back(Message{static_cast<std::uint8_t>(fromTop_ ? 0xFA : 0xFB)});
      state_ = State::Running;
    }
    out.push_back(Message{0xF8});
  }
}

void MidiClick::release(std::vector<TapeOut>& out) {
  if (held_ >= 0) out.push_back({track_, Message::noteOff(10, held_)});
  held_ = -1;
}

void MidiClick::update(bool running, double position, double now, const TapeTempo& tempo, std::vector<TapeOut>& out,
                       double started) {
  if (held_ >= 0 && (now >= offAt_ || !running || tempo.clickTrack != track_)) release(out);
  if (!running || tempo.clickTrack.empty()) {
    running_ = false;
    return;
  }
  const auto beatAt = [&](double t) { return static_cast<long>(std::floor(tempo.beatAt(t))); };
  const long b = beatAt(position);
  // Starting, or after a jump: the beat just before where the tape started, so a start
  // exactly on a beat clicks (by the first update the tape has already moved on).
  if (!running_ || position < last_ - 0.001 || std::abs(b - lastBeat_) > 2) {
    const double from = started >= 0 && position - started >= 0 && position - started < 0.1 ? started : position;
    lastBeat_ = beatAt(from - 0.0005);
    running_ = true;
  }
  last_ = position;
  if (b == lastBeat_) return;
  lastBeat_ = b;
  const bool one = tempo.barBeatOf(b).second == 1;
  release(out);
  track_ = tempo.clickTrack;
  held_ = std::clamp(one ? tempo.clickNote1 : tempo.clickNote2, 0, 127);
  const int vel = std::clamp(tempo.clickVelocity, 1, 127);
  out.push_back({track_, Message::noteOn(10, held_, one ? vel : std::max(1, vel * 3 / 4))});
  offAt_ = now + 0.05;
}

const char* gmDrumName(int note) {
  static constexpr const char* kNames[] = {
      "Acoustic Bass Drum", "Bass Drum 1",    "Side Stick",     "Acoustic Snare", "Hand Clap",      "Electric Snare",
      "Low Floor Tom",      "Closed Hi-Hat",  "High Floor Tom", "Pedal Hi-Hat",   "Low Tom",        "Open Hi-Hat",
      "Low-Mid Tom",        "Hi-Mid Tom",     "Crash Cymbal 1", "High Tom",       "Ride Cymbal 1",  "Chinese Cymbal",
      "Ride Bell",          "Tambourine",     "Splash Cymbal",  "Cowbell",        "Crash Cymbal 2", "Vibraslap",
      "Ride Cymbal 2",      "Hi Bongo",       "Low Bongo",      "Mute Hi Conga",  "Open Hi Conga",  "Low Conga",
      "High Timbale",       "Low Timbale",    "High Agogo",     "Low Agogo",      "Cabasa",         "Maracas",
      "Short Whistle",      "Long Whistle",   "Short Guiro",    "Long Guiro",     "Claves",         "Hi Wood Block",
      "Low Wood Block",     "Mute Cuica",     "Open Cuica",     "Mute Triangle",  "Open Triangle"};
  return note >= 35 && note <= 81 ? kNames[note - 35] : "";
}

}  // namespace tormix::midi
