// The session bus connections and their thread (shell_linux.hpp).

#include <SDL3/SDL.h>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

#include "shell_linux.hpp"

extern char** environ;

namespace tormix::desktop {

namespace {

// A notification's default action (clicked): the window, for one of ours.
int actionInvoked(sd_bus_message* m, void* self, sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  std::uint32_t id = 0;
  const char* action = nullptr;
  if (sd_bus_message_read(m, "us", &id, &action) < 0) return 0;
  if (s->notifications.contains(id)) s->runOnMain(&Service::reopen);
  return 0;
}

// The token for a click on a notification (it comes just before ActionInvoked): for raiseWindow().
int notificationToken(sd_bus_message* m, void* self, sd_bus_error*) {
  auto* s = static_cast<Service*>(self);
  std::uint32_t id = 0;
  const char* token = nullptr;
  if (sd_bus_message_read(m, "us", &id, &token) < 0 || !s->notifications.contains(id)) return 0;
  std::lock_guard lock(s->mutex);
  s->activationToken = token;
  return 0;
}

// A deadline of sd-bus's (CLOCK_MONOTONIC, microseconds) as poll()'s timeout; -1 for none.
int pollTimeout(std::uint64_t until) {
  if (until == UINT64_MAX) return -1;
  const auto now = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  return until <= now ? 0 : static_cast<int>(std::min<std::uint64_t>((until - now + 999) / 1000, 60'000));
}

}  // namespace

void onMain(std::function<void()> f) {
  if (!f) return;
  auto* heap = new std::function<void()>(std::move(f));
  const auto run = [](void* data) {
    auto* fn = static_cast<std::function<void()>*>(data);
    (*fn)();
    delete fn;
  };
  if (!SDL_RunOnMainThread(run, heap, false)) delete heap;
}

void launch(const std::vector<std::string>& args) {
  if (args.empty()) return;
  std::vector<char*> argv;
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  pid_t pid = 0;
  if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) return;
  // Watched by the bus thread, which collects it when it ends.
  // The syscall itself: glibc 2.43's <sys/pidfd.h> declares pidfd_open without extern "C".
  const int fd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
  if (fd < 0) return;  // a kernel without pidfds (before 5.3): it stays a zombie until Tormix ends
  auto& s = Service::get();
  s.post([&s, fd] { s.children_.push_back(fd); });
}

Service& Service::get() {
  static Service s;
  return s;
}

Service::Service() : wake_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)), thread_([this](std::stop_token st) { run(st); }) {}

Service::~Service() {
  thread_.request_stop();  // wakes run()
  if (thread_.joinable()) thread_.join();
  if (wake_ >= 0) close(wake_);
}

void Service::wakeUp() {
  const std::uint64_t one = 1;
  (void)!write(wake_, &one, sizeof one);  // `!`: GCC ignores a bare (void) with _FORTIFY_SOURCE; a full counter is awake anyway
}

void Service::post(std::function<void()> f) {
  {
    std::lock_guard lock(mutex);
    queue_.push_back(std::move(f));
  }
  wakeUp();
}

void Service::runOnMain(std::function<void()> Service::* which) {
  std::lock_guard lock(mutex);
  onMain(this->*which);
}

void Service::run(std::stop_token stop) {
  std::stop_callback wakeOnStop(stop, [this] { wakeUp(); });
  if (sd_bus_open_user(&bus) < 0) bus = nullptr;
  if (bus) {
    // Floating slot: it goes with the connection. Without it a click on a notification does nothing.
    (void)sd_bus_match_signal(bus, nullptr, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                              "org.freedesktop.Notifications", "ActionInvoked", actionInvoked, this);
    (void)sd_bus_match_signal(bus, nullptr, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                              "org.freedesktop.Notifications", "ActivationToken", notificationToken, this);
  }
  while (!stop.stop_requested()) {
    std::vector<std::function<void()>> work;
    {
      std::lock_guard lock(mutex);
      work.swap(queue_);
    }
    for (auto& f : work) f();
    std::vector<pollfd> fds{{wake_, POLLIN, 0}};
    std::uint64_t until = UINT64_MAX;
    for (sd_bus** b : {&bus, &trayBus}) {
      if (!*b) continue;
      int r = 0;
      while ((r = sd_bus_process(*b, nullptr)) > 0) {}
      // A broken connection (the session bus went away): its fd would poll as hung up at once,
      // round after round. Without it the features that use it do without; the tray's is
      // opened again when the tray is next asked for.
      if (r < 0) {
        *b = sd_bus_close_unref(*b);
        continue;
      }
      fds.push_back({sd_bus_get_fd(*b), static_cast<short>(sd_bus_get_events(*b)), 0});
      std::uint64_t t = UINT64_MAX;
      if (sd_bus_get_timeout(*b, &t) >= 0) until = std::min(until, t);
    }
    const std::size_t firstChild = fds.size();
    for (const int fd : children_) fds.push_back({fd, POLLIN, 0});
    if (poll(fds.data(), fds.size(), pollTimeout(until)) <= 0) continue;
    if (fds[0].revents & POLLIN) {
      std::uint64_t n = 0;
      (void)!read(wake_, &n, sizeof n);  // only to reset the counter
    }
    // Programs that ended: collected, so they don't stay behind as zombies.
    for (std::size_t i = firstChild; i < fds.size(); ++i) {
      if (!(fds[i].revents & POLLIN)) continue;
      siginfo_t info{};
      (void)waitid(P_PIDFD, static_cast<id_t>(fds[i].fd), &info, WEXITED | WNOHANG);  // it has ended: nothing to wait for
      close(fds[i].fd);
      std::erase(children_, fds[i].fd);
    }
  }
  for (const int fd : children_) close(fd);  // Tormix ends: init takes them over
  sd_bus_flush_close_unref(trayBus);
  sd_bus_flush_close_unref(bus);
}

}  // namespace tormix::desktop
