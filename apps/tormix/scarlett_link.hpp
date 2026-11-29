#pragma once
// The Focusrite Scarlett as the mixer's ADAT expander, over USB on a background thread:
// its levels (about 20 per second) and every 2 s its clock, routing and standalone mode.
// Changes only what the user asks for (routing, standalone), one request at a time.
// Lets go of the device while Focusrite Control runs.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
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
  std::string writeError;              // the last change that failed, "" if none
  bool writing = false;                // a change is queued or being sent
};

class ScarlettLink {
 public:
  ScarlettLink();
  ~ScarlettLink();
  ScarlettLink(const ScarlettLink&) = delete;
  ScarlettLink& operator=(const ScarlettLink&) = delete;

  void setEnabled(bool on);
  [[nodiscard]] ScarlettStatus status() const;

  // Changes, sent on the link's thread. `routes`: (destination, source) flat indexes,
  // applied on top of the routing just read back from the device.
  void route(std::vector<std::pair<int, int>> routes);
  void setStandalone(bool on);

 private:
  void run();
  bool sleepFor(std::chrono::milliseconds d);  // false when stopping

  mutable std::mutex m_;
  std::condition_variable cv_;
  bool stop_ = false;
  bool enabled_ = false;
  ScarlettStatus status_;
  std::vector<std::pair<int, int>> pendingRoutes_;
  std::optional<bool> pendingStandalone_;
  std::thread thread_;
};

// The mixer's ADAT channel -> the Scarlett ADAT output feeding it (0-based), if any.
// `adatChannel` is 1-based ("ADAT 3" = 3); `mixerAdatFirst` the setting (1 or 9).
[[nodiscard]] std::optional<int> scarlettAdatOut(int adatChannel, int mixerAdatFirst);

}  // namespace tormix::desktop
