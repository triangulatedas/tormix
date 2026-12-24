// What the MIDI view draws outside its page: Settings > MIDI (ports, performance switch,
// clock, port labels), > Controller, > Audio, and its windows (Instruments, Add a software
// instrument, Add a sound list, SysEx, Unsaved changes). Its state is in midi_view.cpp.
#include "midi_view.hpp"

#include <algorithm>
#include <utility>
#include <cfloat>
#include <format>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // GetActiveID: is a name field being typed in

#include "midi_view_ui.hpp"
#include "tormix/platform/text.hpp"

namespace tormix::desktop {

using namespace midiui;

void MidiView::drawWindows() {
  drawUnsavedChanges();
  if (std::exchange(browseSelected_, false)) openSoundBrowser(selected_);
  if (soft_.drawBrowser(rig_)) changed();
  if (showAddSoft_) {
    if (auto si = soft_.drawAddWindow(&showAddSoft_, rig_, audioTarget_)) {
      const auto id = si->id;
      status_ = std::format("{} added: loading...", si->name);
      soft_.openWhenLoaded(id);
      rig_.instruments.push_back(std::move(*si));
      // Asked for from a track's Output: that track plays it now.
      if (auto t = std::ranges::find(rig_.tracks, addSoftFor_, &midi::Track::id); t != rig_.tracks.end()) {
        t->out = midi::Sink::toInstrument(id);
        t->outChannel = 0;
        t->profile.clear();
        t->program = t->bankMsb = t->bankLsb = t->scene = -1;
        if (t->volume < 0) t->volume = 100;
        if (t->pan < 0) t->pan = 64;
      }
      changed();
    }
    if (!showAddSoft_) addSoftFor_.clear();
  }
  if (showInstruments_) drawInstrumentsWindow();
  else instrumentsFocus_.reset();
  if (showAddDevice_) {
    std::vector<std::string> ports;
    for (const auto& o : engine_.outputs())
      if (!midi::isControlSurfacePort(o.ref.name)) ports.push_back(rig_.displayName(midi::Direction::Out, o.ref));
    if (auto r = addDevice_.draw(&showAddDevice_, ports)) importInstrument(std::move(r->profile), r->port);
  }
  sysex_.backupsDir = rigFile_.empty() ? std::filesystem::path{} : rigFile_.parent_path() / "Backups";
  if (showSysex_)
    sysex_.draw(&showSysex_, engine_,
                [this](midi::Direction d, const midi::PortRef& r) { return rig_.displayName(d, r); });
}

// Unsaved changes when switching (asked in every view: a controller can switch from any).
void MidiView::drawUnsavedChanges() {
  const auto& perfs = rig_.performances;
  if (pendingRecall_ >= 0 && !ImGui::IsPopupOpen("Unsaved changes")) ImGui::OpenPopup("Unsaved changes");
  if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    if (pendingRecall_ < 0) {  // switched meanwhile (the performance pedal)
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
      return;
    }
    const std::string curName = rig_.currentPerformance >= 0 ? perfs[static_cast<std::size_t>(rig_.currentPerformance)].name : "";
    ImGui::Text("\"%s\" has changes that aren't saved.", curName.c_str());
    auto finish = [&] {
      pendingRecall_ = -1;
      ImGui::CloseCurrentPopup();
    };
    if (ImGui::Button("Update and switch")) {
      rig_.updatePerformance();
      recallPerformance(static_cast<std::size_t>(pendingRecall_));
      finish();
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard and switch")) {
      recallPerformance(static_cast<std::size_t>(pendingRecall_));
      finish();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) finish();
    ImGui::EndPopup();
  }
}

