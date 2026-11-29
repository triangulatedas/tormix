#include "xtouch_link.hpp"

#include <algorithm>
#include <cstdlib>

namespace oqm::desktop {

using namespace std::chrono_literals;

XTouchLink::XTouchLink(bool enabled, std::string portName) : enabled_(enabled), name_(std::move(portName)) {
  if (enabled_) ports_ = std::make_unique<midi::Ports>();
  if (const char* f = std::getenv("OQM_XTOUCH_LOG"); f && *f) log_ = std::fopen(f, "w");
}

XTouchLink::~XTouchLink() {
  in_.reset();  // closes the input before the queue it writes to goes away
  out_.reset();
  if (log_) std::fclose(log_);
}

void XTouchLink::logMessage(const char* dir, const midi::Message& m) {
  if (!log_) return;
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
  std::fprintf(log_, "%9.3f %s %s\n", t, dir, m.describe().c_str());
}

bool XTouchLink::poll() {
  if (!enabled_) return false;
  const auto now = std::chrono::steady_clock::now();
  if (now < nextCheck_) return false;
  nextCheck_ = now + 1s;
  std::vector<midi::PortEvent> events;
  ports_->poll(events);
  auto find = [&](const std::vector<midi::PortInfo>& list) -> const midi::PortInfo* {
    auto it = std::ranges::find_if(list, [&](const midi::PortInfo& p) { return p.ref.name == name_; });
    return it == list.end() ? nullptr : &*it;
  };
  const auto ins = ports_->inputs();
  const auto outs = ports_->outputs();
  const auto* in = find(ins);
  const auto* out = find(outs);
  if (!in || !out) {
    if (connected()) {
      in_.reset();
      out_.reset();
      reconnectAt_ = now + 3s;
    }
    // macOS stops its MIDI server when idle; a client made during that sees nothing again.
    if (now >= reconnectAt_) {
      ports_ = std::make_unique<midi::Ports>();
      reconnectAt_ = now + 3s;
    }
    return false;
  }
  if (connected()) return false;
  auto i = ports_->openInput(in->ref, {.sysex = true, .clock = false, .activeSensing = false}, [this](const midi::Message& m) {
    std::lock_guard lock(mutex_);
    if (queue_.size() < 4096) queue_.push_back(m);
  });
  auto o = ports_->openOutput(out->ref);
  if (!i || !o) return false;
  in_ = std::move(*i);
  out_ = std::move(*o);
  return true;
}

std::vector<midi::Message> XTouchLink::take() {
  std::vector<midi::Message> got;
  {
    std::lock_guard lock(mutex_);
    got = std::exchange(queue_, {});
  }
  for (const auto& m : got) logMessage("in ", m);
  if (log_ && !got.empty()) std::fflush(log_);
  return got;
}

void XTouchLink::send(const std::vector<midi::Message>& messages) {
  if (!out_) return;
  for (const auto& m : messages) {
    out_->send(m);
    logMessage("out", m);
  }
  if (log_ && !messages.empty()) std::fflush(log_);
}

}  // namespace oqm::desktop
