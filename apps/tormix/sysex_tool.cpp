#include "sysex_tool.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <iterator>
#include <map>

#include <SDL3/SDL_dialog.h>
#include <imgui.h>

#include "theme.hpp"
#include "tormix/midi/sound_import.hpp"
#include "tormix/midi/sysex.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop {

namespace {

constexpr std::array<SDL_DialogFileFilter, 2> kSyxFilter{{{"SysEx files", "syx"}, {"All files", "*"}}};

std::string sizeText(std::size_t bytes) {
  return bytes < 10000 ? std::format("{} bytes", bytes) : std::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
}

std::string amount(std::span<const midi::Message> msgs) {
  std::size_t bytes = 0;
  for (const auto& m : msgs) bytes += m.bytes.size();
  return std::format("{} message{}, {}", msgs.size(), msgs.size() == 1 ? "" : "s", sizeText(bytes));
}


}  // namespace

std::vector<SysexTool::Device> SysexTool::devices(const midi::Engine& engine, const PortName& portName) const {
  std::map<std::string, Device> byName;  // by port name: a device's in and out share it
  for (const auto& p : engine.outputs()) {
    auto& d = byName[p.ref.name];
    d.out = p.ref;
    d.name = portName(midi::Direction::Out, p.ref);
    d.hardware = d.hardware || p.hardware;
  }
  for (const auto& p : engine.inputs()) {
    auto& d = byName[p.ref.name];
    d.in = p.ref;
    if (d.name.empty()) d.name = portName(midi::Direction::In, p.ref);
    d.hardware = d.hardware || p.hardware;
  }
  std::vector<Device> out;
  for (auto& [n, d] : byName) out.push_back(std::move(d));
  std::ranges::stable_sort(out, [](const Device& a, const Device& b) { return a.hardware && !b.hardware; });
  return out;
}

void SysexTool::setRequest(const std::string& text) {
  request_.fill('\0');
  std::copy_n(text.begin(), std::min(text.size(), request_.size() - 1), request_.begin());
}

void SysexTool::capture(std::span<const midi::Engine::Received> incoming, bool windowOpen) {
  if (!windowOpen || !in_) return;
  for (const auto& r : incoming) {
    if (r.from != *in_) continue;
    lastIn_ = ImGui::GetTime();
    // Older Roland gear dumps with a handshake: it waits for our answer before each block.
    if (const auto h = midi::sysex::parseHandshake(r.msg)) {
      using Kind = midi::sysex::Handshake::Kind;
      switch (h->kind) {
        case Kind::WantToSend:
          replies_.push_back(midi::sysex::rolandAck(*h));
          handshakeBlocks_ = 0;
          status_ = "Receiving a dump (handshake)...";
          continue;
        case Kind::Data:
          replies_.push_back(midi::sysex::rolandAck(*h));
          received_.push_back(midi::sysex::dataAsDt1(r.msg));  // kept as plain data: sendable without a handshake
          if (handshakeBlocks_ >= 0) ++handshakeBlocks_;
          continue;
        case Kind::End:
          replies_.push_back(midi::sysex::rolandAck(*h));
          status_ = std::format("Dump complete: {} blocks", std::max(handshakeBlocks_, 0));
          handshakeBlocks_ = -1;
          continue;
        case Kind::Error:
        case Kind::Reject:
          status_ = "The device stopped the transfer";
          handshakeBlocks_ = -1;
          continue;
      }
    }
    const auto info = midi::sysex::describe(r.msg);
    if (info.what.starts_with("Identity reply")) {  // the answer to "Who is it?": shown, not kept
      identity_ = info.what.substr(std::string_view("Identity reply: ").size());
      continue;
    }
    received_.push_back(r.msg);
  }
}

void SysexTool::send(midi::Engine& engine, std::vector<midi::Message> msgs, std::string what) {
  if (!out_) {
    status_ = "This device has no MIDI out to send to";
    return;
  }
  if (msgs.size() == 1) {
    status_ = engine.sendTo(*out_, msgs.front()) ? std::format("Sent {}", what) : "Not sent: the device isn't connected";
    return;
  }
  startSend(engine, *out_, std::move(msgs), delayMs_, std::move(what), false);
}

