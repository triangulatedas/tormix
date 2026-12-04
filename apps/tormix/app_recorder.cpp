// App: the mixer's side of the recorder: channels marked to record, their mix for the master export,
// where reels are kept, the MPC's screen in the recorder view.

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cfloat>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "tormix/audio/devices.hpp"
#include "tormix/backends/registry.hpp"
#include "tormix/mixer/taper.hpp"
#include "tormix/platform/clock.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/surface/help.hpp"
#include "tormix/surface/mackie.hpp"
#include "tormix/surface/stereo.hpp"
#include "app.hpp"
#include "app_parts.hpp"
#include "midi_view.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

std::string App::recordId(const DeviceModel& m, int n) { return std::format("in:{}:{}", m.info.id, n); }

void App::toggleChannelRecord(const DeviceModel& m, const surface::DeviceLayout& layout, int n) {
  const auto* ch = m.input(n);
  if (!ch) return;
  const Channel* partner = stripPartner(m, layout, *ch);
  const auto name = stripName(layout, *ch, partner);
  const auto source = stripSource(*ch, partner);
  // Record on a channel not on the tape yet: put it there and mark it, in one click.
  const auto id = recordId(m, n);
  if (!recorder_.onTape(id)) {
    recorder_.addAudio(id, name, source);
    if (!recorder_.recordMarked(id)) recorder_.toggleRecordMark(id);
    return;
  }
  recorder_.toggleRecordMark(id);
}

std::filesystem::path App::defaultProjectsFolder() const {
  const auto dir = midi_->settingsDir();
  std::error_code ec;
  if (dir.empty() || !std::filesystem::equivalent(dir, tormix::platform::prefDir(), ec)) return dir / "Reels";
  const auto home = platform::homeDir();
  return !home.empty() ? home / "Music" / "Tormix" : dir / "Reels";
}

std::filesystem::path App::projectsFolder() const {
  return layouts_.projectsFolder.empty() ? defaultProjectsFolder() : std::filesystem::path(layouts_.projectsFolder);
}

std::optional<RecorderView::AudioSide::ChannelMix> App::channelMix(const std::string& channel) {
  // "in:<device>:<n>": the device it was recorded from, focused or not.
  const auto colon = channel.rfind(':');
  if (!channel.starts_with("in:") || colon == std::string::npos || colon < 3) return std::nullopt;
  auto* s = devices_.sessionOf(channel.substr(3, colon - 3));
  if (!s || !s->model()) return std::nullopt;
  MixerSession& session = *s;
  const auto& m = *session.model();
  int n = 0;
  if (std::from_chars(channel.data() + colon + 1, channel.data() + channel.size(), n).ec != std::errc{}) return std::nullopt;
  const auto* ch = m.input(n);
  if (!ch) return std::nullopt;
  const auto& layout = layouts_.forDevice(m.info.id);
  const Channel* partner = stripPartner(m, layout, *ch);
  RecorderView::AudioSide::ChannelMix mix;
  const auto level = session.getFloat(std::format("mix.main.input.{}.level", n));
  if (level) mix.db = *level <= 0.0f ? -60.0 : std::max(-60.0, faderToDb(*level));
  mix.mute = on(session, std::format("mix.main.input.{}.mute", n));
  // Pan 0..1 on the device; a pair's balance is where its two pans sit together.
  auto pan = [&](int c) { return 2.0 * session.getFloat(std::format("mix.main.input.{}.pan", c)).value_or(0.5f) - 1.0; };
  if (partner) {
    const bool first = n < partner->number;
    // Hard left/right (-1/+1) sit at balance 0; both moved the same way move it.
    mix.pan = std::clamp((pan(first ? n : partner->number) + pan(first ? partner->number : n)) / 2.0, -1.0, 1.0);
  } else {
    mix.pan = pan(n);
  }
  return mix;
}

std::vector<RecorderView::AudioChoice> App::audioChoices() {
  std::vector<RecorderView::AudioChoice> out;
  const auto& model = session().model();
  if (!model) return out;
  const auto& m = *model;
  const auto& layout = layouts_.forDevice(m.info.id);
  for (const auto* ch : shownStrips(m, layout)) {
    const Channel* partner = stripPartner(m, layout, *ch);
    out.push_back({recordId(m, ch->number), stripName(layout, *ch, partner), stripSource(*ch, partner)});
  }
  return out;
}

void App::recordButton(const DeviceModel& m, const surface::DeviceLayout& layout, int n, float width) {
  const bool marked = recorder_.recordMarked(recordId(m, n));
  if (ui::iconToggle("##rec", ui::Icon::Record, marked, ImVec2(width, ImGui::GetFrameHeight()), theme::kStateRecord))
    toggleChannelRecord(m, layout, n);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(marked ? "Records when you press Record (the recorder).\nClick: no longer (it stays on the tape)"
                             : "Record: click to record this channel when you press Record.\n"
                               "Puts it on the recorder's tape too, if it isn't there yet");
}

void App::recordMenuItem(const DeviceModel& m, const surface::DeviceLayout& layout, int n) {
  ImGui::Separator();
  const auto id = recordId(m, n);
  bool here = recorder_.onTape(id);
  const bool holds = recorder_.hasRecording(id);
  ImGui::BeginDisabled(here && holds);
  if (ImGui::Checkbox("In the recorder", &here)) {
    if (here) {
      for (const auto& c : audioChoices())
        if (c.id == id) recorder_.addAudio(c.id, c.name, c.source);
    } else {
      recorder_.removeTrack(id);
    }
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextDisabled(here && holds ? "it holds a recording: remove it in the recorder" : "an audio track on the tape");
  bool marked = recorder_.recordMarked(id);
  if (ImGui::Checkbox("Record", &marked)) toggleChannelRecord(m, layout, n);
  ImGui::SameLine();
  ImGui::TextDisabled("records when you press Record (red line on the fader)");
}

NowPlaying App::recorderScreen() {
  // The MPC's screen in the recorder view: what the tape does, where it is, ARMED.
  NowPlaying n;
  if (const double left = recorder_.preRollLeft(); left > 0) {  // the pre-roll: time to the punch-in
    n.performance = "Pre-roll";
    n.track = std::format("-{:.1f}", left);
    n.sound = "to the punch-in";
    return n;
  }
  n.performance = recorder_.recording() ? "Recording" : recorder_.playing() ? "Playing" : "Recorder";
  n.track = tapeClock(recorder_.position());
  n.sound = recorder_.armed() ? "ARMED" : "";
  n.hasSounds = true;
  return n;
}

}  // namespace tormix::desktop