void MidiView::drawInstrumentsWindow() {
  ImGui::SetNextWindowSize(ImVec2(640, 0), ImGuiCond_Appearing);
  // Never taller than the main window (it scrolls instead of running off the bottom).
  ImGui::SetNextWindowSizeConstraints(ImVec2(480, 200), ImVec2(FLT_MAX, ImGui::GetMainViewport()->WorkSize.y - 40.0f));
  if (!ImGui::Begin("Instruments", &showInstruments_, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  // Top: what this is, and adding a device Tormix doesn't know.
  {
    const char* add = "Add a sound list...";
    const float bw = ImGui::CalcTextSize(add).x + ImGui::GetStyle().FramePadding.x * 2;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Your MIDI devices: their sound lists and channel");
    ImGui::SameLine(right - bw);
    if (ImGui::Button(add)) showAddDevice_ = true;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("A sound list for a device Tormix doesn't know: from a file of your own (CSV, Cubase\n"
                        "script, Cakewalk .ins, MIDNAM), or from Cubase's own lists when Cubase is installed");
  }
  ImGui::Dummy(ImVec2(0, 4));

  // The devices: connected outputs, then ones the rig knows that are switched off now.
  std::vector<midi::PortRef> devices;
  for (const auto& o : engine_.outputs())
    if (!midi::isControlSurfacePort(o.ref.name)) devices.push_back(o.ref);
  auto known = [&](const midi::PortRef& r) {
    if (!r.name.empty() && !midi::isControlSurfacePort(r.name) && !std::ranges::contains(devices, r)) devices.push_back(r);
  };
  for (const auto& n : rig_.portNames)
    if (n.direction == midi::Direction::Out) known(n.port);
  for (const auto& pi : rig_.portInstruments) known(pi.port);
  for (const auto& pc : rig_.portChannels) known(pc.port);

  for (const auto& ref : devices) drawDeviceRow(ref);
  if (devices.empty()) ImGui::TextDisabled("No MIDI devices connected");
  ImGui::Dummy(ImVec2(0, 4));
  ImGui::TextDisabled("Software instruments: in the rack on the MIDI page");
  ImGui::End();
}

// One device in the Instruments window: its name, its sound lists as chips, its channel, and
// choosing its lists.
void MidiView::drawDeviceRow(const midi::PortRef& ref) {
  const float nameW = 170.0f, chW = 96.0f, editW = ui::iconSegmentWidth();
  auto* dl = ImGui::GetWindowDrawList();
  ImGui::PushID(ref.label().c_str());
  const bool on = connected(ref, engine_.outputs());
  const auto name = rig_.displayName(midi::Direction::Out, ref);
  const auto list = rig_.instrumentsFor(ref);
  const bool setUp = rig_.instrumentsSetUp(ref);
  const float rowH = ImGui::GetFrameHeight() + ImGui::GetTextLineHeight() + 6.0f;
  const ImVec2 top = ImGui::GetCursorScreenPos();
  const float fullW = ImGui::GetContentRegionAvail().x;
  const bool focus = instrumentsFocus_ && *instrumentsFocus_ == ref;
  dl->AddRectFilled(top, ImVec2(top.x + fullW, top.y + rowH), focus ? theme::kSurfaceCardHover : theme::kSurfaceCard,
                    theme::kRadiusCard);
  // Name, and the port under it when the user named it (or that it's off).
  ImGui::SetCursorScreenPos(ImVec2(top.x + 10, top.y + 3));
  ImGui::BeginGroup();
  if (on) ImGui::TextUnformatted(fitText(name, nameW - 10).c_str());
  else ImGui::TextDisabled("%s", fitText(name, nameW - 10).c_str());
  const std::string sub = !on ? "not connected" : name != ref.label() ? ref.label() : std::string{};
  ImGui::PushStyleColor(ImGuiCol_Text, theme::kTextCaption);
  ImGui::TextUnformatted(fitText(sub, nameW - 10).c_str());
  ImGui::PopStyleColor();
  ImGui::EndGroup();

  // Its sound lists, as chips (the first is what new tracks get).
  const float listX = top.x + nameW, listW = fullW - nameW - chW - editW - 24.0f;
  const float chipY = top.y + (rowH - ImGui::GetFrameHeight()) * 0.5f;
  {
    float x = listX;
    const float pad = 7.0f, h = ImGui::GetFrameHeight() - 6.0f;
    std::vector<std::string> chips;
    for (const auto* l : list) chips.push_back(l->name);
    if (chips.empty()) chips.push_back("Numbers only");
    int shown = 0;
    for (const auto& c : chips) {
      const float tw = ImGui::CalcTextSize(c.c_str()).x;
      const int rest = static_cast<int>(chips.size()) - shown - 1;
      const float moreW = rest > 0 ? ImGui::CalcTextSize("+00").x + pad * 2 : 0.0f;
      if (x + tw + pad * 2 + moreW > listX + listW && shown > 0) {
        const auto more = std::format("+{}", static_cast<int>(chips.size()) - shown);
        dl->AddText(ImVec2(x + 2, chipY + 3 + (h - ImGui::GetTextLineHeight()) * 0.5f), theme::kTextMuted, more.c_str());
        break;
      }
      const ImVec2 a(x, chipY + 3), b(x + tw + pad * 2, chipY + 3 + h);
      dl->AddRectFilled(a, b, shown == 0 && setUp ? theme::kControlHover : theme::kControl, h * 0.5f);
      dl->AddText(ImVec2(a.x + pad, a.y + (h - ImGui::GetTextLineHeight()) * 0.5f),
                  setUp ? theme::kText : theme::kTextMuted, c.c_str());
      x = b.x + 4;
      ++shown;
    }
    ImGui::SetCursorScreenPos(ImVec2(listX, chipY));
    ImGui::InvisibleButton("##lists", ImVec2(listW, ImGui::GetFrameHeight()));
    if (ImGui::IsItemHovered()) {
      std::string all;
      for (const auto& c : chips) all += "\n  " + c;
      ImGui::SetTooltip("%s%s\n\nNew tracks to %s start with the first.", setUp ? "Its sound lists:" : "Its sound lists (Tormix's default):",
                        all.c_str(), name.c_str());
    }
  }

  // The channel it listens on.
  {
    ImGui::SetCursorScreenPos(ImVec2(top.x + fullW - chW - editW - 14.0f, chipY));
    int ch = rig_.portChannel(ref);
    const int fromList = list.empty() ? 0 : list.front()->channel;
    const std::string zero = fromList ? std::format("Ch {} (list)", fromList) : std::string("Ch: any");
    if (channelCombo("##ch", &ch, chW, zero.c_str(),
                     fromList ? "The channel its sound list says" : "Not known: new tracks send on the channel played")) {
      rig_.setPortChannel(ref, ch);
      changed();
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The MIDI channel %s listens on (its own setting).\nNew tracks to it send on this channel.", name.c_str());
  }

  // Edit: which lists it offers.
  ImGui::SetCursorScreenPos(ImVec2(top.x + fullW - editW - 6.0f, chipY));
  if (ui::iconSegment("##edit", ui::Icon::More, false, kNeutralOn, ui::Seg::Only)) ImGui::OpenPopup("##choose");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Choose its sound lists");
  if (ImGui::BeginPopup("##choose")) {
    caption(std::format("SOUND LISTS FOR {}", name).c_str());
    std::vector<std::string> ids;
    for (const auto* p : list) ids.push_back(p->id);
    bool edited = false;
    for (const auto* p : rig_.allInstruments()) {
      bool tick = std::ranges::find(ids, p->id) != ids.end();
      if (ImGui::Checkbox(p->name.c_str(), &tick)) {
        if (tick) ids.push_back(p->id);
        else std::erase(ids, p->id);
        edited = true;
      }
    }
    ImGui::Separator();
    if (ImGui::Selectable("Back to the default", false, setUp ? 0 : ImGuiSelectableFlags_Disabled)) {
      rig_.setInstruments(ref, {});
      changed();
    }
    if (edited) {
      // Nothing ticked still counts as set up: numbers only (Generic).
      rig_.setInstruments(ref, ids.empty() ? std::vector<std::string>{""} : ids);
      changed();
    }
    ImGui::EndPopup();
  }
  ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + rowH + 4.0f));
  ImGui::Dummy(ImVec2(0, 0));
  ImGui::PopID();
}

void MidiView::drawMidiSettings() {
  auto* all = const_cast<midi::InputGroup*>(rig_.group(midi::kAllInputs));
  // Connected inputs, then saved members that are not connected now; outputs the same way.
  std::vector<midi::PortRef> ins, outs;
  for (const auto& p : engine_.inputs()) ins.push_back(p.ref);
  if (all)
    for (const auto& m : all->members)
      if (!connected(m, engine_.inputs())) ins.push_back(m);
  for (const auto& p : engine_.outputs()) outs.push_back(p.ref);
  for (const auto& t : rig_.tracks)  // outputs the tracks use but that are not connected now
    if (t.out.isPort() && !t.out.port.name.empty() && !connected(t.out.port, engine_.outputs()) && !std::ranges::contains(outs, t.out.port))
      outs.push_back(t.out.port);

  // One layout for inputs and outputs: light, the port's own name (aligned), a field with the
  // name you give it, and (inputs) the All MIDI In tick last.
  const float cardW = ImGui::GetContentRegionAvail().x;
  const float lightW = ImGui::GetFrameHeight() * 0.7f, tickW = ImGui::GetFrameHeight() + 40.0f;
  float portW = ImGui::CalcTextSize("Port name").x;
  auto withTag = [&](const midi::PortRef& r) {
    const auto tag = controllerTag(r);
    return ImGui::CalcTextSize(r.label().c_str()).x + (tag.empty() ? 0.0f : ImGui::CalcTextSize(tag.c_str()).x * 0.78f + 20.0f);
  };
  for (const auto& r : ins) portW = std::max(portW, withTag(r));
  for (const auto& r : outs) portW = std::max(portW, withTag(r));
  portW += 16.0f;
  const float x0 = ImGui::GetCursorPosX() + kCardPad;  // inside the cards
  const float fieldX = x0 + lightW + 6.0f + portW;
  const float fieldW = std::max(140.0f, cardW - 2 * kCardPad - (fieldX - x0) - tickW - 8.0f);
  auto header = [&](bool tick) {
    ImGui::SetCursorPosX(x0 + lightW + 6.0f);
    ImGui::TextDisabled("Port name");
    ImGui::SameLine(fieldX);
    ImGui::TextDisabled("Label");
    if (tick) {
      ImGui::SameLine(fieldX + fieldW + 8.0f);
      ImGui::TextDisabled("All MIDI In");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ticked inputs make up \"All MIDI In\", the input new tracks listen to");
    }
  };
  auto portRow = [&](midi::Direction d, const midi::PortRef& ref, bool isConnected, bool* member) {
    const bool in = d == midi::Direction::In;
    ImGui::PushID(((in ? "in" : "out") + ref.label()).c_str());
    ImGui::SetCursorPosX(x0);
    light(in && isConnected && lit("in:" + ref.label(), engine_.inputActivity(ref)), lightW, nullptr);
    ImGui::SameLine(x0 + lightW + 6.0f);
    ImGui::AlignTextToFramePadding();
    if (isConnected) ImGui::TextUnformatted(ref.label().c_str());
    else ImGui::TextDisabled("%s", ref.label().c_str());
    // What Tormix has for it: a small tag after the name, inside the port column.
    if (const auto tag = controllerTag(ref); !tag.empty()) {
      const ImVec2 a = ImGui::GetItemRectMax();
      const ImVec2 ts = ImGui::CalcTextSize(tag.c_str());
      auto* tdl = ImGui::GetWindowDrawList();
      const float h = ts.y * 0.78f + 4.0f, x = a.x + 8.0f, y = ImGui::GetItemRectMin().y + (ImGui::GetItemRectSize().y - h) * 0.5f;
      const float scale = 0.78f;
      tdl->AddRectFilled(ImVec2(x, y), ImVec2(x + ts.x * scale + 10.0f, y + h), theme::kControlHover, h * 0.5f);
      tdl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * scale, ImVec2(x + 5.0f, y + 2.0f), theme::kBrandElectric, tag.c_str());
    }
    if (ImGui::IsItemHovered()) {
      std::string tip = ref.label() + (isConnected ? "" : "\n(not connected)");
      if (in && midi::isControlSurfacePort(ref.name))
        tip += "\nA control port (DAW remote, mixer or control surface):\nleft out of All MIDI In unless you tick it";
      ImGui::SetTooltip("%s", tip.c_str());
    }
    // The name field: follows the rig while not being typed in.
    ImGui::SameLine(fieldX);
    auto& buf = portNameBufs_[(in ? "in/" : "out/") + ref.label()];
    ImGui::SetNextItemWidth(fieldW);
    const bool typing = ImGui::GetActiveID() == ImGui::GetID("##name");
    if (!typing) {  // its label, else the port's own name
      const auto current = rig_.portName(d, ref);
      const std::string& shown = current.empty() ? ref.label() : current;
      copyToBuffer(buf, shown);
    }
    ImGui::InputText("##name", buf.data(), buf.size());
    if (ImGui::IsItemDeactivatedAfterEdit()) {
      // The port's own name (or nothing) means no label of its own.
      const std::string text = buf.data();
      rig_.setPortName(d, ref, text == ref.label() ? std::string{} : text);
      changed();
    }
    if (ImGui::IsItemHovered() && !typing)
      ImGui::SetTooltip("The name tracks and lists show for %s: the instrument on it, e.g. U-110", ref.label().c_str());
    if (member) {
      // Centred under its heading.
      ImGui::SameLine(fieldX + fieldW + 8.0f + (ImGui::CalcTextSize("All MIDI In").x - ImGui::GetFrameHeight()) * 0.5f);
      if (!isConnected) ImGui::BeginDisabled();
      if (ImGui::Checkbox("##all", member) && all) {
        if (*member) all->members.insert(ref);
        else all->members.erase(ref);
        changed();
      }
      if (!isConnected) ImGui::EndDisabled();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(*member ? "Part of All MIDI In: untick to leave it out" : "Tick to add it to All MIDI In");
    }
    ImGui::PopID();
  };

  {
    Card card("midiins", "MIDI inputs", std::format("{} ports", ins.size()), cardW, true, ui::Icon::Midi);
    if (card.open()) {
      header(true);
      for (const auto& ref : ins) {
        bool member = all && all->members.contains(ref);
        portRow(midi::Direction::In, ref, connected(ref, engine_.inputs()), &member);
      }
      if (ins.empty()) ImGui::TextDisabled("No MIDI inputs connected");
    }
  }
  {
    Card card("midiouts", "MIDI outputs", std::format("{} ports", outs.size()), cardW, true, ui::Icon::Out);
    if (card.open()) {
      header(false);
      for (const auto& ref : outs) portRow(midi::Direction::Out, ref, connected(ref, engine_.outputs()), nullptr);
      if (outs.empty()) ImGui::TextDisabled("No MIDI outputs connected");
    }
  }

  drawPerformanceSwitch();
  drawClockOut();

  if (const auto r = cubase_.draw(); r.changed || r.status) {
    if (r.status) status_ = *r.status;
    if (r.changed) changed();
  }
  commit();  // drawn outside the page: hand edits to the engine now
}

