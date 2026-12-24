// The recorder view's export window and what it starts: the export itself is
// tape_export.hpp's; here the choices (kind, format, loudness, where) and running it.
#include "recorder_view.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <format>
#include <future>

#include "tormix/platform/clock.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/version.hpp"
#include "recorder_view_parts.hpp"
#include "theme.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

using namespace recorder_ui;

std::filesystem::path RecorderView::exportFolder() const {
  std::error_code ec;
  if (!exportDir_.empty() && std::filesystem::is_directory(exportDir_, ec)) return exportDir_;
  const auto home = tormix::platform::homeDir();
  return !home.empty() ? home / "Music" : reelFolder();
}

std::filesystem::path RecorderView::chooseExport(const std::string& title, const std::string& name, const std::string& extension) {
  const std::filesystem::path chosen = chooseSaveLocation(title, exportFolder().string(), name, extension);
  if (chosen.empty()) return {};
  exportDir_ = chosen.parent_path();
  saveSettings();
  return chosen;
}

// ---------- the export window ----------

namespace {

struct FormatChoice {
  audio::Encoding enc;
  const char* caption;
};
const FormatChoice kFormatChoices[] = {
    {{.format = audio::Format::Wav24}, "studio quality, opens anywhere"},
    {{.format = audio::Format::WavFloat}, "keeps peaks over 0 dB"},
    {{.format = audio::Format::Wav16}, "CD quality"},
    {{.format = audio::Format::Flac24}, "lossless, about half the size"},
    {{.format = audio::Format::Flac16}, "lossless, CD quality"},
    {{.format = audio::Format::Mp3, .mp3Kbps = 320}, "small, plays everywhere"},
    {{.format = audio::Format::Mp3, .mp3Kbps = 192}, "smaller"},
    {{.format = audio::Format::Ogg, .oggQuality = 8}, "small, open format"},
    {{.format = audio::Format::Ogg, .oggQuality = 5}, "smaller"},
};

bool sameEncoding(const audio::Encoding& a, const audio::Encoding& b) {
  return a.format == b.format && (a.format != audio::Format::Mp3 || a.mp3Kbps == b.mp3Kbps) &&
         (a.format != audio::Format::Ogg || a.oggQuality == b.oggQuality);
}

constexpr float kNameWidth = 130.0f;  // a track's name in the master's list

// A row of chips: an icon and a count; the tooltip says the rest.
struct Chips {
  int n = 0;  // their ids: the text alone repeats ("1", "1")
  void operator()(ui::Icon icon, const std::string& text, const char* tip, ImU32 color = 0) {
    const float h = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float w = h + ImGui::CalcTextSize(text.c_str()).x + 6.0f;
    ImGui::InvisibleButton(std::format("##chip{}", n++).c_str(), ImVec2(w, h));
    auto* dl = ImGui::GetWindowDrawList();
    ui::drawIcon(dl, icon, ImVec2(at.x + h * 0.5f, at.y + h * 0.5f), h * 0.7f, color ? color : ImGui::GetColorU32(ImGuiCol_Text));
    dl->AddText(ImVec2(at.x + h + 2.0f, at.y + (h - ImGui::GetTextLineHeight()) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text),
                text.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    ImGui::SameLine(0, 14);
  }
};

}  // namespace

std::filesystem::path RecorderView::exportTarget() const {
  // What the user chose for this kind, else in the last folder, numbered past what is there.
  if (!exportChosen_.empty()) return exportChosen_;
  return tape_export::numberedTarget(exportFolder(), reelName_, exportKind_, encoding_);
}

// The first column's width, and the fields' beside it. The master lists its tracks (toggle,
// icon, name) before the fields: a wider first column.
float RecorderView::labelWidth() const {
  return exportKind_ == ExportKind::Master ? 2 * ImGui::GetFrameHeight() + 10 + kNameWidth : 96.0f;
}
float RecorderView::fieldWidth() const { return exportKind_ == ExportKind::Master ? 280.0f : 300.0f; }

// The kinds of export: a tile each.
void RecorderView::exportKinds() {
  const float tile = 92.0f;
  struct Kind {
    ExportKind kind;
    ui::Icon icon;
    const char* title;
    const char* tip;
  };
  const Kind kinds[] = {
      {ExportKind::Midi, ui::Icon::Midi, "MIDI file", "Every MIDI track in one MIDI file, for Cubase or any other program"},
      {ExportKind::Master, ui::Icon::Speaker, "Master",
       "Everything mixed to one stereo file.\n"
       "Audio tracks: their recordings, as recorded.\n"
       "MIDI tracks: their notes played again (software instruments rendered fast,\n"
       "hardware recorded where it comes back, in real time). An audio track recorded\n"
       "from a device that is replayed is left out: it would sound twice."},
      {ExportKind::Mix, ui::Icon::Fader, "Mix", "The audio tracks mixed to one stereo file, as you hear them"},
      {ExportKind::Stems, ui::Icon::AllTracks, "Stems", "A folder with one file per audio track, all lined up from 0:00"},
      {ExportKind::Project, ui::Icon::Tape, "Cubase",
       "The whole reel as a project (DAWproject): MIDI and audio tracks lined up,\n"
       "with names, colours, volume, pan and mute.\n"
       "Cubase 14: File > Import > DAWproject. Also Studio One and Bitwig."},
  };
  for (std::size_t i = 0; i < std::size(kinds); ++i) {
    if (i) ImGui::SameLine(0, 10);
    if (ui::iconTile(std::format("##kind{}", i).c_str(), kinds[i].icon, kinds[i].title, exportKind_ == kinds[i].kind, tile) &&
        exportKind_ != kinds[i].kind) {
      exportKind_ = kinds[i].kind;
      exportChosen_.clear();
      exportResult_.clear();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kinds[i].tip);
  }
}

bool RecorderView::inMaster(const MasterRow& r) const { return !r.muted && r.replayed.empty() && !masterOut_.contains(r.id); }

// What you get, as chips; why nothing can be exported, when that is so.
std::string RecorderView::exportSummary(const std::vector<MasterRow>& rows) {
  int midiTracks = 0, audioTracks = 0, mutedAudio = 0;
  for (const auto& tt : tape_) {
    if (!tt.audio && !tt.mute && !tt.events.empty()) ++midiTracks;
    if (tt.audio && !tt.takes.empty()) {
      ++audioTracks;
      if (tt.mute) ++mutedAudio;
    }
  }
  const int audible = audioTracks - mutedAudio;
  const int midiAll = static_cast<int>(std::ranges::count_if(tape_, [](const midi::TapeTrack& t) { return !t.audio && !t.events.empty(); }));
  Chips chips;
  auto plural = [](int n, const char* one, const char* many) { return std::format("{} {}", n, n == 1 ? one : many); };
  std::string problem;
  switch (exportKind_) {
    case ExportKind::Midi:
      if (midiTracks > 0) chips(ui::Icon::Midi, plural(midiTracks, "track", "tracks"), "MIDI tracks, one track each with its name.\nMuted ones are left out.");
      else problem = "No MIDI track plays anything";
      break;
    case ExportKind::Mix:
      if (audible > 0) {
        chips(ui::Icon::Wave, plural(audible, "audio track", "audio tracks"), "With their faders, pan and the master.\nWithout the MIDI tracks: Master has them.");
        chips(ui::Icon::Forward, "fast", "Faster than real time");
      } else {
        problem = "No audio track holds a recording that plays";
      }
      break;
    case ExportKind::Master: {
      // The tracks are listed below; here only how long it takes.
      if (std::ranges::none_of(rows, [this](const MasterRow& r) { return inMaster(r); })) {
        problem = rows.empty() ? "Nothing plays on this reel" : "Every track is off";
        break;
      }
      if (std::ranges::any_of(rows, [&](const MasterRow& r) { return inMaster(r) && r.kind == MasterRow::Kind::Hardware; }))
        chips(ui::Icon::Record, std::format("real time {}", clock(length_ + 1, false)),
             "Hardware is on: the tape plays from 0:00 while it is recorded\nwhere it comes back. Cancel or Stop ends it.", theme::kStateRecord);
      else
        chips(ui::Icon::Forward, "fast", "Faster than real time: no hardware is on");
      break;
    }
    case ExportKind::Project:
      if (midiAll + audioTracks > 0) {
        if (midiAll > 0) chips(ui::Icon::Midi, std::to_string(midiAll), "MIDI tracks");
        if (audioTracks > 0) chips(ui::Icon::Wave, std::to_string(audioTracks), "Audio tracks");
        chips(ui::Icon::Metronome, std::format("{:g} {}/{}", tempo_.bpm, tempo_.beats, tempo_.unit), "The tempo map goes along");
      } else {
        problem = "Nothing on this reel yet";
      }
      break;
    case ExportKind::Stems:
      if (audioTracks > 0) chips(ui::Icon::AllTracks, plural(audioTracks, "file", "files"), "One per audio track, as recorded (no fader or pan),\nall from 0:00");
      else problem = "No audio track holds a recording";
      break;
  }
  return problem;
}

// In the master or not: dark either way, the logo's colour when in, dimmed when out. Returns
// what it showed.
bool RecorderView::masterToggle(const MasterRow& row) {
  const bool on = inMaster(row);
  const float h = ImGui::GetFrameHeight();
  const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + h, p0.y + h);
  const bool fixed = row.muted || !row.replayed.empty();  // not the user's to turn on here
  ImGui::BeginDisabled(fixed);
  if (ImGui::InvisibleButton("##on", ImVec2(h, h))) {
    if (on) masterOut_.insert(row.id);
    else masterOut_.erase(row.id);
  }
  ImGui::EndDisabled();
  auto* dl = ImGui::GetWindowDrawList();
  const bool hover = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  dl->AddRectFilled(p0, p1, hover && !fixed ? theme::kControlButtonHover : theme::kControlButton, theme::kRadiusFrame);
  ui::drawIcon(dl, ui::Icon::Power, ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f), h * 0.7f,
               on ? theme::kBrandElectric : theme::kTextMuted);
  if (hover)
    ImGui::SetTooltip("%s", row.muted              ? "Muted on the tape: not in the master"
                            : !row.replayed.empty() ? "Left out: its MIDI track plays the device again into this channel"
                            : on                    ? "In the master. Click: leave it out"
                                                    : "Left out. Click: put it in");
  return on;
}