void SysexTool::startSend(midi::Engine& engine, const midi::PortRef& out, std::vector<midi::Message> msgs, int gapMs,
                          std::string what, bool firmware) {
  sender_ = std::make_unique<Sender>();
  auto* s = sender_.get();
  s->total = msgs.size();
  s->firmware = firmware;
  s->what = std::move(what);
  s->startedAt = ImGui::GetTime();
  status_ = std::format("Sending {}...", s->what);
  // Exact pace, independent of the window's frames: each message at least gapMs after the
  // one before. Stopping is checked between messages.
  s->thread = std::jthread([s, &engine, out, msgs = std::move(msgs), gapMs](std::stop_token stop) {
    auto next = std::chrono::steady_clock::now();
    for (const auto& m : msgs) {
      while (std::chrono::steady_clock::now() < next) {
        if (stop.stop_requested()) break;
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(next - std::chrono::steady_clock::now(),
                                                                                    std::chrono::milliseconds(20)));
      }
      if (stop.stop_requested()) {
        s->stopped = true;
        break;
      }
      if (!engine.sendTo(out, m)) {
        s->lost = true;
        break;
      }
      ++s->sent;
      next = std::chrono::steady_clock::now() + std::chrono::milliseconds(gapMs);
    }
    s->running = false;
  });
}

