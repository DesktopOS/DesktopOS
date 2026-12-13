/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Listening for a saved guest's servers
 *   Desktop Machines Service
 **********************************************************/
#include "servers.h"
#include <arpa/inet.h>
#include <base/files.h>
#include <base/log.h>
#include <base/readiness.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace desktop::machines::service {
namespace {

// The connections a listener may hold before they are taken, and the most bytes moved in one
// message or one write.
constexpr int kBacklog = 16;
constexpr size_t kMessage = 64 << 10;

// A connection the service took for a saved guest, and the monitor's session for it, between which
// bytes are moved both ways until both have ended. Each side's end of sending is passed on: as an
// empty message on the session, and as a shutdown of the socket.
class Relay : public std::enable_shared_from_this<Relay> {
public:
  Relay(base::Executor &executor, int socket, EventHandle readiness, base::Channel session)
      : executor_(executor), socket_(socket), readiness_(readiness), session_(std::move(session)) {}

  ~Relay() {
    (void)base::handleClose(readiness_);
    close(socket_);
  }

  void start() {
    executor_.spawn(fromHost(shared_from_this()));
    executor_.spawn(fromGuest(shared_from_this()));
  }

private:
  // Waits until the socket is ready for `bits`, or has failed.
  base::Async<bool> wait(uint32_t bits) {
    auto status = co_await base::Awaitable(executor_, readiness_, base::readinessSignals(bits));
    co_return (status == SystemCallError::kSuccess) && !ended_;
  }

  // Writes `bytes` to the session, or an empty message for none, waiting for room.
  base::Async<bool> toSession(const char *bytes, size_t size) {
    for (;;) {
      auto error = base::channelWrite(session_.handle(), bytes, size, nullptr, 0);
      if (error == SystemCallError::kSuccess) {
        co_return true;
      }
      if (error != SystemCallError::kNotReady) {
        co_return false;
      }
      (void)co_await base::Awaitable(executor_, session_.handle(),
                                     kSignalWritable | kSignalPeerClosed);
      if (ended_) {
        co_return false;
      }
    }
  }

  base::Task fromHost(std::shared_ptr<Relay> self) {
    std::string buffer(kMessage, '\0');
    while (!ended_) {
      auto count = ::recv(socket_, buffer.data(), buffer.size(), 0);
      if ((count < 0) && ((errno == EAGAIN) || (errno == EWOULDBLOCK))) {
        if (!co_await wait(base::kReadinessReadable)) {
          break;
        }
        continue;
      }
      if (count <= 0) {
        // The peer's end of sending, or a failure, which ends it too. The session is told, and
        // the guest's side goes on until it ends.
        if ((count < 0) || !co_await toSession(nullptr, 0)) {
          end();
        }
        co_return;
      }
      if (!co_await toSession(buffer.data(), static_cast<size_t>(count))) {
        break;
      }
    }
    end();
  }

  base::Task fromGuest(std::shared_ptr<Relay> self) {
    std::string buffer(kMessage, '\0');
    while (!ended_) {
      ChannelReceiveArguments arguments = {};
      arguments.bytes = buffer.data();
      arguments.size = buffer.size();
      arguments.mode = ChannelReadMode::kPartial;
      auto error = base::channelReceive(session_.handle(), &arguments);
      if (error == SystemCallError::kNotReady) {
        (void)co_await base::Awaitable(executor_, session_.handle());
        continue;
      }
      if (error != SystemCallError::kSuccess) {
        break;
      }
      if (!arguments.size) {
        // An empty message, which a partial read never takes: the guest's end of sending.
        size_t none = 0;
        size_t handles = 0;
        (void)base::channelRead(session_.handle(), nullptr, &none, nullptr, &handles);
        (void)::shutdown(socket_, SHUT_WR);
        continue;
      }
      for (size_t at = 0; at < arguments.size && !ended_;) {
        auto sent = ::send(socket_, buffer.data() + at, arguments.size - at, MSG_NOSIGNAL);
        if (sent >= 0) {
          at += static_cast<size_t>(sent);
        } else if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) {
          if (!co_await wait(base::kReadinessWritable)) {
            break;
          }
        } else {
          end();
        }
      }
    }
    end();
  }