// Where a hardware instrument comes back: the mixer channel it is recorded on.
void RecorderView::masterReturn(const MasterRow& row, bool on, const std::vector<AudioChoice>& choices) {
  const auto r = midiSide.deviceReturn(row.port);
  const auto it = std::ranges::find(choices, r.channel, &AudioChoice::id);
  const std::string shown = r.channel.empty()       ? std::format("{}  ·  replayed, comes back on ...", row.caption)
                            : it != choices.end() ? std::format("{}  ·  replayed into {}", row.caption, it->source)
                                                  : std::format("{}  ·  replayed into {}", row.caption, r.input);
  ImGui::BeginDisabled(!on);
  if (ui::dropButton("##ret", shown, fieldWidth())) ImGui::OpenPopup("##retlist");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", it != choices.end() ? std::format("Its notes are played to the {} again and recorded on {} ({})", row.caption, it->name, it->source).c_str()
                                               : std::format("The mixer channel the {} comes back on: recorded there", row.caption).c_str());
  if (ImGui::BeginPopup("##retlist")) {
    for (std::size_t c = 0; c < choices.size(); ++c)
      if (ui::dropItem(std::format("##rc{}", c).c_str(), choices[c].name, choices[c].source, choices[c].id == r.channel)) {
        midiSide.setDeviceReturn(row.port, {choices[c].id, choices[c].source});
        ImGui::CloseCurrentPopup();
      }
    if (choices.empty()) ImGui::TextDisabled("The mixer shows no channels");
    ImGui::EndPopup();
  }
  ImGui::EndDisabled();
}