void MidiView::drawPerformanceSwitch() {
  // One row: on/off, from which input, on which channel; what it does is in the tooltip.
  auto& sw = rig_.performanceSwitch;
  ImGui::Dummy(ImVec2(0, 8));
  caption("PERFORMANCE SWITCH");
  if (ImGui::Checkbox("##swon", &sw.enabled)) changed();
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("A pedal or controller recalls performance N by sending program change N.\n"
                      "Those program changes don't reach your modules.");
  ImGui::BeginDisabled(!sw.enabled);
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("From");
  ImGui::SameLine();
  const float w = ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(std::max(160.0f, w - 220.0f));
  const std::string label = sourceLabel(rig_, sw.source);
  if (ImGui::BeginCombo("##swfrom", label.c_str(), ImGuiComboFlags_HeightLarge)) {
    for (const auto& g : rig_.groups)
      if (ImGui::Selectable(g.name.c_str(), sw.source.kind == midi::Source::Kind::Group && sw.source.groupId == g.id)) {
        sw.source = {midi::Source::Kind::Group, {}, g.id};
        changed();
      }
    ImGui::Separator();
    for (const auto& p : engine_.inputs())
      if (ImGui::Selectable(rig_.displayName(midi::Direction::In, p.ref).c_str(),
                            sw.source.kind == midi::Source::Kind::Port && sw.source.port == p.ref)) {
        sw.source = {midi::Source::Kind::Port, p.ref, {}};
        changed();
      }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("The input the pedal or controller is on");
  ImGui::SameLine();
  if (channelCombo("##swch", &sw.channel, 140.0f, "Any channel", "Program changes on any channel switch")) changed();
  ImGui::EndDisabled();
  if (sw.enabled && sw.source.kind == midi::Source::Kind::Group && sw.channel == 0)
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "Every program change from %s switches", label.c_str());
}

