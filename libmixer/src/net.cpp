#include "tormix/platform/net.hpp"

#include <cstring>
#include <format>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace tormix::platform {

namespace {

#if defined(_WIN32)
struct WinsockInit {
  WinsockInit() {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
  }
  ~WinsockInit() { WSACleanup(); }
};
void ensureInit() { static WinsockInit init; }
int lastError() { return WSAGetLastError(); }
void closeHandle(std::uintptr_t fd) { closesocket(static_cast<SOCKET>(fd)); }
int pollOne(std::uintptr_t fd, short events, int timeoutMs) {
  WSAPOLLFD p{static_cast<SOCKET>(fd), events, 0};
  return WSAPoll(&p, 1, timeoutMs);
}
#else
void ensureInit() {}
int lastError() { return errno; }
void closeHandle(int fd) { ::close(fd); }
int pollOne(int fd, short events, int timeoutMs) {
  pollfd p{fd, events, 0};
  return ::poll(&p, 1, timeoutMs);
}
#endif

Error ioError(std::string_view what) {
  return Error{Error::Code::Io, std::format("{} failed (error {})", what, lastError())};
}

void setNonBlocking(auto fd, bool on) {
#if defined(_WIN32)
  u_long mode = on ? 1 : 0;
  ioctlsocket(static_cast<SOCKET>(fd), FIONBIO, &mode);
#else
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
#endif
}

}  // namespace

Socket::~Socket() { close(); }

Socket::Socket(Socket&& other) noexcept : fd_(std::exchange(other.fd_, kInvalid)) {}

Socket& Socket::operator=(Socket&& other) noexcept {
  if (this != &other) {
    close();
    fd_ = std::exchange(other.fd_, kInvalid);
  }
  return *this;
}

void Socket::close() {
  if (fd_ != kInvalid) closeHandle(std::exchange(fd_, kInvalid));
}

std::expected<std::size_t, Error> Socket::recv(std::span<std::byte> buffer, std::chrono::milliseconds timeout) {
  if (!valid()) return std::unexpected(Error{Error::Code::NotConnected, "socket closed"});
  const int ready = pollOne(fd_, POLLIN, static_cast<int>(timeout.count()));
  if (ready < 0) return std::unexpected(ioError("poll"));
  if (ready == 0) return 0;
#if defined(_WIN32)
  const int n = ::recv(static_cast<SOCKET>(fd_), reinterpret_cast<char*>(buffer.data()),
                       static_cast<int>(buffer.size()), 0);
#else
  const auto n = ::recv(fd_, buffer.data(), buffer.size(), 0);
#endif
  if (n == 0) return std::unexpected(Error{Error::Code::Io, "connection closed by peer"});
  if (n < 0) return std::unexpected(ioError("recv"));
  return static_cast<std::size_t>(n);
}

std::expected<TcpSocket, Error> TcpSocket::connect(const std::string& host, std::uint16_t port,
                                                   std::chrono::milliseconds timeout) {
  ensureInit();
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const auto service = std::to_string(port);
  if (const int rc = getaddrinfo(host.c_str(), service.c_str(), &hints, &res); rc != 0)
    return std::unexpected(Error{Error::Code::Io, std::format("cannot resolve {}: {}", host, gai_strerror(rc))});

  Error last{Error::Code::Io, "no addresses"};
  for (auto* ai = res; ai; ai = ai->ai_next) {
    auto fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd == static_cast<decltype(fd)>(kInvalid)) {
      last = ioError("socket");
      continue;
    }
    TcpSocket sock{static_cast<Handle>(fd)};
#if defined(SO_NOSIGPIPE)
    // macOS has no MSG_NOSIGNAL: writing to a connection the other end closed is an error, not a signal.
    const int noSignal = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSignal, sizeof(noSignal));
#endif
    setNonBlocking(fd, true);
    const int rc = ::connect(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen));
    bool connected = rc == 0;
#if defined(_WIN32)
    const bool pending = !connected && lastError() == WSAEWOULDBLOCK;