// What happens to a track in the master.
void RecorderView::masterCaption(const MasterRow& row, bool on, const std::vector<AudioChoice>& choices) {
  if (!row.replayed.empty() && !row.muted) {
    // The device's MIDI track is replayed into this channel: this recording would sound twice.
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s",
                       std::format("{}  ·  left out: the {} is replayed", row.caption, row.replayed).c_str());
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", std::format("The {}'s MIDI track is played again and recorded on this channel,\n"
                                          "so this recording is not used. Turn that track off above to use it instead.",
                                          row.replayed)
                                  .c_str());
  } else if (row.muted) {
    // Said, not only greyed: a muted track is easy to miss, and the export leaves it out.
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s",
                       std::format("{}  ·  muted on the tape: left out", row.caption).c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Unmute it in the recorder (its M button) to put it in the master");
  } else if (row.kind != MasterRow::Kind::Hardware) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kTextMuted), "%s",
                       row.kind == MasterRow::Kind::Soft ? std::format("{}  ·  replayed, rendered", row.caption).c_str()
                                                                         : std::format("{}  ·  as recorded", row.caption).c_str());
  } else if (midiSide.deviceReturn) {
    masterReturn(row, on, choices);
  }
}

void RecorderView::exportMasterRow(const MasterRow& row, const std::vector<AudioChoice>& choices) {
  const bool on = masterToggle(row);
  const float h = ImGui::GetFrameHeight();
  auto* dl = ImGui::GetWindowDrawList();
  // What it is: an icon and the track's name.
  ImGui::SameLine(0, 4);
  const ImVec2 ic = ImGui::GetCursorScreenPos();
  const auto icon = row.kind == MasterRow::Kind::Audio ? ui::Icon::Wave : row.kind == MasterRow::Kind::Soft ? ui::Icon::Rack : ui::Icon::Keyboard;
  const ImU32 text = on ? ImGui::GetColorU32(ImGuiCol_Text) : theme::kTextMuted;
  ImGui::Dummy(ImVec2(h, h));
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", row.kind == MasterRow::Kind::Audio
                                ? "Audio track: its recording as it is, with its fader and pan"
                            : row.kind == MasterRow::Kind::Soft
                                ? "MIDI track on a software instrument: its notes played again, rendered faster than real time"
                                : "MIDI track on hardware: its notes played again and recorded where it comes back, in real time.\n"
                                  "An audio track recorded from that channel earlier is left out.");
  ui::drawIcon(dl, icon, ImVec2(ic.x + h * 0.5f, ic.y + h * 0.5f), h * 0.65f, text);
  ImGui::SameLine(0, 6);
  ImGui::AlignTextToFramePadding();
  const ImVec2 np = ImGui::GetCursorScreenPos();
  ImGui::PushClipRect(np, ImVec2(np.x + kNameWidth - 6, np.y + h), true);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(text), "%s", row.name.c_str());
  ImGui::PopClipRect();
  ImGui::SameLine(labelWidth());
  masterCaption(row, on, choices);
}

