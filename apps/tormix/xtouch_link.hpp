#pragma once
// The X-Touch's MIDI ports ("X-Touch INT"): opened when the unit is there, reopened when
// it comes back. Messages from it are queued for the UI thread; feedback is sent to it.

#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "tormix/midi/ports.hpp"

namespace tormix::desktop {

class XTouchLink {
 public:
  explicit XTouchLink(bool enabled, std::string portName = "X-Touch INT");
  ~XTouchLink();
  XTouchLink(const XTouchLink&) = delete;
  XTouchLink& operator=(const XTouchLink&) = delete;

  // Call every frame: opens or closes the ports as the unit comes and goes. True when it
  // was just (re)connected, so the surface should send everything again.
  bool poll();
  [[nodiscard]] bool connected() const { return in_ && out_; }
  // Use the controller or not, and on which port; closes the ports when it changes.
  void configure(bool use, const std::string& portName);
  [[nodiscard]] bool inUse() const { return use_; }
  [[nodiscard]] const std::string& portName() const { return name_; }
  // Ports that have both an input and an output of the same name (controller candidates).
  [[nodiscard]] std::vector<std::string> portChoices() const;
  std::vector<midi::Message> take();  // messages from the unit since the last call
  void send(const std::vector<midi::Message>& messages);

 private:
  bool enabled_;     // MIDI allowed at all (not --no-midi)
  bool use_ = false; // the user switched the controller on (and no DAW has it)
  std::string name_;
  std::unique_ptr<midi::Ports> ports_;
  std::unique_ptr<midi::Input> in_;
  std::unique_ptr<midi::Output> out_;
  std::chrono::steady_clock::time_point nextCheck_{}, reconnectAt_{};
  std::mutex mutex_;
  std::vector<midi::Message> queue_;
  std::FILE* log_ = nullptr;  // TORMIX_XTOUCH_LOG=file: every message in and out, for debugging
  std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
  void logMessage(const char* dir, const midi::Message& m);
};

}  // namespace tormix::desktop
