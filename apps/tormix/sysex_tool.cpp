#include "sysex_tool.hpp"

#include <algorithm>
#include <array>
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
  queue_ = std::move(msgs);
  sent_ = 0;
  nextAt_ = ImGui::GetTime();
  status_ = std::format("Sending {}...", what);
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
  if (sent_ >= queue_.size() || !out_) return;
  const double now = ImGui::GetTime();
  while (sent_ < queue_.size() && now >= nextAt_) {
    if (!engine.sendTo(*out_, queue_[sent_])) {
      status_ = std::format("Stopped after {} of {}: the device isn't connected", sent_, queue_.size());
      queue_.clear();
      sent_ = 0;
      return;
    }
    ++sent_;
    nextAt_ += delayMs_ / 1000.0;
    if (nextAt_ < now) nextAt_ = now;  // a slow frame: don't burst to catch up
  }
  if (sent_ == queue_.size()) {
    status_ = std::format("Sent {}", amount(queue_));
    queue_.clear();
    sent_ = 0;
  }
}

void SysexTool::stopAsking(std::string why) {
  asking_.clear();
  status_ = std::move(why);
}

void SysexTool::openFile(const std::string& path) {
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
  file_ = std::move(*msgs);
  fileName_ = path.substr(path.find_last_of('/') + 1);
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
  const bool busy = !queue_.empty() || !asking_.empty();
  if (step_ >= 3 && !dev) step_ = 1;  // the port went away

  // As tall as its content; the width is the user's.
  ImGui::SetNextWindowSize(ImVec2(width_, 0.0f));
  if (!ImGui::Begin("SysEx: get and send device data", open, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    return;
  }
  width_ = std::max(480.0f, ImGui::GetWindowWidth());

  drawSteps(busy);
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  if (step_ == 0) drawWhat();
  else if (mode_ == Mode::Open) drawOpen();
  else if (step_ == 1) drawPort(list);
  else if (step_ == 2) drawType();
  else if (dev && mode_ == Mode::Get) drawGet(engine, *dev);
  else if (dev) drawSend(engine, *dev);

  if (!status_.empty()) {
    ImGui::Spacing();
    ImGui::TextDisabled("%s", status_.c_str());
  }
  ImGui::Spacing();
  if (ImGui::CollapsingHeader("Advanced: messages, a request in hex, pace")) drawDetails(engine);
  ImGui::End();
}

namespace {

// A choice on a wizard page: a full-width row with a title and a line of explanation.
bool choiceRow(const char* id, const std::string& title, const std::string& detail, bool selected) {
  const ImVec2 pad = ImGui::GetStyle().FramePadding;
  const float line = ImGui::GetTextLineHeight();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::PushStyleColor(ImGuiCol_Header, theme::kControlRowActive);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, theme::kControlRowHover);
  const bool clicked = ImGui::Selectable(id, selected, 0, ImVec2(0, 2 * line + 2 * pad.y));
  ImGui::PopStyleColor(2);
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddText(ImVec2(at.x + pad.x, at.y + pad.y), theme::kText, title.c_str());
  dl->AddText(ImVec2(at.x + pad.x, at.y + pad.y + line), theme::kTextMuted, detail.c_str());
  return clicked;
}

void question(const char* text) {
  ImGui::TextUnformatted(text);
  ImGui::Spacing();
}

}  // namespace

std::string SysexTool::typeName() const {
  const auto types = midi::soundimport::deviceTypes();
  return type_ >= 0 && type_ < static_cast<int>(types.size()) ? types[static_cast<std::size_t>(type_)].name
                                                              : std::string("device");
}

void SysexTool::drawSteps(bool busy) {
  std::vector<std::string> labels{"1  What"};
  if (mode_ == Mode::Open) labels.emplace_back("2  File");
  else {
    labels.emplace_back("2  Port");
    labels.emplace_back("3  Device");
    labels.emplace_back(mode_ == Mode::Get ? "4  Get" : "4  Send");
  }
  ImGui::BeginDisabled(busy);
  for (std::size_t i = 0; i < labels.size(); ++i) {
    if (i) ImGui::SameLine(0, 1);
    const bool reachable = static_cast<int>(i) <= step_;
    ImGui::BeginDisabled(!reachable);
    if (ui::segment(std::format("{}##step", labels[i]).c_str(), static_cast<int>(i) == step_, theme::kControlOn,
                    segPos(i, labels.size())))
      step_ = static_cast<int>(i);
    ImGui::EndDisabled();
  }
  ImGui::EndDisabled();
  if (step_ > 0 && !busy) {
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - buttonWidth("Back"));
    if (ImGui::Button("Back")) --step_;
  }
}

void SysexTool::drawWhat() {
  question("What do you want to do?");
  if (choiceRow("##get", "Get data from a device",
                "Tormix asks for it, or you start a dump on the device; then import it as an instrument or save it",
                mode_ == Mode::Get && step_ > 0)) {
    mode_ = Mode::Get;
    step_ = 1;
  }
  if (choiceRow("##send", "Send data to a device", "A .syx file, or what was just received, back to the device",
                mode_ == Mode::Send && step_ > 0)) {
    mode_ = Mode::Send;
    step_ = 1;
  }
  if (choiceRow("##open", "Open a .syx file", "See what a saved dump holds and import its sounds as an instrument",
                mode_ == Mode::Open && step_ > 0)) {
    mode_ = Mode::Open;
    step_ = 1;
  }
}

