#include "scarlett_link.hpp"

#include <algorithm>
#include <format>
#include <memory>

#include "tormix/backends/registry.hpp"
#include "tormix/platform/processes.hpp"
#include "tormix/scarlett2/client.hpp"

namespace tormix::desktop {

using namespace std::chrono_literals;
namespace s2 = tormix::scarlett2;

std::optional<int> scarlettAdatOut(int adatChannel, int mixerAdatFirst) {
  const int out = adatChannel - mixerAdatFirst;
  if (out < 0 || out >= 8) return std::nullopt;
  return out;
}

ScarlettLink::ScarlettLink() : thread_([this] { run(); }) {}

ScarlettLink::~ScarlettLink() {
  {
    std::lock_guard lock(m_);
    stop_ = true;
  }
  cv_.notify_all();
  thread_.join();
}

void ScarlettLink::setEnabled(bool on) {
  {
    std::lock_guard lock(m_);
    if (enabled_ == on) return;
    enabled_ = on;
  }
  cv_.notify_all();
}

ScarlettStatus ScarlettLink::status() const {
  std::lock_guard lock(m_);
  return status_;
}

void ScarlettLink::route(std::vector<std::pair<int, int>> routes) {
  {
    std::lock_guard lock(m_);
    pendingRoutes_.insert(pendingRoutes_.end(), routes.begin(), routes.end());
    status_.writing = true;
    status_.writeError.clear();
  }
  cv_.notify_all();
}

void ScarlettLink::setStandalone(bool on) {
  {
    std::lock_guard lock(m_);
    pendingStandalone_ = on;
    status_.writing = true;
    status_.writeError.clear();
  }
  cv_.notify_all();
}

bool ScarlettLink::sleepFor(std::chrono::milliseconds d) {
  std::unique_lock lock(m_);
  cv_.wait_for(lock, d, [&] { return stop_ || !pendingRoutes_.empty() || pendingStandalone_; });
  return !stop_;
}

namespace {

// The program holding the Scarlett's control interface (Focusrite Control), or "".
std::string holder() {
  const auto* desc = tormix::backends::findBackend("scarlett2");
  if (!desc) return {};
  const auto processes = tormix::platform::listProcesses();
  for (const auto& r : tormix::platform::checkRules(desc->processRules, processes))
    if (!r.ok) return r.rule->displayName;
  return {};
}

}  // namespace

void ScarlettLink::run() {
  std::optional<s2::UsbDevice> dev;
  std::unique_ptr<s2::Client> client;
  auto close = [&] {
    client.reset();
    dev.reset();
  };
  auto setState = [&](ScarlettStatus::State st, std::string message) {
    std::lock_guard lock(m_);
    // Changes asked for while the device is away are dropped, not sent later by surprise.
    const bool dropped = !pendingRoutes_.empty() || pendingStandalone_;
    pendingRoutes_.clear();
    pendingStandalone_.reset();
    status_ = ScarlettStatus{};
    status_.state = st;
    status_.message = std::move(message);
    if (dropped) status_.writeError = "not sent: the Scarlett isn't connected";
  };

  auto lastSlow = std::chrono::steady_clock::time_point{};
  while (true) {
    bool enabled = false;
    {
      std::lock_guard lock(m_);
      if (stop_) break;
      enabled = enabled_;
    }
    if (!enabled) {
      close();
      setState(ScarlettStatus::State::Off, {});
      std::unique_lock lock(m_);
      cv_.wait(lock, [&] { return stop_ || enabled_; });
      continue;
    }

    const auto now = std::chrono::steady_clock::now();
    const bool slow = now - lastSlow >= 2s;

    // Step aside for Focusrite Control (checked with the slow reads).
    if (slow) {
      if (auto h = holder(); !h.empty()) {
        close();
        setState(ScarlettStatus::State::Paused, h);
        lastSlow = now;
        if (!sleepFor(2s)) break;
        continue;
      }
    }

    if (!client) {
      auto opened = s2::openUsb();
      if (!opened) {
        setState(ScarlettStatus::State::NotFound, opened.error());
        lastSlow = now;
        if (!sleepFor(2s)) break;
        continue;
      }
      dev = std::move(*opened);
      client = std::make_unique<s2::Client>(*dev->transport, *dev->model);
      if (auto r = client->init(); !r) {
        close();
        setState(ScarlettStatus::State::Failed, r.error());
        lastSlow = now;
        if (!sleepFor(2s)) break;
        continue;
      }
      std::lock_guard lock(m_);
      status_ = ScarlettStatus{};
      status_.state = ScarlettStatus::State::Connected;
      status_.model = dev->model;
      status_.firmware = client->firmware();
      lastSlow = {};  // read routing right away
      continue;
    }

    const auto& model = *dev->model;
    std::string error;

    // Changes the user asked for. Routing: re-read first, so only the asked-for
    // destinations change, then read back.
    std::vector<std::pair<int, int>> routes;
    std::optional<bool> wantStandalone;
    {
      std::lock_guard lock(m_);
      routes.swap(pendingRoutes_);
      wantStandalone = std::exchange(pendingStandalone_, std::nullopt);
    }
    if (!routes.empty() || wantStandalone) {
      std::string writeError;
      client->allowWrites(true);
      if (!routes.empty()) {
        if (auto cur = client->getRouting(); !cur) {
          error = "routing: " + cur.error();
        } else {
          for (auto [dst, src] : routes)
            if (dst >= 0 && static_cast<std::size_t>(dst) < cur->size()) (*cur)[static_cast<std::size_t>(dst)] = src;
          if (auto r = client->setRouting(*cur); !r) writeError = r.error();
        }
      }
      if (wantStandalone && error.empty() && writeError.empty())
        if (auto r = client->setStandalone(*wantStandalone); !r) writeError = r.error();
      client->allowWrites(false);
      {
        std::lock_guard lock(m_);
        status_.writeError = writeError;
        status_.writing = !pendingRoutes_.empty() || pendingStandalone_.has_value();
      }
      lastSlow = {};  // read the result back right away
    }
    const bool slowNow = slow || lastSlow == std::chrono::steady_clock::time_point{};
    if (error.empty() && slowNow) {
      lastSlow = now;
      auto sync = client->getSync();
      auto routing = client->getRouting();
      auto standalone = client->getData(model.config.standalone, 1);
      if (!sync) error = "clock: " + sync.error();
      else if (!routing) error = "routing: " + routing.error();
      else if (!standalone) error = "standalone: " + standalone.error();
      else {
        std::lock_guard lock(m_);
        status_.locked = *sync;
        status_.routing = std::move(*routing);
        status_.standalone = !standalone->empty() && (*standalone)[0] != 0;
      }
    }
    if (error.empty()) {
      if (auto meters = client->getMeters()) {
        std::lock_guard lock(m_);
        if (!status_.routing.empty()) {
          const auto by = s2::levelsBySource(model, status_.routing, *meters);
          status_.sourceLevel.assign(by.size(), 0.0f);
          for (std::size_t i = 0; i < by.size(); ++i)
            status_.sourceLevel[i] = std::min(1.0f, static_cast<float>(by[i]) / 4095.0f);
        }
      } else {
        error = "levels: " + meters.error();
      }
    }
    if (!error.empty()) {
      // Unplugged, or someone else took it: start over.
      close();
      setState(ScarlettStatus::State::Failed, error);
      if (!sleepFor(2s)) break;
      continue;
    }
    if (!sleepFor(50ms)) break;
  }
  close();
}

}  // namespace tormix::desktop