// The master's tracks: each on or off, with what it is; hardware with where it comes back.
void RecorderView::exportMasterRows(const std::vector<MasterRow>& rows) {
  const auto choices = audioChoices ? audioChoices() : std::vector<AudioChoice>{};
  const float h = ImGui::GetFrameHeight();
  const float listH = std::min<float>(static_cast<float>(rows.size()), 8.0f) * (h + ImGui::GetStyle().ItemSpacing.y);
  ImGui::BeginChild("##masterrows", ImVec2(0, listH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    ImGui::PushID(static_cast<int>(i));
    exportMasterRow(rows[i], choices);
    ImGui::PopID();
  }
  ImGui::EndChild();
  ImGui::Spacing();
}

void RecorderView::exportFormat() {
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Format");
  ImGui::SameLine(labelWidth());
  if (ui::dropButton("##fmt", audio::formatName(encoding_), fieldWidth())) ImGui::OpenPopup("##fmtlist");
  if (ImGui::BeginPopup("##fmtlist")) {
    for (std::size_t i = 0; i < std::size(kFormatChoices); ++i) {
      const auto& c = kFormatChoices[i];
      if (ui::dropItem(std::format("##f{}", i).c_str(), audio::formatName(c.enc), c.caption, sameEncoding(c.enc, encoding_))) {
        encoding_ = c.enc;
        saveSettings();
        if (!exportChosen_.empty() && (exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master))
          exportChosen_.replace_extension(audio::extension(encoding_.format));
        ImGui::CloseCurrentPopup();
      }
    }
    ImGui::EndPopup();
  }
}

// Loudness (one stereo file): as mixed, or to a target with a true-peak limit.
void RecorderView::exportLoudness() {
  // An icon toggle (to a target, or as mixed) and a ruler with the target as a pin.
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Loudness");
  ImGui::SameLine(labelWidth());
  ImGui::BeginGroup();
  const bool on = loudness_ != Loudness::AsMixed;
  const float h = loudnessRulerHeight();
  const float ruleW = std::min(560.0f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 8.0f);
  {
    // Dark either way: on, the icon in the brand's colours; off, dimmed.
    const float sz = ImGui::GetFrameHeight();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (h - sz) * 0.5f - 5.0f);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##loudon", ImVec2(sz, sz))) {
      setLoudnessTarget(on ? std::nullopt : std::optional<double>(lastLufs_));
      saveSettings();
    }
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, ImVec2(a.x + sz, a.y + sz), ImGui::IsItemHovered() ? theme::kControlHover : theme::kControl, theme::kRadiusFrame);
    const ImVec2 c(a.x + sz * 0.5f, a.y + sz * 0.5f);
    if (on) ui::drawIcon(dl, ui::Icon::Calibrate, c, sz * 0.9f, theme::kBrandElectric, theme::kBrandSpark);
    else ui::drawIcon(dl, ui::Icon::Calibrate, c, sz * 0.9f, theme::kTextMuted, theme::kTextMuted);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(on ? "To a loudness target: the whole file is turned up or down to it, and a limiter\n"
                             "keeps peaks under -1 dBTP only where they would go over. Click: as mixed"
                           : "As mixed: the file is left as it is. Click: to a loudness target");
  }
  ImGui::SameLine(0, 8.0f);
  double lufs = lastLufs_;
  const auto r = loudnessRuler("##loudruler", lufs, on, ruleW);
  if (r.changed) setLoudnessTarget(lufs);
  if (r.released) saveSettings();
  ImGui::EndGroup();
}