void SysexTool::drawPort(const std::vector<Device>& list) {
  question(mode_ == Mode::Get ? "Which MIDI port is the device on? (Tormix needs its MIDI out, and its MIDI in to ask)"
                              : "Which MIDI port is the device on?");
  int shown = 0;
  for (const auto& d : list) {
    if (mode_ == Mode::Get ? !d.in : !d.out) continue;
    ++shown;
    const auto& key = d.in.value_or(d.out.value_or(midi::PortRef{})).name;
    const std::string detail = d.in && d.out ? "in and out" : d.in ? "in only: Tormix can't ask, start the dump on the device"
                                                                    : "out only";
    ImGui::PushID(key.c_str());
    if (choiceRow("##port", d.name + (d.hardware ? "" : "   (software)"), detail, key == device_)) {
      if (key != device_) {
        received_.clear();
        identity_.clear();
        selected_ = -1;
        status_.clear();
      }
      device_ = key;
      step_ = 2;
    }
    ImGui::PopID();
  }
  if (shown == 0) ImGui::TextDisabled("No MIDI ports found. Is the interface plugged in?");
}

void SysexTool::drawType() {
  question("Which device is it?");
  const auto types = midi::soundimport::deviceTypes();
  for (std::size_t i = 0; i < types.size(); ++i) {
    const auto& t = types[i];
    std::string detail = mode_ == Mode::Send ? (t.receiveHow.empty() ? "Receives data any time" : t.receiveHow)
                         : t.ask         ? std::format("Tormix asks it for {}", t.ask->what)
                                         : "You start the dump on the device; Tormix shows how";
    ImGui::PushID(static_cast<int>(i));
    if (choiceRow("##type", t.name, detail, type_ == static_cast<int>(i))) {
      type_ = static_cast<int>(i);
      step_ = 3;
    }
    ImGui::PopID();
  }
  if (choiceRow("##unlisted", "Unlisted device",
                mode_ == Mode::Get ? "Any other: start its dump yourself; Tormix keeps what it sends"
                                   : "Any other device",
                type_ < 0)) {
    type_ = -1;
    step_ = 3;
  }
}

void SysexTool::chooseFile() {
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
  ImGui::Text("Get data from the %s on %s", type ? type->name.c_str() : "device", dev.name.c_str());
  ImGui::Spacing();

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
  if (midi::soundimport::recognise(received_)) drawImport("##importGet", received_, dev.name);
  else ImGui::TextDisabled("Tormix can't read these as sounds; save them to keep them.");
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

void SysexTool::drawSend(midi::Engine& engine, const Device& dev) {
  const auto types = midi::soundimport::deviceTypes();
  const auto* type = type_ >= 0 && type_ < static_cast<int>(types.size()) ? &types[static_cast<std::size_t>(type_)] : nullptr;
  ImGui::Text("Send data to the %s on %s", type ? type->name.c_str() : "device", dev.name.c_str());
  ImGui::Spacing();
  if (type && !type->receiveHow.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("First, %s", type->receiveHow.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
  }
  const bool busy = !queue_.empty();
  if (busy) {
    ImGui::ProgressBar(static_cast<float>(sent_) / static_cast<float>(queue_.size()), ImVec2(-70, 0),
                       std::format("{} / {}", sent_, queue_.size()).c_str());
    ImGui::SameLine();
    if (ImGui::Button("Stop", ImVec2(-FLT_MIN, 0))) {
      status_ = std::format("Stopped after {} of {}", sent_, queue_.size());
      queue_.clear();
      sent_ = 0;
    }
    return;
  }
  question("Which file?");
  if (ImGui::Button(file_.empty() ? "Choose .syx file..." : "Choose another file...")) chooseFile();
  if (!file_.empty()) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(fileName_.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", amount(file_).c_str());
    if (const auto found = midi::soundimport::recognise(file_))
      ImGui::TextDisabled("%s: %s", found->device.c_str(), found->what.c_str());
    if (ImGui::Button(std::format("Send it to the {}", type ? type->name : dev.name).c_str())) send(engine, file_, fileName_);
  }
  if (!received_.empty()) {
    ImGui::Spacing();
    if (ImGui::Button(std::format("Send back what was received ({})", amount(received_)).c_str()))
      send(engine, received_, amount(received_));
  }
}

void SysexTool::drawOpen() {
  question("Which file?");
  if (ImGui::Button(file_.empty() ? "Choose .syx file..." : "Choose another file...")) chooseFile();
  if (file_.empty()) return;
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(fileName_.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s", amount(file_).c_str());
  ImGui::Spacing();
  if (midi::soundimport::recognise(file_)) drawImport("##importFile", file_, {});
  else ImGui::TextDisabled("Tormix can't read these as sounds (supported: Boss GX-700, Roland GR-55, D-05 and U-110, Alesis MidiVerb 4).");
}

void SysexTool::drawImport(const char* id, std::span<const midi::Message> msgs, const std::string& devicePort) {
  const auto found = midi::soundimport::recognise(msgs);
  if (!found || !onImport) return;
  ImGui::PushID(id);
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kStateOnText), "%s: %s", found->device.c_str(),
                     found->what.c_str());
  if (ImGui::Button("Import as instrument...")) {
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
  ImGui::BeginDisabled(!out_ || !queue_.empty());
  if (ImGui::Button("Send", ImVec2(-FLT_MIN, 0)) || (enter && out_ && queue_.empty())) {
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
