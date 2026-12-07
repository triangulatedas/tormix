#pragma once
// Surface commands that can be bound to a keyboard key (desktop) or a
// controller button (X-Touch, later).

#include <array>
#include <string_view>

namespace tormix::surface {

enum class Command {
  ToggleMainAux,  // faders switch between Main L/R and the last aux mix shown
  ToggleView,     // desktop: switch between the mixer and the MIDI view
  MidiPanic,      // all notes and sound off on the MIDI tracks' outputs
  PerformancePrev,  // MIDI: previous performance in the setlist
  PerformanceNext,  // MIDI: next performance
  PerformanceSave,  // MIDI: update the current performance with the changes made
  Save,             // what the view shows: mixer the scene, MIDI the performance, recorder the reel
  TrackPrev,        // MIDI: select the previous track
  TrackNext,        // MIDI: select the next track
  PlayModeToggle,   // MIDI: play all tracks / only the selected one
  TrackMute,        // MIDI: mute the selected track (again: unmute)
  TrackSolo,        // MIDI: solo the selected track
  TrackOctaveDown,  // MIDI: transpose the selected track an octave down
  TrackOctaveUp,    // MIDI: ... up
  OpenInstrument,   // MIDI: the selected track's instrument window
  MixNext,          // faders: the next mix (Main L/R, then the aux mixes in use)
  MixPrev,
  MainMute,         // the interface's main mute
  Dim,              // the interface's dim
  ClearSolos,       // no channel or track soloed
  ViewNext,         // the mixer's next scene (ids "view.next/prev" kept for saved shortcuts)
  ViewPrev,
  DeviceNext,       // show the next device
  ToggleTrackPanel, // window: the track settings panel (left)
  ToggleRack,       // window: the instruments rack (right)
  ToggleKeyboard,   // window: the keyboard with the key ranges (bottom)
  FullScreen,
  CloseWindow,      // to the menu bar (or quit, as the window's close button)
  TransportPlay,    // the recorder: play; when playing, pause (stop where it is)
  TransportRecord,  // record on the tracks marked Record
  TransportArmed,   // ARMED on/off: keep the last seconds of every MIDI track
  TransportStop,    // stop; when stopped: back to the start
  TransportHome,    // back to the start
  TransportRewind,  // wind back
  TransportForward, // wind forward
  TransportToStart,  // to the song's start
  TransportToEnd,    // to the song's end (its last note)
  TransportPrevMarker,  // to the marker before (the start counts as one)
  TransportNextMarker,  // to the next marker
  TransportPunch,   // punch in / out (one footswitch)
  TransportPunchIn,
  TransportPunchOut,
  TransportMarkerLeft,   // the left marker at the playhead
  TransportMarkerRight,  // the right marker at the playhead
  TransportLoop,         // loop between the markers on/off
  TransportGotoLeft,     // the playhead to the left marker
  TransportGotoRight,
  TransportClick,        // the click (metronome) on/off
  TransportTapTempo,     // tap tempo: the tempo where the playhead is
  TransportUndo,         // undo the last take or edit
  TransportTimeBase,     // the reel in seconds (free) or in bars and beats
  ShowMixer,             // the mixer, its faders on Main L/R
  ShowAux,               // the mixer, its faders on the aux mix (the last one shown)
  ShowMidi,              // the MIDI view
  ShowRecorder,          // the recorder
  ControllerHelp,        // the help: press a control, see what it does
};

struct CommandInfo {
  Command command;
  std::string_view id;          // stable id used in layout.json "shortcuts"
  std::string_view label;       // shown in the shortcuts window
  // Key name (ImGui's: "PageUp", "Period"), after the modifiers it needs: "Cmd+", "Ctrl+",
  // "Opt+", "Shift+" (in that order). Empty = unbound. Cubase's own keys where it has one.
  // Off the Mac, Cmd is Ctrl and Opt is Alt; the Mac's Ctrl has no key there.
  std::string_view defaultKey;
  std::string_view description = {};  // one or two sentences: what it does (the controller help)
};

// Full screen: each system's own key for it.
#if defined(__APPLE__)
inline constexpr std::string_view kFullScreenKey = "Cmd+Ctrl+F";
#else
inline constexpr std::string_view kFullScreenKey = "F11";
#endif

inline constexpr std::array kCommands{
    CommandInfo{Command::ToggleMainAux, "faders.toggle", "Faders: Main L/R or the last aux mix", "G", "The faders switch between the main mix (Main L/R) and the aux mix shown last."},
    CommandInfo{Command::ToggleView, "view.toggle", "Mixer or MIDI view", "F3", "Switches the window between the mixer and the MIDI view."},  // Cubase: MixConsole
    CommandInfo{Command::MidiPanic, "midi.panic", "Panic: all notes and sound off", "Cmd+Period", "Stops every note and sound on the MIDI tracks' outputs: for a note that hangs."},
    // Page Up/Down: what page-turner pedals (AirTurn and the like) send.
    CommandInfo{Command::PerformancePrev, "performance.prev", "Previous performance", "PageUp", "Loads the performance before this one in the setlist."},
    CommandInfo{Command::PerformanceNext, "performance.next", "Next performance", "PageDown", "Loads the next performance in the setlist."},
    CommandInfo{Command::PerformanceSave, "performance.save", "Save the changes to the current performance", "", "Stores what you changed (sounds, levels, splits) in the performance that is loaded."},
    CommandInfo{Command::Save, "view.save", "Save: the scene, the performance or the reel", "Cmd+S", "Saves what the view shows: in the mixer the scene that is loaded (on the interface), in the MIDI view the performance, in the recorder the reel."},
    CommandInfo{Command::TrackPrev, "track.prev", "Select the previous track", "UpArrow", "Selects the track above the selected one (MIDI view, recorder); in the mixer the channel to the left."},  // as in Cubase
    CommandInfo{Command::TrackNext, "track.next", "Select the next track", "DownArrow", "Selects the track below the selected one (MIDI view, recorder); in the mixer the channel to the right."},
    CommandInfo{Command::PlayModeToggle, "playmode.toggle", "Play all tracks, or only the selected one", "P", "The keyboard plays every track, or only the selected one."},
    CommandInfo{Command::TrackMute, "track.mute", "Mute the selected track", "M", "Mutes the selected MIDI track; again: unmutes it."},
    CommandInfo{Command::TrackSolo, "track.solo", "Solo the selected track", "S", "Only the selected MIDI track plays; again: all of them."},
    CommandInfo{Command::TrackOctaveDown, "track.octave.down", "Selected track an octave down", "Minus", "Transposes the selected MIDI track an octave down."},
    CommandInfo{Command::TrackOctaveUp, "track.octave.up", "Selected track an octave up", "Equal", "Transposes the selected MIDI track an octave up."},
    CommandInfo{Command::OpenInstrument, "track.instrument", "Open the selected track's instrument window", "E", "Opens the window of the selected track's software instrument."},
    CommandInfo{Command::MixNext, "faders.next", "Faders: the next mix", "RightBracket", "The faders move on to the next mix: Main L/R, then each aux mix in use."},
    CommandInfo{Command::MixPrev, "faders.prev", "Faders: the previous mix", "LeftBracket", "The faders go back to the previous mix."},
    CommandInfo{Command::MainMute, "main.mute", "Main mute (the interface's)", "", "Mutes the interface's main outputs; again: on."},
    CommandInfo{Command::Dim, "main.dim", "Dim (the interface's)", "", "Turns the interface's main outputs down (dim); again: back up."},
    CommandInfo{Command::ClearSolos, "solo.clear", "Clear all solos", "Opt+S", "Takes the solo off every channel and track."},
    CommandInfo{Command::ViewNext, "view.next", "Recall the next scene", "Opt+RightBracket", "Recalls the interface's next scene: its mix and the channels it shows."},
    CommandInfo{Command::ViewPrev, "view.prev", "Recall the previous scene", "Opt+LeftBracket", "Recalls the interface's previous scene: its mix and the channels it shows."},
    CommandInfo{Command::DeviceNext, "device.next", "Show the next device", "", "Shows the next audio device in the window."},
    CommandInfo{Command::ToggleTrackPanel, "panel.track", "Track panel (left)", "Cmd+Opt+L", "Shows or hides the track settings panel on the left."},    // Cubase: left zone
    CommandInfo{Command::ToggleRack, "panel.rack", "Instruments rack (right)", "Cmd+Opt+R", "Shows or hides the software instruments on the right."},     // Cubase: right zone
    CommandInfo{Command::ToggleKeyboard, "panel.keyboard", "Keyboard with key ranges", "Cmd+Opt+E", "Shows or hides the keyboard with the tracks' key ranges at the bottom."},  // Cubase: lower zone
    CommandInfo{Command::FullScreen, "window.fullscreen", "Full screen", kFullScreenKey, "The window fills the screen; again: back."},
    CommandInfo{Command::CloseWindow, "window.close", "Close the window", "Cmd+W", "Closes the window; Tormix stays in the menu bar."},
    CommandInfo{Command::TransportPlay, "transport.play", "Recorder: play / pause", "Space", "Plays the recorder from the playhead; while it plays: stops where it is."},
    CommandInfo{Command::TransportRecord, "transport.record", "Recorder: record", "R", "Records on the tracks marked Record, from the playhead."},
    CommandInfo{Command::TransportArmed, "transport.armed", "Recorder: ARMED (keep the last seconds)", "Shift+R", "Keeps the last seconds of what you play, so Record can start back in time."},
    CommandInfo{Command::TransportStop, "transport.stop", "Recorder: stop (stopped: back to the start)", "", "Stops the recorder; when it is stopped already: back to the start."},
    CommandInfo{Command::TransportHome, "transport.home", "Recorder: back to the start", "Home", "Moves the recorder's playhead to the start."},
    CommandInfo{Command::TransportRewind, "transport.rewind", "Recorder: wind back", "Comma", "Winds the recorder's playhead back."},  // Cubase: numpad -
    CommandInfo{Command::TransportForward, "transport.forward", "Recorder: wind forward", "Period", "Winds the recorder's playhead forward."},
    CommandInfo{Command::TransportToStart, "transport.tostart", "Recorder: to the song's start", "Shift+Comma", "Moves the playhead to the start."},
    CommandInfo{Command::TransportToEnd, "transport.toend", "Recorder: to the song's end", "Shift+Period", "Moves the playhead to where the last note ends."},
    CommandInfo{Command::TransportPrevMarker, "transport.marker.prev", "Recorder: previous marker", "Opt+Comma", "Moves the playhead to the marker before it (the left and right markers, tempo changes); at the first: the start."},
    CommandInfo{Command::TransportNextMarker, "transport.marker.next", "Recorder: next marker", "Opt+Period", "Moves the playhead to the next marker; it stays at the last one."},
    CommandInfo{Command::TransportPunch, "transport.punch", "Recorder: punch in / out", "", "Punches in to record while the tape plays; again: punches out."},
    CommandInfo{Command::TransportPunchIn, "transport.punchin", "Recorder: punch in", "", "Starts recording on the marked tracks while the tape plays."},
    CommandInfo{Command::TransportPunchOut, "transport.punchout", "Recorder: punch out", "", "Stops recording; the tape plays on."},
    CommandInfo{Command::TransportMarkerLeft, "transport.marker.left", "Recorder: left marker here", "I", "Puts the left marker where the playhead is."},
    CommandInfo{Command::TransportMarkerRight, "transport.marker.right", "Recorder: right marker here", "O", "Puts the right marker where the playhead is."},
    CommandInfo{Command::TransportLoop, "transport.loop", "Recorder: loop between the markers", "L", "The recorder plays (and records) round and round between the markers."},
    CommandInfo{Command::TransportGotoLeft, "transport.goto.left", "Recorder: to the left marker", "Shift+I", "Moves the playhead to the left marker."},
    CommandInfo{Command::TransportGotoRight, "transport.goto.right", "Recorder: to the right marker", "Shift+O", "Moves the playhead to the right marker."},
    CommandInfo{Command::TransportClick, "transport.click", "Recorder: click (metronome) on/off", "K", "Turns the click (metronome) on or off."},
    CommandInfo{Command::TransportTapTempo, "transport.tap", "Recorder: tap tempo", "T", "Tap it in time: sets the tempo where the playhead is."},
    CommandInfo{Command::TransportUndo, "transport.undo", "Recorder: undo the last take or edit", "", "Takes back the last recording or edit in the recorder."},  // Cmd+Z in the recorder
    CommandInfo{Command::TransportTimeBase, "transport.timebase", "Recorder: free (seconds) or bars and beats", "", "The recorder counts in seconds, or in bars and beats."},
    CommandInfo{Command::ShowMixer, "view.mixer", "Show the mixer (Main L/R)", "", "Shows the mixer, its faders on the main mix (Main L/R)."},
    CommandInfo{Command::ShowAux, "view.aux", "Show the mixer on the aux mix", "", "Shows the mixer, its faders on the aux mix shown last."},
    CommandInfo{Command::ShowMidi, "view.midi", "Show the MIDI view", "", "Shows the MIDI view: tracks, sounds and performances."},
    CommandInfo{Command::ShowRecorder, "view.recorder", "Show the recorder", "", "Shows the recorder."},
    CommandInfo{Command::ControllerHelp, "help.controls", "What does a button do?", "Cmd+Shift+Slash",
                "Opens the help: press any button, key or pedal to see what it does."},
};

// The command's entry; nullptr for an id that isn't one.
constexpr const CommandInfo* commandInfo(Command c) {
  for (const auto& i : kCommands)
    if (i.command == c) return &i;
  return nullptr;
}
constexpr const CommandInfo* commandInfo(std::string_view id) {
  for (const auto& i : kCommands)
    if (i.id == id) return &i;
  return nullptr;
}

}  // namespace tormix::surface