void SysexTool::drawProgress(const char* stopId) {
  if (!sender_) return;
  auto& s = *sender_;
  const auto sent = s.sent.load();
  const double secs = ImGui::GetTime() - s.startedAt;
  ImGui::ProgressBar(s.total ? static_cast<float>(sent) / static_cast<float>(s.total) : 0.0f, ImVec2(-90, 0),
                     std::format("{} / {}   {:.0f} s", sent, s.total, secs).c_str());
  ImGui::SameLine();
  if (ImGui::Button(std::format("Stop##{}", stopId).c_str(), ImVec2(-FLT_MIN, 0))) {
    if (s.firmware) ImGui::OpenPopup("Stop the update?");
    else s.thread.request_stop();
  }
  if (ImGui::BeginPopupModal("Stop the update?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("The device has only part of its new firmware now.");
    ImGui::TextUnformatted("It may not start normally until the update is sent again from the start.");
    ImGui::Spacing();
    if (ImGui::Button("Keep updating", ImVec2(160, 0))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (ImGui::Button("Stop anyway", ImVec2(160, 0))) {
      s.thread.request_stop();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}

void SysexTool::pump(midi::Engine& engine) {
  if (!replies_.empty()) {
    if (out_)
      for (const auto& m : replies_) engine.sendTo(*out_, m);
    else
      status_ = "The device waits for an answer, but has no MIDI out from Tormix";
    replies_.clear();
  }
  if (!asking_.empty()) {
    // The next request once the device has answered the last one and gone quiet.
    const double now = ImGui::GetTime();
    const bool answered = received_.size() > askReceivedAt_;
    const bool skip = !answered && askSkip_ && now - askSentAt_ > askTimeout_;
    if (!out_) stopAsking("Stopped: the device isn't connected");
    else if ((answered && now - lastIn_ > askQuiet_) || skip) {
      if (skip) ++askSkipped_;
      asking_.erase(asking_.begin());
      if (asking_.empty()) {
        status_ = askSkipped_ ? std::format("Received {}; {} requests got no answer", amount(received_), askSkipped_)
                              : std::format("Received {}", amount(received_));
      } else {
        askReceivedAt_ = received_.size();
        askSentAt_ = now;
        engine.sendTo(*out_, asking_.front());
      }
    } else if (!answered && now - askSentAt_ > askTimeout_) {
      stopAsking("No answer. Check its MIDI cables (both ways) and receive channel");
    }
  }
  // A list sent on its thread: say how it ended, once.
  if (sender_ && !sender_->running && !sender_->reported) {
    auto& s = *sender_;
    s.reported = true;
    const auto sent = s.sent.load();
    if (s.lost) status_ = std::format("Stopped after {} of {}: the device isn't connected", sent, s.total);
    else if (s.stopped) status_ = std::format("Stopped after {} of {}", sent, s.total);
    else if (s.firmware) status_ = std::format("Update sent: {} messages. The device should now restart by itself", sent);
    else status_ = std::format("Sent {}: {} messages", s.what, sent);
  }
  (void)engine;
}

void SysexTool::stopAsking(std::string why) {
  asking_.clear();
  status_ = std::move(why);
}

void SysexTool::openFile(const std::string& path) {
  const bool firmware = std::exchange(fileForFirmware_, false);
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    status_ = "Can't open " + path;
    return;
  }
  const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  auto msgs = midi::sysex::split(bytes);
  if (!msgs) {
    status_ = std::format("That isn't a SysEx file: {}", msgs.error());
    return;
  }
  if (firmware) {
    fw_ = std::move(*msgs);
    fwName_ = path.substr(path.find_last_of('/') + 1);
    fwKind_ = midi::backups::recogniseFirmware(fw_);
    fwReady_ = false;
    status_ = {};
    return;
  }
  file_ = std::move(*msgs);
  fileName_ = path.substr(path.find_last_of('/') + 1);
  chosenBackup_ = path;
  status_ = {};
}

void SysexTool::saveFile(const std::string& path) {
  const auto bytes = midi::sysex::join(received_);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    status_ = "Can't write " + path;
    return;
  }
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  status_ = std::format("Saved {} to {}", amount(received_), path.substr(path.find_last_of('/') + 1));
}

void SysexTool::draw(bool* open, midi::Engine& engine, const PortName& portName) {
  {
    std::lock_guard lock(dialogMutex_);
    if (pendingOpen_) openFile(*std::exchange(pendingOpen_, std::nullopt));
    if (pendingSave_) saveFile(*std::exchange(pendingSave_, std::nullopt));
  }
  const auto list = devices(engine, portName);
  const Device* dev = nullptr;
  for (const auto& d : list)
    if (d.in.value_or(d.out.value_or(midi::PortRef{})).name == device_) dev = &d;
  in_ = dev ? dev->in : std::nullopt;
  out_ = dev ? dev->out : std::nullopt;
  const bool busy = sending() || !asking_.empty();

  // As tall as its content; the width is the user's.
  ImGui::SetNextWindowSize(ImVec2(width_, 0.0f));
  if (!ImGui::Begin("Device data: back up, restore, update###sysex", open, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  width_ = std::max(480.0f, ImGui::GetWindowWidth());

  if (step_ == 0) {
    drawJobs();
  } else {
    drawHeader(busy);
    ImGui::Spacing();
    if (mode_ == Mode::Open) drawOpen();
    else if (mode_ == Mode::Firmware) {
      drawFirmwareFile();
      if (!fw_.empty()) {
        ImGui::Separator();
        drawFirmware(engine, list);
      }
    } else {
      ImGui::BeginDisabled(busy);
      drawTarget(list);
      ImGui::EndDisabled();
      ImGui::Spacing();
      if (dev) {
        ImGui::Separator();
        ImGui::Spacing();
        if (getting()) drawGet(engine, *dev);
        else drawSend(engine, *dev);
      }
    }
  }

  if (!status_.empty()) {
    ImGui::Spacing();
    ImGui::TextDisabled("%s", status_.c_str());
  }
  ImGui::Spacing();
  if (ImGui::CollapsingHeader("Advanced")) drawDetails(engine);
  ImGui::End();
}

namespace {


}  // namespace

std::string SysexTool::typeName() const {
  const auto types = midi::soundimport::deviceTypes();
  return type_ >= 0 && type_ < static_cast<int>(types.size()) ? types[static_cast<std::size_t>(type_)].name
                                                              : std::string("device");
}

namespace {
struct Job {
  ui::Icon icon;
  const char* title;
  const char* tip;
};
}  // namespace

void SysexTool::drawJobs() {
  using M = Mode;
  static const std::array<std::pair<M, Job>, 5> kJobs{{
      {M::Backup, {ui::Icon::Backup, "Back up", "Keep all of a device's data, to restore it later"}},
      {M::Send, {ui::Icon::Restore, "Restore", "Send a backup (or a .syx file) back to a device"}},
      {M::Sounds, {ui::Icon::Names, "Sound names", "Read a device's own sound names, to pick them on its tracks"}},
      {M::Firmware, {ui::Icon::Firmware, "Firmware", "Update a device with the maker's update file"}},
      {M::Open, {ui::Icon::File, "Open file", "See what a .syx file holds"}},
  }};
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const float size = std::clamp((ImGui::GetContentRegionAvail().x - gap * 4.0f) / 5.0f, 90.0f, 130.0f);
  for (std::size_t k = 0; k < kJobs.size(); ++k) {
    const auto& [mode, job] = kJobs[k];
    if (k) ImGui::SameLine();
    if (ui::iconTile(std::format("##job{}", k).c_str(), job.icon, job.title, false, size)) {
      mode_ = mode;
      step_ = 1;
      backupListFor_.clear();
      if (mode == M::Sounds && type_ < 0) type_ = 0;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", job.tip);
  }
}

void SysexTool::drawHeader(bool busy) {
  static const std::map<Mode, std::pair<ui::Icon, const char*>> kTitles{
      {Mode::Backup, {ui::Icon::Backup, "Back up a device"}},     {Mode::Send, {ui::Icon::Restore, "Restore a device"}},
      {Mode::Sounds, {ui::Icon::Names, "Read sound names"}},      {Mode::Firmware, {ui::Icon::Firmware, "Update firmware"}},
      {Mode::Open, {ui::Icon::File, "Open a .syx file"}}};
  const auto& [icon, title] = kTitles.at(mode_);
  ImGui::BeginDisabled(busy);
  if (ui::iconToggle("##back", ui::Icon::Back, false, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()), theme::kControlOn))
    step_ = 0;
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to the choices");
  ImGui::SameLine();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetFrameHeight();
  ui::drawIcon(ImGui::GetWindowDrawList(), icon, ImVec2(p.x + h * 0.5f, p.y + h * 0.5f), h * 0.85f, theme::kBrandElectric, theme::kBrandSpark);
  ImGui::Dummy(ImVec2(h, h));
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(title);
}

void SysexTool::drawTarget(const std::vector<Device>& list) {
  // The port (a dropdown), then which device is on it (preset from the port's name).
  const float labelW = 60.0f, w = 260.0f;
  const Device* dev = nullptr;
  for (const auto& d : list)
    if (d.in.value_or(d.out.value_or(midi::PortRef{})).name == device_) dev = &d;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Port");
  ImGui::SameLine(labelW);
  ImGui::SetNextItemWidth(w);
  if (ImGui::BeginCombo("##port", dev ? dev->name.c_str() : "choose", ImGuiComboFlags_HeightLarge)) {
    for (const auto& d : list) {
      if (getting() ? !d.in : !d.out) continue;
      const auto& key = d.in.value_or(d.out.value_or(midi::PortRef{})).name;
      if (ImGui::Selectable(d.name.c_str(), key == device_) && key != device_) {
        device_ = key;
        received_.clear();
        identity_.clear();
        selected_ = -1;
        status_.clear();
        backupListFor_.clear();
        // A known device named like the port ("GX-700" -> "Boss GX-700").
        const auto types = midi::soundimport::deviceTypes();
        auto low = [](std::string x) {
          for (auto& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          return x;
        };
        for (std::size_t t = 0; t < types.size(); ++t)
          if (low(types[t].name).contains(low(d.name))) type_ = static_cast<int>(t);
      }
    }
    ImGui::EndCombo();
  }
  const auto types = midi::soundimport::deviceTypes();
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Device");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-FLT_MIN);
  const char* shown = type_ >= 0 && type_ < static_cast<int>(types.size()) ? types[static_cast<std::size_t>(type_)].name.c_str()
                                                                           : "Other device";
  if (ImGui::BeginCombo("##type", shown)) {
    for (std::size_t t = 0; t < types.size(); ++t)
      if (ImGui::Selectable(types[t].name.c_str(), type_ == static_cast<int>(t))) {
        type_ = static_cast<int>(t);
        backupListFor_.clear();
      }
    if (mode_ != Mode::Sounds && ImGui::Selectable("Other device", type_ < 0)) {
      type_ = -1;
      backupListFor_.clear();
    }
    ImGui::EndCombo();
  }
  if (mode_ == Mode::Sounds && type_ < 0) type_ = 0;  // only devices Tormix can read
}

void SysexTool::chooseFile(bool firmware) {
  fileForFirmware_ = firmware;  // each dialog says what it is for (a cancelled one leaves nothing behind)
  SDL_ShowOpenFileDialog(
      [](void* self, const char* const* files, int) {
        if (!files || !files[0]) return;
        auto* t = static_cast<SysexTool*>(self);
        std::lock_guard lock(t->dialogMutex_);
        t->pendingOpen_ = files[0];
      },
      this, nullptr, kSyxFilter.data(), static_cast<int>(kSyxFilter.size()), nullptr, false);
}

void SysexTool::drawGet(midi::Engine& engine, const Device& dev) {
  const auto types = midi::soundimport::deviceTypes();
  const auto* type = type_ >= 0 && type_ < static_cast<int>(types.size()) ? &types[static_cast<std::size_t>(type_)] : nullptr;

  // 1. Ask it, or start the dump on it.
  ImGui::PushTextWrapPos(0.0f);
  if (!asking_.empty()) {
    const auto done = askCount_ - asking_.size();
    ImGui::ProgressBar(static_cast<float>(done) / static_cast<float>(askCount_), ImVec2(-70, 0),
                       std::format("Asking: {} of {}, {} messages", done + 1, askCount_, received_.size()).c_str());
    ImGui::SameLine();
    if (ImGui::Button("Stop##ask", ImVec2(-FLT_MIN, 0)))
      stopAsking(std::format("Stopped; received {}", amount(received_)));
  } else if (type && type->ask && out_) {
    if (ImGui::Button(std::format("Ask the {}", type->name).c_str())) {
      asking_ = type->ask->requests;
      askQuiet_ = type->ask->quietSeconds;
      askTimeout_ = type->ask->timeoutSeconds;
      askSkip_ = type->ask->skipUnanswered;
      askSkipped_ = 0;
      askCount_ = asking_.size();
      askReceivedAt_ = received_.size();
      askSentAt_ = ImGui::GetTime();
      if (engine.sendTo(*out_, asking_.front())) status_ = {};
      else stopAsking("Not sent: the device isn't connected");
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("for %s; %s. Read-only: nothing on it changes.", type->ask->what.c_str(), type->ask->note.c_str());
    ImGui::TextDisabled("Or on the device: %s", type->dumpHow.c_str());
  } else if (type) {
    ImGui::TextDisabled("%s", type->dumpHow.c_str());
  } else {
    ImGui::TextDisabled("Start a dump on the device (often called Bulk Dump or Data Transmit).");
    ImGui::BeginDisabled(!out_);
    if (ImGui::SmallButton("Who is it?")) {
      identity_.clear();
      send(engine, {midi::sysex::identityRequest()}, "the question");
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("Asks the device to name itself. Most do; some older ones don't answer");
    if (!identity_.empty()) {
      ImGui::SameLine();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "%s", identity_.c_str());
    }
  }
  ImGui::PopTextWrapPos();

  // 2. What arrived, and what to do with it.
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  if (received_.empty()) {
    ImGui::TextDisabled("Nothing received yet. It is kept while this window is open.");
    return;
  }
  ImGui::Text("Received %s", amount(received_).c_str());
  if (!asking_.empty()) return;
  if (mode_ == Mode::Sounds) {
    if (midi::soundimport::recognise(received_)) drawImport("##importGet", received_, dev.name);
    else ImGui::TextDisabled("No sound names in it that Tormix can read. Is it the right dump?");
    if (ImGui::Button("Clear")) {
      received_.clear();
      selected_ = -1;
      status_.clear();
    }
    return;
  }
  // The backup: a dated file in the device's backup folder, no questions.
  ImGui::BeginDisabled(backupsDir.empty());
  if (ImGui::Button("Save backup")) {
    const auto name = backupName(dev);
    if (auto f = midi::backups::save(backupsDir, name, received_))
      status_ = std::format("Backed up: {} / {}", name, f->stem().string());
    else status_ = f.error();
    backupListFor_.clear();
  }
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("Kept in Tormix's Backups folder under the device's name, by date: restore it from here later");
  ImGui::SameLine();
  if (ImGui::Button("Save as .syx file..."))
    SDL_ShowSaveFileDialog(
        [](void* self, const char* const* files, int) {
          if (!files || !files[0]) return;
          auto* t = static_cast<SysexTool*>(self);
          std::string path = files[0];
          if (!path.ends_with(".syx")) path += ".syx";
          std::lock_guard lock(t->dialogMutex_);
          t->pendingSave_ = path;
        },
        this, nullptr, kSyxFilter.data(), static_cast<int>(kSyxFilter.size()), nullptr);
  ImGui::SameLine();
  if (ImGui::Button("Clear")) {
    received_.clear();
    selected_ = -1;
    status_.clear();
  }
}

std::string SysexTool::backupName(const Device& dev) const {
  const auto types = midi::soundimport::deviceTypes();
  return type_ >= 0 && type_ < static_cast<int>(types.size()) ? types[static_cast<std::size_t>(type_)].name : dev.name;
}

void SysexTool::drawSend(midi::Engine& engine, const Device& dev) {
  const auto types = midi::soundimport::deviceTypes();
  const auto* type = type_ >= 0 && type_ < static_cast<int>(types.size()) ? &types[static_cast<std::size_t>(type_)] : nullptr;
  const auto who = type ? type->name : dev.name;
  if (sending()) {
    drawProgress("send");
    return;
  }
  // Its backups, newest first (read again when the device changes).
  const auto name = backupName(dev);
  if (backupListFor_ != name) {
    backupList_ = backupsDir.empty() ? std::vector<midi::backups::Backup>{} : midi::backups::list(backupsDir, name);
    backupListFor_ = name;
  }
  if (backupList_.empty()) ImGui::TextDisabled("No backups of it yet.");
  else if (ImGui::BeginChild("##backups", ImVec2(0, std::min<float>(6.0f, static_cast<float>(backupList_.size())) *
                                                    ImGui::GetTextLineHeightWithSpacing() + 8.0f),
                             ImGuiChildFlags_Borders)) {
    for (const auto& b : backupList_)
      if (ImGui::Selectable(b.when.c_str(), chosenBackup_ == b.file.string())) openFile(b.file.string());
  }
  if (!backupList_.empty()) ImGui::EndChild();
  if (ImGui::Button("Or a .syx file...")) chooseFile();
  if (!file_.empty()) {
    ImGui::Spacing();
    ImGui::TextUnformatted(std::format("{}   {}", fileName_, amount(file_)).c_str());
    if (const auto found = midi::soundimport::recognise(file_))
      ImGui::TextDisabled("%s: %s", found->device.c_str(), found->what.c_str());
    if (type && !type->receiveHow.empty()) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextDisabled("First, %s", type->receiveHow.c_str());
      ImGui::PopTextWrapPos();
    }
    if (ImGui::Button(std::format("Restore it to the {}...", who).c_str())) ImGui::OpenPopup("Restore?");
    if (ImGui::BeginPopupModal("Restore?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextUnformatted(std::format("Send {} to the {}?", fileName_, who).c_str());
      ImGui::TextUnformatted("It replaces what is stored on the device now.");
      ImGui::TextDisabled("Back it up first if you might want today's data back.");
      ImGui::Spacing();
      if (ImGui::Button("Restore", ImVec2(120, 0))) {
        send(engine, file_, fileName_);
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
  }
}

void SysexTool::drawFirmwareFile() {
  if (ImGui::Button(fw_.empty() ? "Choose the update file..." : "Another file...")) {
    chooseFile(true);
  }
  if (fw_.empty()) return;
  ImGui::Spacing();
  ImGui::TextUnformatted(std::format("{}   {}", fwName_, amount(fw_)).c_str());
  if (fwKind_) {
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "%s: %s", fwKind_->device.c_str(),
                       fwKind_->what.c_str());
  } else {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s",
                       "Tormix doesn't know this file. You can still send it, but you choose the port and the pace: "
                       "follow the maker's instructions exactly.");
    ImGui::PopTextWrapPos();
  }
}

void SysexTool::drawFirmware(midi::Engine& engine, const std::vector<Device>& list) {
  if (fw_.empty()) return;
  const bool known = fwKind_.has_value();
  ImGui::Spacing();
  if (sending()) {
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s",
                       "Updating. Keep the device switched on and connected until it restarts.");
    drawProgress("fw");
    return;
  }
  // 1. The device's steps.
  ImGui::PushTextWrapPos(0.0f);
  if (known) ImGui::TextUnformatted(fwKind_->steps.c_str());
  else ImGui::TextUnformatted("Put the device into its update mode as the maker's instructions say.");
  ImGui::PopTextWrapPos();
  ImGui::Spacing();
  // 2. The port: a known device's update port shows up by itself; else the user picks one.
  const Device* port = nullptr;
  if (known && !fwKind_->port.empty()) {
    for (const auto& d : list)
      if (d.out && d.out->name.contains(fwKind_->port)) port = &d;
    if (port) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "Found its update port: %s", port->out->name.c_str());
    else ImGui::TextDisabled("Waiting for its update port \"%s\" to appear...", fwKind_->port.c_str());
  } else {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Port");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(260);
    if (ImGui::BeginCombo("##fwport", fwPort_.empty() ? "choose" : fwPort_.c_str())) {
      for (const auto& d : list)
        if (d.out && ImGui::Selectable(d.name.c_str(), d.out->name == fwPort_)) fwPort_ = d.out->name;
      ImGui::EndCombo();
    }
    for (const auto& d : list)
      if (d.out && d.out->name == fwPort_) port = &d;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200);
    ImGui::SliderInt("##fwgap", &fwGapMs_, 20, 500, "%d ms between messages");
  }
  const int gap = known ? fwKind_->gapMs : fwGapMs_;
  ImGui::TextDisabled("%zu messages, %d ms apart: about %.0f seconds", fw_.size(), gap,
                      midi::backups::sendSeconds(fw_, gap));
  ImGui::Spacing();
  // 3. Confirm, then send.
  ImGui::Checkbox("I've done the steps above; the device stays on and connected until it restarts", &fwReady_);
  ImGui::BeginDisabled(!port || !fwReady_);
  if (ImGui::Button("Start the update...", ImVec2(180, 0))) ImGui::OpenPopup("Update the firmware?");
  ImGui::EndDisabled();
  if (ImGui::BeginPopupModal("Update the firmware?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(std::format("Send {} to {}?", fwName_, port ? port->name : std::string("?")).c_str());
    ImGui::TextUnformatted("Don't switch the device off or unplug it while it updates.");
    if (!known) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateWarning), "%s",
                                   "Tormix doesn't know this firmware: you answer for the port and the pace.");
    ImGui::Spacing();
    if (ImGui::Button("Update", ImVec2(120, 0)) && port) {
      startSend(engine, *port->out, fw_, gap, fwName_, true);
      fwReady_ = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

void SysexTool::drawOpen() {
  if (ImGui::Button(file_.empty() ? "Choose a .syx file..." : "Another file...")) chooseFile();
  if (file_.empty()) return;
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(fileName_.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s", amount(file_).c_str());
  ImGui::Spacing();
  if (midi::soundimport::recognise(file_)) drawImport("##importFile", file_, {});
  else ImGui::TextDisabled("No sound names in it that Tormix can read.");
}

void SysexTool::drawImport(const char* id, std::span<const midi::Message> msgs, const std::string& devicePort) {
  const auto found = midi::soundimport::recognise(msgs);
  if (!found || !onImport) return;
  ImGui::PushID(id);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "%s: %s", found->device.c_str(),
                     found->what.c_str());
  if (ImGui::Button("Import the sound names...")) {
    importBank_ = -1;
    ImGui::OpenPopup("##import");
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Their names in Tormix's instrument list, to pick by name on a track");
  if (ImGui::BeginPopup("##import")) {
    // Where it belongs, when the dump doesn't say (one D-05 user bank: which one).
    if (!found->banks.empty()) {
      ImGui::TextUnformatted(found->bankQuestion.c_str());
      for (std::size_t i = 0; i < found->banks.size(); ++i) {
        if (i) ImGui::SameLine(0, 1);
        if (ui::segment(std::format("{}##bank", found->banks[i]).c_str(), importBank_ == static_cast<int>(i), theme::kControlOn,
                        i == 0 ? ui::Seg::First : i + 1 == found->banks.size() ? ui::Seg::Last : ui::Seg::Middle))
          importBank_ = static_cast<int>(i);
      }
      ImGui::Spacing();
    }
    const auto* existing = profileById ? profileById(found->profileId) : nullptr;
    auto prof = found->banks.empty() || importBank_ >= 0
                    ? midi::soundimport::read(msgs, existing, {.bank = importBank_})
                    : std::expected<midi::InstrumentProfile, std::string>(std::unexpected(std::string{}));
    if (!found->banks.empty() && importBank_ < 0) {
      ImGui::TextDisabled("Choose the bank to see what it imports.");
      if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    } else if (!prof) {
      ImGui::TextUnformatted(std::format("Can't import: {}", prof.error()).c_str());
      if (ImGui::Button("OK")) ImGui::CloseCurrentPopup();
    } else {
      // A preview: the names this dump brings (for a bank, that bank's).
      std::vector<std::string> fresh;
      if (!prof->scenes.names.empty()) fresh = prof->scenes.names;
      for (const auto& p : prof->patches)
        if (found->banks.empty() || p.bankLsb == importBank_) fresh.push_back(p.name);
      ImGui::TextUnformatted(
          (found->banks.empty() ? std::format("{} sounds as \"{}\"", fresh.size(), prof->name)
                                : std::format("{} sounds into {} of \"{}\" (the rest is kept)", fresh.size(),
                                              found->banks[static_cast<std::size_t>(importBank_)], prof->name))
              .c_str());
      std::string names;
      for (std::size_t i = 0; i < fresh.size() && i < 6; ++i) names += (i ? ", " : "") + fresh[i];
      ImGui::TextDisabled("%s ...", names.c_str());
      ImGui::Spacing();
      ImGui::TextDisabled("Saved in Tormix's instrument list: pick it as a track's instrument.");
      if (!devicePort.empty()) ImGui::TextDisabled("Tracks on %s get it by default.", devicePort.c_str());
      ImGui::Spacing();
      if (ImGui::Button("Import")) {
        status_ = onImport(std::move(*prof), devicePort);
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::PopID();
}

void SysexTool::drawDetails(midi::Engine& engine) {
  // A request typed in hex (from the device's manual).
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Request");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70);
  const bool enter = ImGui::InputText("##req", request_.data(), request_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("A SysEx message in hex, F0 ... F7: e.g. a dump request from the manual");
  ImGui::SameLine();
  ImGui::BeginDisabled(!out_ || sending());
  if (ImGui::Button("Send", ImVec2(-FLT_MIN, 0)) || (enter && out_ && !sending())) {
    auto bytes = midi::sysex::parseHex(request_.data());
    if (!bytes) status_ = bytes.error();
    else if (bytes->size() < 2 || bytes->front() != 0xF0 || bytes->back() != 0xF7)
      status_ = "A SysEx message starts with F0 and ends with F7";
    else {
      midi::Message m;
      m.bytes = std::move(*bytes);
      send(engine, {m}, "the request");
    }
  }
  ImGui::EndDisabled();

  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Pace");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(180);
  ImGui::SliderInt("##pace", &delayMs_, 0, 200, "%d ms between messages");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("When sending many messages. Older devices need 20-50 ms to store each one");

  // What was received.
  if (ImGui::BeginTable("##msgs", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersOuter,
                        ImVec2(0, 8 * ImGui::GetTextLineHeightWithSpacing()))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Received", ImGuiTableColumnFlags_WidthFixed, 70);
    ImGui::TableSetupColumn("What");
    ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 180);
    ImGui::TableHeadersRow();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(received_.size()));
    while (clip.Step())
      for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
        const auto& m = received_[static_cast<std::size_t>(i)];
        const auto info = midi::sysex::describe(m);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::Selectable(std::format("{}##row", i + 1).c_str(), selected_ == i, ImGuiSelectableFlags_SpanAllColumns))
          selected_ = selected_ == i ? -1 : i;
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(std::format("{}: {}", info.manufacturer, info.what).c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", midi::sysex::hex(m.bytes, 5).c_str());
      }
    ImGui::EndTable();
  }
  if (selected_ >= 0 && static_cast<std::size_t>(selected_) < received_.size()) {
    const auto text = midi::sysex::hex(received_[static_cast<std::size_t>(selected_)].bytes);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", text.c_str());
    ImGui::PopTextWrapPos();
    if (ImGui::SmallButton("Copy to Request")) setRequest(text);
  }
}

}  // namespace tormix::desktop
