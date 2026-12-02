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
  ViewNext,         // the next saved view (Show)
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
};

struct CommandInfo {
  Command command;
  std::string_view id;          // stable id used in layout.json "shortcuts"
  std::string_view label;       // shown in the shortcuts window
  // Key name (ImGui's: "PageUp", "Period"), after the modifiers it needs: "Cmd+", "Ctrl+",
  // "Opt+", "Shift+" (in that order). Empty = unbound. Cubase's own keys where it has one.
  std::string_view defaultKey;
};

inline constexpr std::array kCommands{
    CommandInfo{Command::ToggleMainAux, "faders.toggle", "Faders: Main L/R or the last aux mix", "G"},
    CommandInfo{Command::ToggleView, "view.toggle", "Mixer or MIDI view", "F3"},  // Cubase: MixConsole
    CommandInfo{Command::MidiPanic, "midi.panic", "Panic: all notes and sound off", "Cmd+Period"},
    // Page Up/Down: what page-turner pedals (AirTurn and the like) send.
    CommandInfo{Command::PerformancePrev, "performance.prev", "Previous performance", "PageUp"},
    CommandInfo{Command::PerformanceNext, "performance.next", "Next performance", "PageDown"},
    CommandInfo{Command::PerformanceSave, "performance.save", "Save the changes to the current performance", ""},
    CommandInfo{Command::TrackPrev, "track.prev", "Select the previous track", "UpArrow"},  // as in Cubase
    CommandInfo{Command::TrackNext, "track.next", "Select the next track", "DownArrow"},
    CommandInfo{Command::PlayModeToggle, "playmode.toggle", "Play all tracks, or only the selected one", "P"},
    CommandInfo{Command::TrackMute, "track.mute", "Mute the selected track", "M"},
    CommandInfo{Command::TrackSolo, "track.solo", "Solo the selected track", "S"},
    CommandInfo{Command::TrackOctaveDown, "track.octave.down", "Selected track an octave down", "Minus"},
    CommandInfo{Command::TrackOctaveUp, "track.octave.up", "Selected track an octave up", "Equal"},
    CommandInfo{Command::OpenInstrument, "track.instrument", "Open the selected track's instrument window", "E"},
    CommandInfo{Command::MixNext, "faders.next", "Faders: the next mix", "RightBracket"},
    CommandInfo{Command::MixPrev, "faders.prev", "Faders: the previous mix", "LeftBracket"},
    CommandInfo{Command::MainMute, "main.mute", "Main mute (the interface's)", ""},
    CommandInfo{Command::Dim, "main.dim", "Dim (the interface's)", ""},
    CommandInfo{Command::ClearSolos, "solo.clear", "Clear all solos", "Opt+S"},
    CommandInfo{Command::ViewNext, "view.next", "Show the next view", "Opt+RightBracket"},
    CommandInfo{Command::ViewPrev, "view.prev", "Show the previous view", "Opt+LeftBracket"},
    CommandInfo{Command::DeviceNext, "device.next", "Show the next device", ""},
    CommandInfo{Command::ToggleTrackPanel, "panel.track", "Track panel (left)", "Cmd+Opt+L"},    // Cubase: left zone
    CommandInfo{Command::ToggleRack, "panel.rack", "Instruments rack (right)", "Cmd+Opt+R"},     // Cubase: right zone
    CommandInfo{Command::ToggleKeyboard, "panel.keyboard", "Keyboard with key ranges", "Cmd+Opt+E"},  // Cubase: lower zone
    CommandInfo{Command::FullScreen, "window.fullscreen", "Full screen", "Cmd+Ctrl+F"},
    CommandInfo{Command::CloseWindow, "window.close", "Close the window", "Cmd+W"},
    CommandInfo{Command::TransportPlay, "transport.play", "Recorder: play / pause", "Space"},
    CommandInfo{Command::TransportRecord, "transport.record", "Recorder: record", "R"},
    CommandInfo{Command::TransportArmed, "transport.armed", "Recorder: ARMED (keep the last seconds)", "Shift+R"},
    CommandInfo{Command::TransportStop, "transport.stop", "Recorder: stop (stopped: back to the start)", ""},
    CommandInfo{Command::TransportHome, "transport.home", "Recorder: back to the start", "Home"},
    CommandInfo{Command::TransportRewind, "transport.rewind", "Recorder: wind back", "Comma"},  // Cubase: numpad -
    CommandInfo{Command::TransportForward, "transport.forward", "Recorder: wind forward", "Period"},
    CommandInfo{Command::TransportPunch, "transport.punch", "Recorder: punch in / out (a footswitch)", ""},
    CommandInfo{Command::TransportPunchIn, "transport.punchin", "Recorder: punch in", ""},
    CommandInfo{Command::TransportPunchOut, "transport.punchout", "Recorder: punch out", ""},
    CommandInfo{Command::TransportMarkerLeft, "transport.marker.left", "Recorder: left marker here", "I"},
    CommandInfo{Command::TransportMarkerRight, "transport.marker.right", "Recorder: right marker here", "O"},
    CommandInfo{Command::TransportLoop, "transport.loop", "Recorder: loop between the markers", "L"},
    CommandInfo{Command::TransportGotoLeft, "transport.goto.left", "Recorder: to the left marker", "Shift+I"},
    CommandInfo{Command::TransportGotoRight, "transport.goto.right", "Recorder: to the right marker", "Shift+O"},
    CommandInfo{Command::TransportClick, "transport.click", "Recorder: click (metronome) on/off", "K"},
    CommandInfo{Command::TransportTapTempo, "transport.tap", "Recorder: tap tempo", "T"},
    CommandInfo{Command::TransportUndo, "transport.undo", "Recorder: undo the last take or edit", ""},  // Cmd+Z in the recorder
    CommandInfo{Command::TransportTimeBase, "transport.timebase", "Recorder: free (seconds) or bars and beats", ""},
    CommandInfo{Command::ShowMixer, "view.mixer", "Show the mixer (Main L/R)", ""},
    CommandInfo{Command::ShowAux, "view.aux", "Show the mixer on the aux mix", ""},
    CommandInfo{Command::ShowMidi, "view.midi", "Show the MIDI view", ""},
    CommandInfo{Command::ShowRecorder, "view.recorder", "Show the recorder", ""},
};

}  // namespace tormix::surface