void RecorderView::exportWhere(const std::filesystem::path& target) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Save to");
  ImGui::SameLine(labelWidth());
  if (ui::iconSegment("##where", ui::Icon::File, false, theme::kControlOn, ui::Seg::Only)) {
    const std::string ext = tape_export::extension(exportKind_, encoding_);
    if (auto p = chooseExport(exportKind_ == ExportKind::Stems ? "A folder for the stems" : "Export to", target.filename().string(), ext);
        !p.empty())
      exportChosen_ = p;
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose where it goes and its name");
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tormix::platform::tildePath(target).c_str());
}

void RecorderView::exportStatus(bool busy) const {
  if (busy) {
    ImGui::TextDisabled("%s", status_.c_str());
  } else if (!exportResult_.empty()) {
    ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
    const bool bad = exportResult_.starts_with("Export:") || exportResult_.starts_with("Cannot") || exportResult_.find("CLIPPED") != std::string::npos || exportResult_.find("SILENT") != std::string::npos;
    if (bad) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", exportResult_.c_str());
    else ImGui::TextUnformatted(exportResult_.c_str());
    ImGui::PopTextWrapPos();
  }
}

void RecorderView::startExport(const std::filesystem::path& target) {
  exportResult_.clear();
  std::error_code ec;
  std::filesystem::create_directories(target.parent_path(), ec);
  if (exportKind_ == ExportKind::Midi) exportMidi(target);
  else if (exportKind_ == ExportKind::Project) exportProject(target);
  else if (exportKind_ == ExportKind::Master) exportMaster(encoding_, target);
  else exportAudio(exportKind_ == ExportKind::Stems, encoding_, target);
  exportChosen_.clear();  // the next one gets a new name
}

