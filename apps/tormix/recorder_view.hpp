#pragma once
// The recorder view (docs/RECORDER_PLAN.md): a tape machine for MIDI and audio tracks. Tracks
// are swim lanes with time running right; below them, the selected track larger (a piano
// roll, or the waveform). The transport works on the view's own playhead.
//
// PROTOTYPE (step 1): the MIDI tracks' notes are made up; nothing records or plays sound yet.
// The MIDI lanes are the rig's tracks; audio lanes are the mixer channels marked to record.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>

#include "ui_common.hpp"

namespace tormix::desktop {

class RecorderView {
 public:
  // A MIDI track of the rig, as the recorder shows it.
  struct MidiTrackRef {
    std::string id, name, output;  // output: where it plays ("INTEGRA-7 part 1", "The Grand 3")
    std::uint32_t color = 0;       // 0xRRGGBB, 0 = none
  };
  void setMidiTracks(const std::vector<MidiTrackRef>& tracks);

  void drawToolbar(Toolbar& tb);
  void drawBody(float height);
  // The transport (commands, keys, controllers).
  void playStop();
  void stop();  // stop; when stopped, back to the start
  void record();
  void toggleArmed();
  void home();
  void wind(double seconds);
  // Advances the playhead while playing; call once a frame.
  void update(double dt);

  [[nodiscard]] bool playing() const { return playing_; }
  [[nodiscard]] bool recording() const { return recording_; }
  [[nodiscard]] bool armed() const { return armed_; }
  [[nodiscard]] double position() const { return playhead_; }
  // Two things per track (docs/RECORDER_PLAN.md):
  // - on tape: it is a track in the recorder; its recordings live there. MIDI tracks always
  //   are (the MIDI view decides which exist); audio tracks are added and removed on purpose.
  // - Record (the red dot): it records when you press Record. Taking it off removes nothing.
  [[nodiscard]] bool onTape(const std::string& id) const;
  [[nodiscard]] bool hasRecording(const std::string& id) const;
  [[nodiscard]] bool recordMarked(const std::string& id) const;
  void toggleRecordMark(const std::string& id);
  void addAudio(const std::string& id, const std::string& name, const std::string& source);
  void removeTrack(const std::string& id);  // an audio track, with what it holds
  void renameAudio(const std::string& id, const std::string& name);
  // The audio channels that can be added (the app's mixer channels), for "+ Audio track".
  struct AudioChoice {
    std::string id, name, source;
  };
  std::function<std::vector<AudioChoice>()> audioChoices;

 private:
  struct Note {
    double start = 0, length = 0;
    int pitch = 60, velocity = 100;
  };
  struct Track {
    enum class Kind : std::uint8_t { Midi, Audio } kind = Kind::Midi;
    std::string id, name, source;
    std::uint32_t color = 0;  // 0xRRGGBB, 0 = by kind
    bool record = false, mute = false;
    std::vector<Note> notes;   // MIDI
    std::vector<float> peaks;  // audio: the level 0..1 per 1/kPeakRate s
    int lowPitch = 48, highPitch = 72;  // MIDI: the notes' range, for drawing
  };
  static constexpr double kPeakRate = 100.0;

  std::vector<Track> tracks_;
  std::string selected_;
  double playhead_ = 0, length_ = 180;
  bool playing_ = false, recording_ = false, armed_ = false;
  double armedSeconds_ = 15;
  double zoom_ = 14;       // px per second
  double scroll_ = 0;      // the time at the lanes' left edge
  float editorHeight_ = 340;
  std::string removeAsk_;  // a track whose removal (and recording) waits for a yes

  static void makeDemoNotes(Track& t, std::size_t index);
  Track* selectedTrack();

  // Drawing parts; x0/x1 the lanes' time area on screen.
  [[nodiscard]] float timeToX(double t, float x0) const { return x0 + static_cast<float>((t - scroll_) * zoom_); }
  [[nodiscard]] double xToTime(float x, float x0) const { return scroll_ + (x - x0) / zoom_; }
  void drawRuler(ImDrawList* dl, ImVec2 a, ImVec2 b);
  void drawLaneContent(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b, bool large);
  void drawTrackHeader(Track& t, ImVec2 a, ImVec2 b);
  void drawAddAudio(ImVec2 a, ImVec2 b);
  void drawRemoveAsk();
  [[nodiscard]] static double recordedSeconds(const Track& t);
  void drawPianoKeys(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b);
  void handleTimeArea(const char* id, ImVec2 a, ImVec2 b, float x0, Track* lane);
  void zoomAround(float factor, float mouseX, float x0);
};

}  // namespace tormix::desktop
