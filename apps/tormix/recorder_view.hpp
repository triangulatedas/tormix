#pragma once
// The recorder view (docs/RECORDER_PLAN.md): a tape machine for MIDI and audio tracks. Tracks
// are swim lanes with time running right; below them, the selected track larger (a piano
// roll, or the waveform). The tape itself is the MIDI side's Deck (libmidi deck.hpp); the
// view draws a copy of it and sends every change there. Reels are saved a second after a
// change, in the settings folder's Reels/. Audio tracks don't record yet.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>

#include "tormix/midi/deck.hpp"
#include "tormix/midi/reel.hpp"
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
  // The tape machine, and where reels are kept. Without a deck the view shows nothing.
  void setDeck(midi::Deck* deck, std::filesystem::path reelsFolder);

  void drawToolbar(Toolbar& tb);
  void drawBody(float height);
  // The transport (commands, keys, controllers).
  void playStop();
  void stop();  // stop; when stopped, back to the start
  void record();
  void toggleArmed();
  void home();
  void wind(double seconds);
  // Zoom in (factor > 1) or out around the playhead, keeping it where it is on screen.
  void zoomBy(double factor);
  // A line for the status bar.
  void note(std::string text) { status_ = std::move(text); }
  void locate(double seconds);
  void undo();  // the last take or edit
  void redo();
  // Follows the tape (and saves the reel after a change); call once a frame.
  void update(double dt);
  void saveNow();
  [[nodiscard]] const std::string& status() const { return status_; }

  [[nodiscard]] bool playing() const { return playing_; }
  [[nodiscard]] bool recording() const { return recording_; }
  [[nodiscard]] bool armed() const { return armed_; }
  [[nodiscard]] double position() const { return std::max(0.0, playhead_); }
  // Seconds to the punch-in, in a pre-roll (0 when not in one).
  [[nodiscard]] double preRollLeft() const { return countdown_; }
  // The left and right markers (at the playhead, or at a time) and the loop between them.
  void setLeft(std::optional<double> at = std::nullopt);
  void setRight(std::optional<double> at = std::nullopt);
  void toggleLoop();
  void gotoLeft();
  void gotoRight();
  [[nodiscard]] bool looping() const { return markers_.loop; }
  void punch();     // punch in, or out when recording
  void punchIn();
  void punchOut();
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
    bool record = false, mute = false, hidden = false;
    std::vector<Note> notes;   // MIDI: what plays
    struct Box {               // a take: where it shows, its pre-recording, its own notes
      int id = 0;
      double begin = 0, end = 0, pre = 0;
      double from = 0, to = 0;  // all it recorded, also what trimming hides
      std::vector<Note> notes;
    };
    std::vector<Box> takes;    // the oldest first
    std::vector<float> peaks;  // audio: the level 0..1 per 1/kPeakRate s
    int lowPitch = 48, highPitch = 72;  // MIDI: the notes' range, for drawing
  };
  static constexpr double kPeakRate = 100.0;

  midi::Deck* deck_ = nullptr;
  std::filesystem::path reelsDir_;
  std::string reelName_;
  bool started_ = false;
  std::uint64_t tapeVersion_ = ~0ull, savedVersion_ = 0;
  std::chrono::steady_clock::time_point saveAt_{};
  std::vector<midi::TapeTrack> tape_;  // a copy of the deck's tape, as of tapeVersion_
  std::vector<std::pair<std::string, std::vector<midi::TapeEvent>>> take_;  // being recorded
  double takeStart_ = 0;
  std::vector<MidiTrackRef> refs_;     // the rig's MIDI tracks
  std::vector<Track> tracks_;          // the lanes shown
  bool lanesDirty_ = true;
  int hiddenCount_ = 0;
  std::string selected_;
  std::string status_;
  // The transport as of the last sync().
  double playhead_ = 0, length_ = 0;
  midi::TapeMarkers markers_;
  enum class MarkerDrag : std::uint8_t { None, Left, Right };
  MarkerDrag markerDrag_ = MarkerDrag::None;
  double rulerMenuAt_ = 0;
  void drawMarkers(ImDrawList* dl, ImVec2 a, ImVec2 b, float lanesBottom);
  bool playing_ = false, recording_ = false, armed_ = false, canUndo_ = false;
  double armedSeconds_ = 15;
  double preRoll_ = 0, countdown_ = 0;
  void loadSettings();
  void saveSettings();
  double shownPlayhead_ = 0;  // as drawn last frame
  double zoom_ = 14;       // px per second
  double scroll_ = 0;      // the time at the lanes' left edge
  float editorHeight_ = 340;
  std::string removeAsk_;  // a track whose removal (and recording) waits for a yes
  // Editing takes.
  enum class Tool : std::uint8_t { Select, Razor } tool_ = Tool::Select;
  std::string selTrack_;
  int selTake_ = 0;
  std::pair<std::string, int> lastSeenTake_;
  bool canRedo_ = false;
  std::set<std::string> expanded_;  // tracks showing each take on a row
  struct Drag {
    enum class Kind : std::uint8_t { Move, TrimBegin, TrimEnd } kind = Kind::Move;
    std::string track;
    int take = 0;
    double grabbedAt = 0, begin = 0, end = 0;  // the take as it was when grabbed
    double now = 0;                            // where the mouse is (tape time)
  };
  std::optional<Drag> drag_;
  std::optional<double> snapLine_;  // where a dragged edge snapped (drawn as a guide)
  double snapDrag(const Drag& d, double mouse);
  bool scrubbing_ = false;  // dragging the playhead along a lane

  void sync();
  void rebuildLanes();
  Track* selectedTrack();
  [[nodiscard]] std::string nameOf(const std::string& id) const;
  void editTrack(const std::string& id, const std::function<void(midi::TapeTrack&)>& f);
  void loadLatestReel();
  void openReel(const std::filesystem::path& dir);
  void newReel();
  void drawReelMenu();
  void drawEditTools();
  void editTape(const std::function<bool(midi::Tape&)>& f);
  void cutAtPlayhead();
  void deleteSelected();
  [[nodiscard]] float laneHeight(const Track& t) const;
  void drawTakes(ImDrawList* dl, const Track& t, ImVec2 a, ImVec2 b);
  void handleLane(Track& t, ImVec2 a, ImVec2 b, float x0);
  [[nodiscard]] const Track::Box* takeAt(const Track& t, double time, float y, ImVec2 a) const;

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
  void wheelOverTime(float x0);
  void drawTimeBar(ImVec2 a, ImVec2 b);
  [[nodiscard]] double tapeExtent() const;  // seconds: the reel's end (or the playhead), plus a little
  [[nodiscard]] double minZoom() const;     // the farthest out: the whole reel in view
  float lanesWidth_ = 0;  // the lanes' width in pixels, last frame (for zooming from controllers)
};

}  // namespace tormix::desktop