void RecorderView::drawExportWindow() {
  if (showExport_) {
    showExport_ = false;
    exportResult_.clear();
    exportChosen_.clear();
    ImGui::OpenPopup("###exportwin");
  }
  ImGui::SetNextWindowSizeConstraints(ImVec2(520, 0), ImVec2(520, FLT_MAX));  // as tall as what it holds
  const auto title = std::format("Export \"{}\"  ·  {}###exportwin", reelName_, clock(length_));
  if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) return;
  const bool busy = exporting_.valid() || livePass_.active();
  ImGui::Spacing();
  ImGui::BeginDisabled(busy);
  exportKinds();
  ImGui::EndDisabled();
  ImGui::Spacing();

  const auto rows = exportKind_ == ExportKind::Master ? masterRows() : std::vector<MasterRow>{};
  const std::string problem = exportSummary(rows);
  const bool possible = problem.empty();
  if (!problem.empty()) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s", problem.c_str());
  } else {
    ImGui::NewLine();
  }
  ImGui::Spacing();

  const bool stereo = exportKind_ == ExportKind::Mix || exportKind_ == ExportKind::Master;  // one stereo file
  ImGui::BeginDisabled(busy);
  if (exportKind_ == ExportKind::Master && !rows.empty()) exportMasterRows(rows);
  if (stereo || exportKind_ == ExportKind::Stems) exportFormat();
  if (stereo) exportLoudness();
  const auto target = exportTarget();
  exportWhere(target);
  ImGui::EndDisabled();

  ImGui::Spacing();
  ImGui::Separator();
  exportStatus(busy);
  ImGui::BeginDisabled(busy || !possible);
  if (ImGui::Button("Export", ImVec2(100, 0)) || (!busy && possible && ImGui::IsKeyPressed(ImGuiKey_Enter))) {
    startExport(target);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button(exportResult_.empty() ? "Cancel" : "Close", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    if (livePass_.phase() == tape_export::LivePass::Phase::Waiting || livePass_.phase() == tape_export::LivePass::Phase::Running)
      cancelLivePass("Export cancelled");
    else
      ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void RecorderView::setLoudnessTarget(std::optional<double> lufs) {
  if (!lufs) {
    loudness_ = Loudness::AsMixed;
    return;
  }
  lastLufs_ = std::clamp(std::round(*lufs), kLufsMin, kLufsMax);
  loudness_ = lastLufs_ == -14.0 ? Loudness::Streaming : lastLufs_ == -16.0 ? Loudness::AppleMusic : Loudness::Own;
  ownLufs_ = lastLufs_;
}

namespace {

// What a target suits, for the ruler's caption.
const char* lufsUse(double lufs) {
  if (lufs == -14.0) return "Spotify, YouTube, Tidal";
  if (lufs == -16.0) return "Apple Music, podcasts";
  if (lufs > -12.0) return "loud: club, CD-like";
  if (lufs < -20.0) return "quiet: film, classical";
  return "your own";
}

}  // namespace

float RecorderView::loudnessRulerHeight() { return ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + 4.0f; }

RecorderView::RulerResult RecorderView::loudnessRuler(const char* id, double& lufs, bool on, float width) {
  RulerResult res;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = loudnessRulerHeight();
  ImGui::InvisibleButton(id, ImVec2(width, h));
  const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
  auto* dl = ImGui::GetWindowDrawList();
  // The scale fills the left part; what the target suits is written after it.
  const float capW = std::round(ImGui::CalcTextSize("-16 LUFS  Spotify, YouTube, Tidal").x * 0.62f);
  const float x0 = p.x + 6.0f, x1 = p.x + width - capW - 10.0f;
  const auto xOf = [&](double v) { return x0 + static_cast<float>((v - kLufsMin) / (kLufsMax - kLufsMin)) * (x1 - x0); };
  const auto valueAt = [&](float x) { return kLufsMin + (std::clamp(x, x0, x1) - x0) / (x1 - x0) * (kLufsMax - kLufsMin); };
  const float barY = p.y + 9.0f, barH = 6.0f;
  const float alpha = on ? 1.0f : 0.28f;
  auto fade = [&](ImU32 c) { return withAlpha(c, alpha); };
  // Quiet to loud: the brand's electric blue into its spark orange.
  dl->AddRectFilled(ImVec2(x0 - 1, barY - 1), ImVec2(x1 + 1, barY + barH + 1), theme::kSurfaceSlot, barH);
  dl->AddRectFilledMultiColor(ImVec2(x0 + 2, barY), ImVec2(x1 - 2, barY + barH), fade(theme::kBrandElectric), fade(theme::kBrandSpark),
                              fade(theme::kBrandSpark), fade(theme::kBrandElectric));
  dl->AddCircleFilled(ImVec2(x0 + 2, barY + barH * 0.5f), barH * 0.5f, fade(theme::kBrandElectric));
  dl->AddCircleFilled(ImVec2(x1 - 2, barY + barH * 0.5f), barH * 0.5f, fade(theme::kBrandSpark));
  // Scale: a tick every 2 LU, numbers at the ends and at the two common targets.
  const float ty = barY + barH + 3.0f;
  for (int v = static_cast<int>(kLufsMin); v <= static_cast<int>(kLufsMax); v += 2) {
    const bool common = v == -16 || v == -14;
    dl->AddLine(ImVec2(xOf(v), ty), ImVec2(xOf(v), ty + (common ? 5.0f : 3.0f)), fade(common ? theme::kText : theme::kTextMuted), 1.0f);
  }
  auto label = [&](double v, const char* text, ImU32 c) {
    const float w = ImGui::CalcTextSize(text).x * 0.8f;
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.8f, ImVec2(xOf(v) - w * 0.5f, ty + 6.0f), fade(c), text);
  };
  label(kLufsMin, "-24", theme::kTextMuted);
  label(-16, "-16", theme::kTextCaption);
  label(-14, "-14", theme::kTextCaption);
  label(kLufsMax, "-6", theme::kTextMuted);
  // The target: a pin over the bar, in the spark colour.
  const float px = xOf(lufs);
  if (on) {
    const ImU32 pin = active || hovered ? theme::kText : theme::kBrandSpark;
    dl->AddTriangleFilled(ImVec2(px - 6.0f, barY - 8.0f), ImVec2(px + 6.0f, barY - 8.0f), ImVec2(px, barY - 1.0f), pin);
    dl->AddLine(ImVec2(px, barY - 1.0f), ImVec2(px, barY + barH + 1.0f), pin, 2.0f);
  }
  // Caption: the value and what it suits; as mixed: says so.
  const float cy = p.y + (h - ImGui::GetTextLineHeight()) * 0.5f - 3.0f;
  if (on) {
    const std::string v = std::format("{:.0f} LUFS", lufs);
    dl->AddText(ImVec2(x1 + 14.0f, cy - 7.0f), theme::kText, v.c_str());
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.8f, ImVec2(x1 + 14.0f, cy + ImGui::GetTextLineHeight() - 6.0f),
                theme::kTextCaption, lufsUse(lufs));
  } else {
    dl->AddText(ImVec2(x1 + 14.0f, cy), theme::kTextCaption, "As mixed");
  }
  if (!on) {
    if (hovered) ImGui::SetTooltip("As mixed: turn the target on (the icon) to set one");
    return res;
  }
  // Drag or click: the pin follows (whole LUFS; -16 and -14 hold it a little); the wheel: 1 LU.
  if (active) {
    double v = std::round(valueAt(ImGui::GetIO().MousePos.x));
    for (double common : {-16.0, -14.0})
      if (std::abs(valueAt(ImGui::GetIO().MousePos.x) - common) < 0.7) v = common;
    if (v != lufs) lufs = v, res.changed = true;
  }
  if (ImGui::IsItemDeactivated()) res.released = true;
  if (hovered) {
    if (const float w = ImGui::GetIO().MouseWheel; w != 0.0f) {
      lufs = std::clamp(std::round(lufs + w), kLufsMin, kLufsMax);
      res.changed = res.released = true;
    }
    if (!active) ImGui::SetTooltip("The target: drag the pin or scroll. -14: Spotify, YouTube, Tidal; -16: Apple Music, podcasts");
  }
  return res;
}