void MidiView::drawClockOut() {
  // The recorder's tempo as MIDI clock: which outputs get it (a drum machine, a sequencer).
  auto& outs = rig_.clockOutputs;
  ImGui::Dummy(ImVec2(0, 8));
  caption("MIDI CLOCK OUT");
  std::string label;
  for (const auto& p : outs) label += (label.empty() ? "" : ", ") + rig_.displayName(midi::Direction::Out, p);
  if (label.empty()) label = "Off";
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::BeginCombo("##clockout", label.c_str(), ImGuiComboFlags_HeightLarge)) {
    // Off: no clock anywhere. The ports below switch on and off one by one.
    if (ImGui::Selectable("Off", outs.empty()) && !outs.empty()) {
      outs.clear();
      changed();
    }
    ImGui::Separator();
    for (const auto& p : engine_.outputs()) {
      const auto it = std::find(outs.begin(), outs.end(), p.ref);
      if (ImGui::Selectable(rig_.displayName(midi::Direction::Out, p.ref).c_str(), it != outs.end(),
                            ImGuiSelectableFlags_NoAutoClosePopups)) {
        if (it != outs.end()) outs.erase(it);
        else outs.push_back(p.ref);
        changed();
      }
    }
    if (engine_.outputs().empty()) ImGui::TextDisabled("No MIDI outputs connected");
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The recorder's tempo as MIDI clock to these outputs, so a drum machine or sequencer follows the tape.\n"
                      "Start at bar 1, Continue elsewhere (with Song Position), Stop. Sent whenever the tape runs,\n"
                      "click on or off.");
}