#else
    const bool pending = !connected && lastError() == EINPROGRESS;
#endif
    if (!connected && !pending) {  // failed at once (no route, refused locally): the next address
      last = ioError(std::format("connect to {}:{}", host, port));
      continue;
    }
    if (!connected) {
      if (pollOne(sock.fd_, POLLOUT, static_cast<int>(timeout.count())) > 0) {
        int err = 0;
        socklen_t len = sizeof(err);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
        connected = err == 0;
        if (!connected) last = Error{Error::Code::Io, std::format("connect to {}:{} refused (error {})", host, port, err)};
      } else {
        last = Error{Error::Code::Io, std::format("connect to {}:{} timed out", host, port)};
      }
    }
    if (connected) {
      setNonBlocking(fd, false);
      int one = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
      freeaddrinfo(res);
      return sock;
    }
  }
  freeaddrinfo(res);
  return std::unexpected(last);
}

std::expected<void, Error> TcpSocket::sendAll(std::span<const std::byte> data) {
  if (!valid()) return std::unexpected(Error{Error::Code::NotConnected, "socket closed"});
  std::size_t sent = 0;
  while (sent < data.size()) {
#if defined(_WIN32)
    const int n = ::send(static_cast<SOCKET>(fd_), reinterpret_cast<const char*>(data.data() + sent),
                         static_cast<int>(data.size() - sent), 0);
#elif defined(MSG_NOSIGNAL)
    const auto n = ::send(fd_, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
#else
    const auto n = ::send(fd_, data.data() + sent, data.size() - sent, 0);
#endif
    if (n <= 0) return std::unexpected(ioError("send"));
    sent += static_cast<std::size_t>(n);
  }
  return {};
}

std::expected<UdpSocket, Error> UdpSocket::bindLoopback() {
  ensureInit();
  auto fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd == static_cast<decltype(fd)>(kInvalid)) return std::unexpected(ioError("socket"));
  UdpSocket sock{static_cast<Handle>(fd)};
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return std::unexpected(ioError("bind"));
  socklen_t len = sizeof(addr);
  if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return std::unexpected(ioError("getsockname"));
  sock.port_ = ntohs(addr.sin_port);
  return sock;
}

namespace {
// Whether `address` is this computer's: only then can a socket be bound to it.
bool isThisComputer(sockaddr_in address) {
  auto fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd == static_cast<decltype(fd)>(-1)) return false;
  address.sin_port = 0;
  const bool own = ::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
  closeHandle(fd);
  return own;
}
}  // namespace

std::expected<std::size_t, Error> UdpSocket::recvLocal(std::span<std::byte> buffer, std::chrono::milliseconds timeout) {
  if (!valid()) return std::unexpected(Error{Error::Code::NotConnected, "socket closed"});
  const int ready = pollOne(fd_, POLLIN, static_cast<int>(timeout.count()));
  if (ready < 0) return std::unexpected(ioError("poll"));
  if (ready == 0) return 0;
  sockaddr_in from{};
  socklen_t len = sizeof(from);
#if defined(_WIN32)
  const int n = ::recvfrom(static_cast<SOCKET>(fd_), reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0,
                           reinterpret_cast<sockaddr*>(&from), &len);
#else
  const auto n = ::recvfrom(fd_, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&from), &len);
#endif
  if (n < 0) return std::unexpected(ioError("recvfrom"));
  return isThisComputer(from) ? static_cast<std::size_t>(n) : 0;
}

std::expected<UdpSocket, Error> UdpSocket::bindShared(std::uint16_t port) {
  ensureInit();
  auto fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd == static_cast<decltype(fd)>(kInvalid)) return std::unexpected(ioError("socket"));
  UdpSocket sock{static_cast<Handle>(fd)};
  int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
#if defined(SO_REUSEPORT)
  setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&on), sizeof(on));
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return std::unexpected(ioError("bind"));
  sock.port_ = port;
  return sock;
}

}  // namespace tormix::platform