std::optional<double> RecorderView::exportLufs() const {
  switch (loudness_) {
    case Loudness::Streaming: return -14.0;
    case Loudness::AppleMusic: return -16.0;
    case Loudness::Own: return ownLufs_;
    case Loudness::AsMixed: break;
  }
  return std::nullopt;
}

void RecorderView::startExport(std::function<tape_export::Result()> job) {
  exporting_ = std::async(std::launch::async, [job = std::move(job)] {
    auto r = job();
    if (!r.written.empty()) reveal(r.written);
    return std::move(r.status);
  });
}

void RecorderView::exportMidi(const std::filesystem::path& file) {
  if (!deck_ || reelName_.empty()) return;
  const auto tracks = tape_export::midiTracks(tape_, [this](const std::string& id) { return nameOf(id); });
  if (tracks.empty()) {
    status_ = "Nothing to export: no MIDI track plays anything";
    return;
  }
  const auto r = tape_export::writeMidi(tracks, tempo_, file);
  exportResult_ = status_ = r.status;
  if (!r.written.empty()) reveal(r.written);
}

void RecorderView::exportAudio(bool stems, const audio::Encoding& encoding, const std::filesystem::path& target) {
  if (!deck_ || reelName_.empty() || exporting_.valid()) return;
  saveNow();
  // What plays of each audio track, read from the tape now; rendered on another thread from
  // the files on disk.
  auto job = deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    return tape_export::mixJob(tape.tracks(), tape.masterDb(), stems);
  });
  if (job.tracks.empty()) {
    exportResult_ = status_ = job.midi ? "Nothing to export as a mix: the MIDI tracks play in Master"
                                       : "Nothing to export: no audio track holds a recording";
    return;
  }
  job.folder = reelFolder();
  job.target = target;
  job.encoding = encoding;
  job.lufs = exportLufs();
  status_ = stems ? "Exporting the stems..." : "Exporting the mix...";
  startExport([job = std::move(job)] { return tape_export::renderMix(job); });
}

std::vector<RecorderView::MasterRow> RecorderView::masterRows() const {
  std::vector<MasterRow> rows;
  const auto replayed = tape_export::replayedChannels(tape_, masterOut_, midiSide.sound, midiSide.deviceReturn);
  for (const auto& tt : tape_) {
    if (tt.audio) {
      if (tt.takes.empty()) continue;
      const auto by = replayed.find(tt.id);
      rows.push_back({tt.id, tt.name.empty() ? tt.source : tt.name, tt.source, MasterRow::Kind::Audio, tt.mute, {},
                      by != replayed.end() ? by->second : std::string{}});
      continue;
    }
    if (tt.events.empty() || !midiSide.sound) continue;
    const auto snd = midiSide.sound(tt.id);
    const auto ref = std::ranges::find(refs_, tt.id, &MidiTrackRef::id);
    const std::string where = ref != refs_.end() && !ref->output.empty() ? ref->output : snd.deviceName;
    if (!snd.instrument.empty()) rows.push_back({tt.id, nameOf(tt.id), where, MasterRow::Kind::Soft, tt.mute, {}, {}});
    else if (!snd.device.empty()) rows.push_back({tt.id, nameOf(tt.id), where, MasterRow::Kind::Hardware, tt.mute, snd.device, {}});
  }
  return rows;
}