void MidiView::drawControllerOptions() {
  if (ImGui::Checkbox("Sound browsing: show the name, push to load", &instLoadOnPush_)) {
    instPending_.clear();
    saveUiPrefs();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The X-Touch's INST encoder and the KeyLab's and MPC's jog wheels.\n"
                      "Off: turning changes the sound right away.\nOn: turning shows the sound's name (>Name); pushing loads it.");
}

void MidiView::drawAudioSettings() {
  if (soft_.drawAudioSettingsPublic(rig_, audioTarget_)) {
    changed();
    commit();
  }
}

void MidiView::drawControllerProfiles() {
  // Controllers with a profile among the connected inputs.
  std::vector<std::pair<const midi::ControllerProfile*, midi::PortRef>> found;
  for (const auto& p : engine_.inputs())
    if (const auto* prof = midi::controllerFor(controllers_, p.ref.name)) found.emplace_back(prof, p.ref);
  for (const auto& [prof, ref] : found) {
    std::size_t named = 0;
    for (const auto& q : controllers_)
      if (std::ranges::contains(q.ports, ref.name)) named += q.controls.size();
    ImGui::TextUnformatted(std::format("{} {}", prof->maker, prof->name).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%zu controls named", named);
    if (!prof->verified) {
      ImGui::SameLine();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "not checked on a unit yet");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", prof->source.c_str());
    }
    if (!prof->suggest.empty()) {
      ImGui::SameLine();
      ImGui::PushID(prof->id.c_str());
      if (ImGui::SmallButton("Use its suggested commands")) useSuggested(*prof, ref);
      if (ImGui::IsItemHovered()) {
        std::string tip = "Learns these; a command already on another device (a pedal) keeps it:";
        for (const auto& [control, command, with] : prof->suggest) {
          std::string label = command;
          for (const auto& info : surface::kCommands)
            if (info.id == command) label = std::string(info.label);
          tip += std::format("\n  {}{}: {}", with.empty() ? "" : with + " + ", control, label);
        }
        ImGui::SetTooltip("%s", tip.c_str());
      }
      ImGui::PopID();
    }
  }
  if (found.empty()) ImGui::TextDisabled("No controller with a profile is connected");
  if (ImGui::Button("Name its controls...")) {
    naming_ = true;
    namingControl_.reset();
    ImGui::OpenPopup("Name a controller's controls");
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Press each control on a MIDI controller and give it a name:\nlearned commands then show it (\"MPC: Play\")");
  drawNamingDialog();
}

// The naming assistant: press a control on the chosen input, name it, next; closing it stops
// listening.
void MidiView::drawNamingDialog() {
  ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_Appearing);
  if (ImGui::BeginPopupModal("Name a controller's controls", &naming_, ImGuiWindowFlags_AlwaysAutoResize)) {
    // Which input.
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Controller");
    ImGui::SameLine(110);
    ImGui::SetNextItemWidth(360);
    if (ImGui::BeginCombo("##ctlport", namingPort_.name.empty() ? "Choose its input" : rig_.displayName(midi::Direction::In, namingPort_).c_str())) {
      for (const auto& p : engine_.inputs())
        if (ImGui::Selectable(rig_.displayName(midi::Direction::In, p.ref).c_str(), p.ref == namingPort_)) {
          namingPort_ = p.ref;
          namingControl_.reset();
          engine_.setLearning(true);
        }
      ImGui::EndCombo();
    }
    if (!namingPort_.name.empty()) {
      // The control pressed (only from this input; others are ignored).
      if (!namingControl_) {
        if (auto got = engine_.takeLearned()) {
          if (got->port == namingPort_) {
            namingControl_ = got;
            namingFocus_ = true;
            const auto* known = midi::controlFor(controllers_, *got);
            namingName_.fill('\0');
            namingGroup_.fill('\0');
            if (known) {
              copyToBuffer(namingName_, known->name);
              copyToBuffer(namingGroup_, known->group);
              namingKind_ = static_cast<int>(known->kind);
            }
          } else {
            engine_.setLearning(true);
          }
        }
      }
      ImGui::Dummy(ImVec2(0, 6));
      if (!namingControl_) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kBrandElectric), "Press a button, pad or knob on it...");
      } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("It sends");
        ImGui::SameLine(110);
        ImGui::TextUnformatted(midi::triggerText(*namingControl_, "").c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Name");
        ImGui::SameLine(110);
        ImGui::SetNextItemWidth(220);
        // Once per control: focusing every frame would raise this window over the Type list when it opens.
        if (std::exchange(namingFocus_, false)) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputTextWithHint("##ctlname", "e.g. Play, Pad 1", namingName_.data(), namingName_.size(),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        static constexpr std::array kKindNames{"Button", "Pad", "Knob", "Encoder", "Fader", "Strip"};
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("##ctlkind", &namingKind_, kKindNames.data(), static_cast<int>(kKindNames.size()));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Group");
        ImGui::SameLine(110);
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("##ctlgroup", "e.g. Transport", namingGroup_.data(), namingGroup_.size());
        ImGui::BeginDisabled(!namingName_[0]);
        if (ImGui::Button("Save, next control", ImVec2(180, 0)) || (enter && namingName_[0])) saveControlName();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Skip")) {
          namingControl_.reset();
          engine_.setLearning(true);
        }
      }
    }
    ImGui::Dummy(ImVec2(0, 6));
    if (ImGui::Button("Done", ImVec2(120, 0))) {
      naming_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  if (!naming_) stopNaming();
}

