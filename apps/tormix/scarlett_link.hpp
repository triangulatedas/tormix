#pragma once
// The Focusrite Scarlett as the mixer's ADAT expander, read over USB on a background
// thread: its levels (about 20 per second) and every 2 s its clock, routing and standalone
// mode. Read-only. Lets go of the device while Focusrite Control runs.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "tormix/scarlett2/protocol.hpp"

namespace tormix::desktop {

struct ScarlettStatus {
  enum class State : std::uint8_t { Off, NotFound, Connected, Paused, Failed };
  State state = State::Off;
  std::string message;     // NotFound/Failed: why; Paused: the program holding it
  const scarlett2::Model* model = nullptr;
  std::uint32_t firmware = 0;
  bool locked = false;
  bool standalone = false;
  std::vector<int> routing;            // source flat index per destination (-1 unknown)
  std::vector<float> sourceLevel;      // linear 0..1 per source flat index
};

class ScarlettLink {
 public:
  ScarlettLink();
  ~ScarlettLink();
  ScarlettLink(const ScarlettLink&) = delete;
  ScarlettLink& operator=(const ScarlettLink&) = delete;

  void setEnabled(bool on);
  [[nodiscard]] ScarlettStatus status() const;

 private:
  void run();
  bool sleepFor(std::chrono::milliseconds d);  // false when stopping

  mutable std::mutex m_;
  std::condition_variable cv_;
  bool stop_ = false;
  bool enabled_ = false;
  ScarlettStatus status_;
  std::thread thread_;
};

// The mixer's ADAT channel -> the Scarlett ADAT output feeding it (0-based), if any.
// `adatChannel` is 1-based ("ADAT 3" = 3); `mixerAdatFirst` the setting (1 or 9).
[[nodiscard]] std::optional<int> scarlettAdatOut(int adatChannel, int mixerAdatFirst);

}  // namespace tormix::desktop