void RecorderView::exportMaster(const audio::Encoding& encoding, const std::filesystem::path& target) {
  if (!deck_ || reelName_.empty() || exporting_.valid() || livePass_.active() || !midiSide.sound || !midiSide.loadOffline) return;
  saveNow();
  // What plays, read from the tape now: the audio tracks' pieces (as the mix), each MIDI track's
  // messages for the software instrument it plays, and the hardware devices the others play.
  auto plan = deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    return tape_export::planMaster(tape.tracks(), tape.masterDb(), masterOut_, midiSide.sound, midiSide.deviceReturn);
  });
  auto& job = plan.job;
  job.folder = reelFolder();
  job.target = target;
  job.encoding = encoding;
  job.lufs = exportLufs();
  job.instrumentsDb = midiSide.instrumentsDb ? midiSide.instrumentsDb() : 0.0;
  const bool live = !plan.hardware.empty();
  if (job.clips.empty() && plan.parts.empty() && !live) {
    exportResult_ = status_ = "Nothing to export: every track is off";
    return;
  }
  // Where the hardware comes back: every device needs its channel.
  tape_export::LiveInputs inputs;
  if (live) {
    if (!audio.setCapture || !midiSide.deviceReturn) return;
    auto in = tape_export::liveInputs(plan.hardware, midiSide.deviceReturn);
    if (!in) {
      exportResult_ = status_ = in.error();
      return;
    }
    inputs = std::move(*in);
  }
  // The instruments, loaded here (plug-ins load on the main thread) at the stream's rate.
  job.rate = midiSide.rate && midiSide.rate() > 0 ? midiSide.rate() : 48000;
  exportInstruments_.clear();
  for (auto& [id, list] : plan.parts) {
    auto inst = midiSide.loadOffline(id, job.rate);
    if (!inst) {
      exportResult_ = status_ = std::format("Export: {}", inst.error());
      exportInstruments_.clear();
      return;
    }
    job.players.emplace_back(inst->get(), std::move(list));
    exportInstruments_.push_back(std::move(*inst));
  }
  if (!live) {
    status_ = "Exporting the master...";
    startExport([job = std::move(job)]() mutable { return tape_export::renderMaster(std::move(job)); });
    return;
  }
  // The real-time pass: the inputs are set up now, the tape starts once they are ready.
  const double end = std::max({plan.hardwareEnd, job.end, 0.5});
  livePass_.begin(std::move(job), std::move(inputs.devices), end, platform::steadySeconds());
  audio.setCapture(std::move(inputs.capture));
  status_ = "Getting the inputs ready...";
}

tape_export::LivePass::Rig RecorderView::liveRig() {
  return {.edit = [this](const tape_export::LivePass::TapeEdit& f) { deck_->edit(f); },
          .sync =
              [this] {
                sync();
                return tape_export::LivePass::Transport{playhead_, playing_, recording_};
              },
          .side = audio};
}

void RecorderView::liveOutcome(tape_export::LivePass::Outcome o) {
  if (o.progress)
    status_ = std::format("Recording the hardware in real time: {} of {}", clock(o.progress->first), clock(o.progress->second));
  if (o.ended) {
    exportResult_ = status_ = o.status;
    exportInstruments_.clear();
  } else if (!o.status.empty()) {
    status_ = o.status;
  }
  if (o.render) startExport([job = std::move(*o.render)]() mutable { return tape_export::renderMaster(std::move(job)); });
}

void RecorderView::cancelLivePass(const std::string& why) {
  if (!livePass_.active()) return;
  liveOutcome(livePass_.cancel(liveRig(), why));
}

void RecorderView::updateLivePass() {
  if (!livePass_.active() || !deck_) return;
  liveOutcome(livePass_.update(liveRig(), platform::steadySeconds()));
}

void RecorderView::exportProject(const std::filesystem::path& file) {
  if (!deck_ || reelName_.empty() || exporting_.valid()) return;
  saveNow();
  std::vector<midi::TapeTrack> tracks;
  double masterDb = 0;
  midi::TapeTempo tempo;
  deck_->edit([&](midi::Tape& tape, double, std::vector<midi::TapeOut>&) {
    tracks = tape.tracks();
    masterDb = tape.masterDb();
    tempo = tape.tempo();
  });
  auto e = tape_export::projectExport(
      std::move(tracks), masterDb, tempo, reelName_, std::string(tormix::version()), [this](const std::string& id) { return nameOf(id); },
      [this](const std::string& id) {
        const auto it = std::ranges::find(refs_, id, &MidiTrackRef::id);
        return it != refs_.end() ? it->color : 0u;
      },
      reelFolder());
  status_ = "Exporting the project...";
  startExport([e = std::move(e), file] { return tape_export::writeProject(e, file); });
}

}  // namespace tormix::desktop
