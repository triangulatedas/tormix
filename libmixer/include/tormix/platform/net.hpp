#pragma once
// Minimal blocking TCP/UDP sockets with timeouts (POSIX + Winsock).

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

#include "tormix/mixer/types.hpp"

namespace tormix::platform {

class Socket {
 public:
  Socket() = default;
  ~Socket();
  Socket(Socket&& other) noexcept;
  Socket& operator=(Socket&& other) noexcept;
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;

  [[nodiscard]] bool valid() const { return fd_ != kInvalid; }
  void close();

  // Returns 0 bytes on timeout; an error if the peer closed or the socket failed.
  std::expected<std::size_t, Error> recv(std::span<std::byte> buffer, std::chrono::milliseconds timeout);

 protected:
#if defined(_WIN32)
  using Handle = std::uintptr_t;
  static constexpr Handle kInvalid = ~Handle{0};
#else
  using Handle = int;
  static constexpr Handle kInvalid = -1;
#endif
  explicit Socket(Handle fd) : fd_(fd) {}
  Handle fd_ = kInvalid;
};

class TcpSocket : public Socket {
 public:
  TcpSocket() = default;
  static std::expected<TcpSocket, Error> connect(const std::string& host, std::uint16_t port,
                                                 std::chrono::milliseconds timeout);
  std::expected<void, Error> sendAll(std::span<const std::byte> data);

 private:
  using Socket::Socket;
};

class UdpSocket : public Socket {
 public:
  UdpSocket() = default;
  static std::expected<UdpSocket, Error> bindLoopback();  // ephemeral port on 127.0.0.1
  // `port` on every address, shared with other programs listening there (announcements).
  static std::expected<UdpSocket, Error> bindShared(std::uint16_t port);
  [[nodiscard]] std::uint16_t port() const { return port_; }
  // As recv(), but a datagram another computer sent is thrown away (0 bytes).
  std::expected<std::size_t, Error> recvLocal(std::span<std::byte> buffer, std::chrono::milliseconds timeout);

 private:
  using Socket::Socket;
  std::uint16_t port_ = 0;
};

}  // namespace tormix::platform