void MidiView::stopNaming() {
  naming_ = false;
  if (!namingControl_ && namingPort_.name.empty()) return;
  engine_.setLearning(false);
  namingControl_.reset();
  namingPort_ = {};
}

void MidiView::drawSupportedControllers(const std::vector<std::string>& connectedSurfaces) {
  // One row each: connected light, name, what Tormix has for it.
  struct Known {
    std::string name, kind, what;
    bool connected;
    bool checked;
  };
  std::vector<Known> known;
  for (const auto& m : surface::kSurfaceModels)
    known.push_back({std::string(m.name), "Built-in driver", "Mackie Control: faders, encoders, buttons, lights",
                     std::ranges::contains(connectedSurfaces, std::string(m.id)), true});
  for (const auto& p : controllers_) {
    const bool on = std::ranges::any_of(engine_.inputs(), [&](const midi::PortInfo& i) { return std::ranges::contains(p.ports, i.ref.name); });
    known.push_back({std::format("{} {}", p.maker, p.name), p.builtIn ? "Built-in profile" : "Your profile",
                     std::format("{} controls named{}{}", p.controls.size(), p.suggest.empty() ? "" : ", suggested commands",
                                 p.rgbSysex.empty() && std::ranges::none_of(p.controls, [](const auto& c) { return !c.light.empty(); }) ? "" : ", lights"),
                     on, p.verified});
  }
  // On the page: only what is connected now (a handful); all that Tormix knows behind a
  // searchable dropdown, however many there are.
  auto knownRow = [](const Known& k) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(k.name.c_str());
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kBrandElectric), "%s", k.kind.c_str());
  };
  const bool anyConnected = std::ranges::any_of(known, &Known::connected);
  if (anyConnected && ImGui::BeginTable("##connected", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
    for (const auto& k : known)
      if (k.connected) knownRow(k);
    ImGui::EndTable();
  }
  if (!anyConnected) ImGui::TextDisabled("None of the controllers Tormix knows is connected");
  if (ImGui::Button(std::format("All supported controllers ({})", known.size()).c_str())) {
    supportedSearch_.fill('\0');
    ImGui::OpenPopup("##supported");
  }
  Toolbar::popupBelowItem();
  ImGui::SetNextWindowSizeConstraints(ImVec2(560, 0), ImVec2(720, 420));
  if (ImGui::BeginPopup("##supported")) {
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##find", "Search maker or model", supportedSearch_.data(), supportedSearch_.size());
    const std::string_view want = supportedSearch_.data();
    if (ImGui::BeginTable("##all", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY,
                          ImVec2(0, std::min(360.0f, ImGui::GetFrameHeightWithSpacing() * static_cast<float>(known.size() + 1))))) {
      for (const auto& k : known)
        if (platform::containsNoCase(k.name, want)) knownRow(k);
      ImGui::EndTable();
    }
    ImGui::EndPopup();
  }
}

}  // namespace tormix::desktop