  // Ends both directions: each side's wait ends as its handle closes, and each coroutine then
  // stops, the last of them closing the socket.
  void end() {
    if (ended_) {
      return;
    }
    ended_ = true;
    (void)::shutdown(socket_, SHUT_RDWR);
    session_ = base::Channel();
    (void)base::handleClose(readiness_);
    readiness_ = EventHandle();
  }

  base::Executor &executor_;
  int socket_;
  EventHandle readiness_;
  base::Channel session_;
  bool ended_ = false;
};
} // namespace

SavedServers::SavedServers(base::Executor &executor, Open open)
    : executor_(executor), open_(std::move(open)) {}

SavedServers::~SavedServers() { close(); }

void SavedServers::listen(const std::vector<uint32_t> &ports) {
  close();
  const auto *files = base::fileOperations();
  for (auto port : ports) {
    for (auto ipv6 : {false, true}) {
      sockaddr_storage address = {};
      socklen_t length = 0;
      if (ipv6) {
        auto *ipv6Address = reinterpret_cast<sockaddr_in6 *>(&address);
        ipv6Address->sin6_family = AF_INET6;
        ipv6Address->sin6_port = htons(static_cast<uint16_t>(port));
        ipv6Address->sin6_addr = in6addr_loopback;
        length = sizeof(sockaddr_in6);
      } else {
        auto *ipv4Address = reinterpret_cast<sockaddr_in *>(&address);
        ipv4Address->sin_family = AF_INET;
        ipv4Address->sin_port = htons(static_cast<uint16_t>(port));
        ipv4Address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        length = sizeof(sockaddr_in);
      }
      Listener listener = {port, ipv6};
      listener.socket =
          ::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      auto error = (listener.socket < 0) ? errno : 0;
      if (!error &&
          (::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), length) ||
           ::listen(listener.socket, kBacklog))) {
        error = errno;
      }
      if (!error) {
        error = (files && files->readinessEvent)
                    ? files->readinessEvent(listener.socket, &listener.readiness)
                    : ENOSYS;
      }
      if (error) {
        base::logWarning("Port %u of Linux's cannot be reached over IPv%d while it is saved: %s.",
                         port, ipv6 ? 6 : 4, strerror(error));
        if (listener.socket >= 0) {
          ::close(listener.socket);
        }
        continue;
      }
      listeners_.push_back(listener);
    }
  }
  if (!listeners_.empty()) {
    executor_.spawn(watch(generation_));
  }
}

void SavedServers::close() {
  generation_ += 1;
  for (auto &listener : listeners_) {
    (void)base::handleClose(listener.readiness);
    ::close(listener.socket);
  }
  listeners_.clear();
}

// Waits for a connection at any listener, then takes every connection waiting, stops listening and
// relays each.
base::Task SavedServers::watch(uint64_t generation) {
  auto port = base::Port::create();
  for (size_t index = 0; index < listeners_.size(); ++index) {
    (void)base::objectWaitAsync(listeners_[index].readiness, port.handle(), index,
                                base::readinessSignals(base::kReadinessReadable), kWaitOnce);
  }
  (void)co_await base::Awaitable(executor_, port.handle());
  if (generation != generation_) {
    co_return;
  }
  struct Taken {
    int socket;
    uint32_t port;
    bool ipv6;
  };
  std::vector<Taken> taken;
  for (auto &listener : listeners_) {
    for (;;) {
      auto socket = ::accept4(listener.socket, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
      if (socket < 0) {
        break;
      }
      taken.push_back({socket, listener.port, listener.ipv6});
    }
  }
  close();
  base::logDebug("Linux resumes for %zu connection(s) to its servers.", taken.size());
  for (const auto &each : taken) {
    accepted(each.socket, each.port, each.ipv6);
  }
}

void SavedServers::accepted(int socket, uint32_t port, bool ipv6) {
  EventHandle readiness;
  const auto *files = base::fileOperations();
  if (!files || !files->readinessEvent || files->readinessEvent(socket, &readiness)) {
    ::close(socket);
    return;
  }
  executor_.spawn(relay(socket, readiness, port, ipv6));
}

base::Task SavedServers::relay(int socket, EventHandle readiness, uint32_t port, bool ipv6) {
  auto [status, session] = co_await open_(port, ipv6);
  if (status != SystemCallError::kSuccess) {
    (void)base::handleClose(readiness);
    ::close(socket);
    co_return;
  }
  std::make_shared<Relay>(executor_, socket, readiness, std::move(session))->start();
}
} // namespace desktop::machines::service
