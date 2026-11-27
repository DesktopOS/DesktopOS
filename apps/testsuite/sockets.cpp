/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <arpa/inet.h>
#include <base/commandline.h>
#include <base/log.h>
#include <base/system/process.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <network/socket.h>
#include <poll.h>
#include <string>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>

// BSD sockets through the C library and the network service: TCP and UDP over loopback, which need
// nothing outside the guest, and, when the run has a network, a TCP exchange with the echo server
// tools/run.py starts on the host and the addresses connected datagram sockets send from. See
// services/network.md#sockets.
namespace desktop::sockets_test {
namespace {
// Every blocking call in these checks gives up after this long, so a lost wakeup fails a check
// rather than hanging the suite.
constexpr int kTimeoutSeconds = 10;

// QEMU's user-mode network delivers what the guest sends to this address to the host's loopback.
constexpr const char *kHost = "10.0.2.2";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Socket check failed: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

uint8_t patternAt(size_t index) { return static_cast<uint8_t>((index * 131) ^ (index >> 9)); }

// A socket whose blocking calls time out.
int open(int family, int type) {
  auto descriptor = socket(family, type, 0);
  if (descriptor >= 0) {
    timeval limit{kTimeoutSeconds, 0};
    setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    setsockopt(descriptor, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
  }
  return descriptor;
}

// The loopback address in `family`, with `port`.
socklen_t loopback(int family, uint16_t port, sockaddr_storage &address) {
  address = {};
  if (family == AF_INET6) {
    auto &v6 = reinterpret_cast<sockaddr_in6 &>(address);
    v6.sin6_family = AF_INET6;
    v6.sin6_addr = in6addr_loopback;
    v6.sin6_port = htons(port);
    return sizeof(v6);
  }
  auto &v4 = reinterpret_cast<sockaddr_in &>(address);
  v4.sin_family = AF_INET;
  v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  v4.sin_port = htons(port);
  return sizeof(v4);
}

uint16_t portOf(const sockaddr_storage &address) {
  return ntohs(address.ss_family == AF_INET6
                   ? reinterpret_cast<const sockaddr_in6 &>(address).sin6_port
                   : reinterpret_cast<const sockaddr_in &>(address).sin_port);
}

uint16_t localPort(int descriptor) {
  sockaddr_storage address{};
  socklen_t length = sizeof(address);
  if (getsockname(descriptor, reinterpret_cast<sockaddr *>(&address), &length)) {
    return 0;
  }
  return portOf(address);
}

// A listening socket on loopback, its port in `port`.
int listenOn(Checks &checks, int family, int type, uint16_t &port) {
  auto listener = open(family, type);
  sockaddr_storage address;
  auto length = loopback(family, 0, address);
  checks.check(listener >= 0, "socket");
  checks.check(!bind(listener, reinterpret_cast<sockaddr *>(&address), length), "bind");
  checks.check(!listen(listener, 4), "listen");
  port = localPort(listener);
  checks.check(port != 0, "getsockname gave the listener a port");
  return listener;
}

int connectTo(int family, int type, uint16_t port) {
  auto descriptor = open(family, type);
  sockaddr_storage address;
  auto length = loopback(family, port, address);
  if (descriptor >= 0 && connect(descriptor, reinterpret_cast<sockaddr *>(&address), length)) {
    ::close(descriptor);
    return -1;
  }
  return descriptor;
}

// Reads until the end of the stream, checking every byte against the pattern. Returns how many
// arrived, or -1 on an error.
ssize_t drain(int descriptor, size_t &mismatches) {
  std::vector<uint8_t> buffer(5003);
  size_t total = 0;
  for (;;) {
    auto count = recv(descriptor, buffer.data(), buffer.size(), 0);
    if (count < 0) {
      return -1;
    }
    if (!count) {
      return static_cast<ssize_t>(total);
    }
    for (ssize_t index = 0; index < count; ++index) {
      mismatches +=
          buffer[static_cast<size_t>(index)] != patternAt(total + static_cast<size_t>(index));
    }
    total += static_cast<size_t>(count);
  }
}

// Sends `total` bytes of the pattern in uneven pieces. False on an error.
bool sendPattern(int descriptor, size_t total) {
  std::vector<uint8_t> buffer(7919);
  size_t sent = 0;
  while (sent < total) {
    auto count = std::min(buffer.size(), total - sent);
    for (size_t index = 0; index < count; ++index) {
      buffer[index] = patternAt(sent + index);
    }
    auto written = send(descriptor, buffer.data(), count, MSG_NOSIGNAL);
    if (written <= 0) {
      return false;
    }
    sent += static_cast<size_t>(written);
  }
  return true;
}

// A megabyte one way and a reply the other, over a connection on loopback. Large enough that both
// rings fill and wrap many times, so the window reopening as the reader consumes is exercised.
void exchange(Checks &checks, int family) {
  constexpr size_t kTotal = 1 << 20;
  uint16_t port = 0;
  auto listener = listenOn(checks, family, SOCK_STREAM, port);

  auto client = connectTo(family, SOCK_STREAM, port);
  if (!checks.check(client >= 0, "connect over loopback")) {
    ::close(listener);
    return;
  }

  sockaddr_storage peer{};
  socklen_t length = sizeof(peer);
  auto server = accept(listener, reinterpret_cast<sockaddr *>(&peer), &length);
  checks.check(server >= 0, "accept");
  checks.check(peer.ss_family == family && portOf(peer) == localPort(client),
               "accept named the connecting socket");

  sockaddr_storage named{};
  length = sizeof(named);
  checks.check(!getpeername(client, reinterpret_cast<sockaddr *>(&named), &length) &&
                   portOf(named) == port,
               "getpeername named the listener's port");

  struct stat status{};
  checks.check(!fstat(server, &status) && S_ISSOCK(status.st_mode), "fstat reports a socket");

  int noDelay = 1;
  checks.check(!setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay)),
               "TCP_NODELAY");

  // The traffic class, under the family's own name for it. ssh marks its connections this way.
  int level = (family == AF_INET6) ? IPPROTO_IPV6 : IPPROTO_IP;
  int name = (family == AF_INET6) ? IPV6_TCLASS : IP_TOS;
  int trafficClass = 0x48;
  int readBack = 0;
  socklen_t readSize = sizeof(readBack);
  checks.check(!setsockopt(client, level, name, &trafficClass, sizeof(trafficClass)) &&
                   !getsockopt(client, level, name, &readBack, &readSize) && readBack == 0x48,
               "setting the traffic class");

  bool sent = false;
  std::thread sender([&] {
    sent = sendPattern(client, kTotal);
    shutdown(client, SHUT_WR);
  });

  size_t mismatches = 0;
  auto received = drain(server, mismatches);
  sender.join();
  checks.check(sent, "sending a megabyte");
  checks.check(received == static_cast<ssize_t>(kTotal), "receiving a megabyte to the end");
  checks.check(!mismatches, "the megabyte arrived intact");

  // The other direction, then the end of the stream when the server closes.
  checks.check(write(server, "reply", 5) == 5, "write on a socket");
  ::close(server);
  char reply[16] = {};
  checks.check(read(client, reply, sizeof(reply)) == 5 && !memcmp(reply, "reply", 5),
               "read on a socket");
  checks.check(recv(client, reply, sizeof(reply), 0) == 0, "the end of the stream after close");
  ::close(client);
  ::close(listener);
}

// The pages of this process's pagesets, wherever they are mapped, or zero if it cannot say.
uint64_t pagesetCharge() {
  ProcessMemoryInfo info = {};
  if (base::processMemoryInfo(kCurrentProcess, &info) != SystemCallError::kSuccess) {
    return 0;
  }
  return info.pagesetPages + info.pagesetCompressedPages;
}

// A socket's rings are charged to the program that opened it, through its connection to the
// service (Provider.connect), and an accepted socket to the program listening: bytes left unread
// in a loopback connection count here, not in the network service's figures. Rings charged to the
// service would add nothing.
//
// The service frees a closed socket's rings once its connection has drained, which can still be
// happening for an earlier test's while this one measures, so this is tried up to three times and
// one attempt that sees the charge grow by what was written is enough.
void charged(Checks &checks) {
  constexpr size_t kWritten = 512 * 1024;
  constexpr int kAttempts = 3;
  auto counted = false;
  for (int attempt = 0; (attempt < kAttempts) && !counted; ++attempt) {
    auto before = pagesetCharge();
    uint16_t port = 0;
    auto listener = listenOn(checks, AF_INET, SOCK_STREAM, port);
    auto client = connectTo(AF_INET, SOCK_STREAM, port);
    if (!checks.check(client >= 0, "connect over loopback to fill a connection")) {
      ::close(listener);
      return;
    }
    auto server = accept(listener, nullptr, nullptr);
    checks.check(server >= 0, "accept a connection to fill");

    // Written and left unread: what the server's ring has not taken stays in the client's.
    checks.check(sendPattern(client, kWritten), "writing half a megabyte to leave unread");
    auto after = pagesetCharge();
    counted = after >= before + kWritten / 0x1000;
    if (!counted) {
      base::logInfo("Attempt %d: the charge went from %llu to %llu page(s) with %zu bytes unread.",
                    attempt + 1, static_cast<unsigned long long>(before),
                    static_cast<unsigned long long>(after), kWritten);
    }

    ::close(server);
    ::close(client);
    ::close(listener);
    if (!counted) {
      usleep(200000);
    }
  }
  checks.check(counted, "the bytes in a connection's rings were charged to the program");
}

// A connection to a port nothing listens on is refused.
void refused(Checks &checks) {
  auto unused = open(AF_INET, SOCK_STREAM);
  sockaddr_storage address;
  auto length = loopback(AF_INET, 0, address);
  checks.check(!bind(unused, reinterpret_cast<sockaddr *>(&address), length), "bind to port 0");
  auto port = localPort(unused);
  ::close(unused);

  errno = 0;
  auto client = connectTo(AF_INET, SOCK_STREAM, port);
  checks.check(client < 0 && errno == ECONNREFUSED, "a connection to a closed port is refused");
  if (client >= 0) {
    ::close(client);
  }
}

// Nonblocking sockets with poll(): connect in progress, accept with nothing waiting, readiness
// following data, FIONREAD, and switching back to blocking with a receive timeout.
void nonblocking(Checks &checks) {
  uint16_t port = 0;
  auto listener = listenOn(checks, AF_INET, SOCK_STREAM | SOCK_NONBLOCK, port);
  checks.check(accept4(listener, nullptr, nullptr, SOCK_NONBLOCK) < 0 && errno == EAGAIN,
               "accept with nothing waiting");

  auto client = open(AF_INET, SOCK_STREAM | SOCK_NONBLOCK);
  sockaddr_storage address;
  auto length = loopback(AF_INET, port, address);
  auto started = connect(client, reinterpret_cast<sockaddr *>(&address), length);
  checks.check(!started || errno == EINPROGRESS, "a nonblocking connect starts");

  pollfd connecting{client, POLLOUT, 0};
  checks.check(poll(&connecting, 1, kTimeoutSeconds * 1000) == 1 && (connecting.revents & POLLOUT),
               "poll says a connecting socket became writable");
  int error = -1;
  socklen_t size = sizeof(error);
  checks.check(!getsockopt(client, SOL_SOCKET, SO_ERROR, &error, &size) && !error,
               "SO_ERROR is clear once connected");

  pollfd waiting{listener, POLLIN, 0};
  checks.check(poll(&waiting, 1, kTimeoutSeconds * 1000) == 1 && (waiting.revents & POLLIN),
               "poll says a listener has a connection");
  auto server = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK);
  checks.check(server >= 0, "accept after poll");

  char byte = 0;
  checks.check(recv(server, &byte, 1, 0) < 0 && errno == EAGAIN, "a receive with nothing waiting");
  pollfd quiet{server, POLLIN, 0};
  checks.check(poll(&quiet, 1, 0) == 0, "poll says an empty socket is not readable");

  checks.check(send(client, "xyz", 3, 0) == 3, "a nonblocking send");
  pollfd ready{server, POLLIN, 0};
  checks.check(poll(&ready, 1, kTimeoutSeconds * 1000) == 1 && (ready.revents & POLLIN),
               "poll says data arrived");
  int waitingBytes = 0;
  checks.check(!ioctl(server, FIONREAD, &waitingBytes) && waitingBytes == 3, "FIONREAD");
  char three[3];
  checks.check(recv(server, three, 1, MSG_PEEK) == 1 && three[0] == 'x', "MSG_PEEK");
  checks.check(recv(server, three, 3, 0) == 3 && !memcmp(three, "xyz", 3),
               "receiving what poll announced");
  checks.check(poll(&quiet, 1, 0) == 0, "a drained socket is not readable");

  checks.check((fcntl(server, F_GETFL) & O_NONBLOCK) != 0, "F_GETFL reports O_NONBLOCK");
  checks.check(!fcntl(server, F_SETFL, 0) && !(fcntl(server, F_GETFL) & O_NONBLOCK),
               "F_SETFL clears O_NONBLOCK");
  timeval brief{0, 50'000};
  setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &brief, sizeof(brief));
  checks.check(recv(server, &byte, 1, 0) < 0 && errno == EAGAIN,
               "a blocking receive gives up at SO_RCVTIMEO");

  ::close(client);
  pollfd ended{server, POLLIN, 0};
  checks.check(poll(&ended, 1, kTimeoutSeconds * 1000) == 1 && (ended.revents & POLLIN) &&
                   recv(server, &byte, 1, 0) == 0,
               "the peer closing reads as the end of the stream");
  ::close(server);
  ::close(listener);
}

// The way ssh reads a connection: poll() for input, then a nonblocking read, which must find data
// or the end of the stream rather than EAGAIN, while the peer keeps sending in small pieces and
// each read is answered. The answers make the service report on the reading socket's transmit ring
// while its receive ring changes, so a readiness bit it set from a ring the reader had just drained
// would show here as a read failing after poll.
void pollThenRead(Checks &checks) {
  constexpr size_t kTotal = 1 << 20;
  uint16_t port = 0;
  auto listener = listenOn(checks, AF_INET, SOCK_STREAM, port);
  auto client = connectTo(AF_INET, SOCK_STREAM, port);
  auto server = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK);
  if (!checks.check(client >= 0 && server >= 0, "a connection to read after poll")) {
    ::close(client);
    ::close(server);
    ::close(listener);
    return;
  }

  int noDelay = 1;
  setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
  setsockopt(server, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));

  bool sent = true;
  std::thread sender([&] {
    std::vector<uint8_t> buffer(1500);
    size_t done = 0;
    for (size_t piece = 0; done < kTotal; ++piece) {
      auto count = std::min(kTotal - done, 1 + (piece * 389) % buffer.size());
      for (size_t index = 0; index < count; ++index) {
        buffer[index] = patternAt(done + index);
      }
      if (send(client, buffer.data(), count, MSG_NOSIGNAL) != static_cast<ssize_t>(count)) {
        sent = false;
        break;
      }
      done += count;
    }
    shutdown(client, SHUT_WR);
  });

  std::vector<uint8_t> buffer(64 * 1024);
  size_t total = 0;
  size_t mismatches = 0;
  int stale = 0;
  bool ended = false;
  while (!ended) {
    pollfd ready{server, POLLIN, 0};
    if (!checks.check(poll(&ready, 1, kTimeoutSeconds * 1000) == 1 && (ready.revents & POLLIN),
                      "poll says a socket being filled is readable")) {
      break;
    }

    auto count = read(server, buffer.data(), buffer.size());
    if (count < 0) {
      if (errno != EAGAIN) {
        checks.check(false, "a read after poll");
        break;
      }
      ++stale;
      continue;
    }
    if (!count) {
      ended = true;
      break;
    }
    for (ssize_t index = 0; index < count; ++index) {
      mismatches +=
          buffer[static_cast<size_t>(index)] != patternAt(total + static_cast<size_t>(index));
    }
    total += static_cast<size_t>(count);
    (void)send(server, "+", 1, MSG_DONTWAIT | MSG_NOSIGNAL);
  }

  sender.join();
  if (stale) {
    base::logError("%d reads after poll found nothing.", stale);
  }
  checks.check(!stale, "every read after poll found data or the end of the stream");
  checks.check(sent && ended && total == kTotal && !mismatches,
               "everything sent arrived through poll and read");
  ::close(client);
  ::close(server);
  ::close(listener);
}

// The way an event loop serves connections with epoll: a level-triggered listener, and an accepted
// socket watched edge-triggered and read until EAGAIN after each report.
void watched(Checks &checks) {
  uint16_t port = 0;
  auto listener = listenOn(checks, AF_INET, SOCK_STREAM | SOCK_NONBLOCK, port);
  auto set = epoll_create1(EPOLL_CLOEXEC);
  epoll_event interest{};
  interest.events = EPOLLIN;
  interest.data.fd = listener;
  checks.check(set >= 0 && !epoll_ctl(set, EPOLL_CTL_ADD, listener, &interest),
               "an epoll set watches a listener");

  auto client = connectTo(AF_INET, SOCK_STREAM, port);
  epoll_event ready[4];
  checks.check(epoll_wait(set, ready, 4, kTimeoutSeconds * 1000) == 1 &&
                   ready[0].data.fd == listener && (ready[0].events & EPOLLIN),
               "epoll says a listener has a connection");
  auto server = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK);
  checks.check(server >= 0, "accept after epoll");

  interest.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
  interest.data.fd = server;
  checks.check(!epoll_ctl(set, EPOLL_CTL_ADD, server, &interest),
               "an epoll set watches a connection edge-triggered");
  checks.check(epoll_wait(set, ready, 4, 0) == 0, "epoll says nothing is waiting");

  checks.check(send(client, "abc", 3, 0) == 3, "a send to an epoll-watched socket");
  checks.check(epoll_wait(set, ready, 4, kTimeoutSeconds * 1000) == 1 &&
                   ready[0].data.fd == server && ready[0].events == EPOLLIN,
               "epoll says data arrived");
  char buffer[8];
  ssize_t total = 0;
  ssize_t got = 0;
  while ((got = recv(server, buffer, sizeof(buffer), 0)) > 0) {
    total += got;
  }
  checks.check(total == 3 && got < 0 && errno == EAGAIN, "reading what epoll announced");
  checks.check(epoll_wait(set, ready, 4, 0) == 0, "a drained edge-triggered socket is quiet");

  ::close(client);
  checks.check(epoll_wait(set, ready, 4, kTimeoutSeconds * 1000) == 1 &&
                   (ready[0].events & EPOLLIN) && recv(server, buffer, 1, 0) == 0,
               "epoll reports the peer closing as the end of the stream");

  ::close(server);
  ::close(listener);
  ::close(set);
}

void datagrams(Checks &checks) {
  sockaddr_storage address;
  auto length = loopback(AF_INET, 0, address);
  auto first = open(AF_INET, SOCK_DGRAM);
  auto second = open(AF_INET, SOCK_DGRAM);
  checks.check(!bind(first, reinterpret_cast<sockaddr *>(&address), length) &&
                   !bind(second, reinterpret_cast<sockaddr *>(&address), length),
               "binding datagram sockets");
  auto firstPort = localPort(first);
  auto secondPort = localPort(second);

  sockaddr_storage to;
  auto toLength = loopback(AF_INET, secondPort, to);
  checks.check(sendto(first, "ping", 4, 0, reinterpret_cast<sockaddr *>(&to), toLength) == 4,
               "sendto");

  char buffer[64] = {};
  sockaddr_storage from{};
  socklen_t fromLength = sizeof(from);
  checks.check(recvfrom(second, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr *>(&from),
                        &fromLength) == 4 &&
                   !memcmp(buffer, "ping", 4),
               "recvfrom");
  checks.check(fromLength == sizeof(sockaddr_in) && portOf(from) == firstPort,
               "recvfrom named the sender");

  // A large datagram, read short: the rest is discarded and MSG_TRUNC says so.
  std::vector<uint8_t> large(60'000);
  for (size_t index = 0; index < large.size(); ++index) {
    large[index] = patternAt(index);
  }
  checks.check(sendto(first, large.data(), large.size(), 0, reinterpret_cast<sockaddr *>(&to),
                      toLength) == static_cast<ssize_t>(large.size()),
               "sending a 60000-byte datagram");
  pollfd ready{second, POLLIN, 0};
  checks.check(poll(&ready, 1, kTimeoutSeconds * 1000) == 1, "poll says a datagram arrived");
  int next = 0;
  checks.check(!ioctl(second, FIONREAD, &next) && next == 60'000,
               "FIONREAD gives the next datagram's size");
  iovec vector{buffer, sizeof(buffer)};
  msghdr message{};
  message.msg_iov = &vector;
  message.msg_iovlen = 1;
  checks.check(recvmsg(second, &message, 0) == static_cast<ssize_t>(sizeof(buffer)) &&
                   (message.msg_flags & MSG_TRUNC) && !memcmp(buffer, large.data(), sizeof(buffer)),
               "a short read of a datagram truncates it");

  // Connected: send() needs no address, and only the peer's datagrams arrive.
  sockaddr_storage back;
  auto backLength = loopback(AF_INET, firstPort, back);
  checks.check(!connect(second, reinterpret_cast<sockaddr *>(&back), backLength), "connect UDP");
  checks.check(send(second, "pong", 4, 0) == 4, "send on a connected datagram socket");
  checks.check(recv(first, buffer, sizeof(buffer), 0) == 4 && !memcmp(buffer, "pong", 4),
               "receiving from a connected datagram socket");
  checks.check(send(first, "none", 4, 0) < 0 && errno == EDESTADDRREQ,
               "send with no address on an unconnected datagram socket");

  ::close(first);
  ::close(second);
}

// Empty datagrams until the transmit ring's last record ends short of its end by less than a
// record, where the next datagram leaves only a wrap marker: the service must read the marker as
// one, not as a whole record past the end of the ring. Each datagram is taken as it arrives, so
// none is dropped, and the last arriving shows the service lived through the wrap.
void wrappedDatagrams(Checks &checks) {
  sockaddr_storage address;
  auto length = loopback(AF_INET, 0, address);
  auto sender = open(AF_INET, SOCK_DGRAM);
  auto receiver = open(AF_INET, SOCK_DGRAM);
  if (!checks.check(!bind(receiver, reinterpret_cast<sockaddr *>(&address), length),
                    "binding a datagram socket")) {
    ::close(sender);
    ::close(receiver);
    return;
  }

  sockaddr_storage to;
  auto toLength = loopback(AF_INET, localPort(receiver), to);
  using network::datagramSpace;
  using network::kDatagramRingSize;
  constexpr auto kRecords = kDatagramRingSize / datagramSpace(0);
  static_assert(kDatagramRingSize - kRecords * datagramSpace(0) != 0,
                "the records fill the ring exactly, so none wraps");

  char buffer[8];
  auto delivered = true;
  for (uint32_t index = 0; delivered && (index < kRecords); ++index) {
    delivered = (sendto(sender, buffer, 0, 0, reinterpret_cast<sockaddr *>(&to), toLength) == 0) &&
                (recv(receiver, buffer, sizeof(buffer), 0) == 0);
  }
  checks.check(delivered, "sending empty datagrams to the end of the transmit ring");
  checks.check(sendto(sender, "wrap", 4, 0, reinterpret_cast<sockaddr *>(&to), toLength) == 4 &&
                   recv(receiver, buffer, sizeof(buffer), 0) == 4 && !memcmp(buffer, "wrap", 4),
               "a datagram after the transmit ring wraps");

  ::close(sender);
  ::close(receiver);
}

// A short exchange over IPv6 loopback.
void version6(Checks &checks) {
  uint16_t port = 0;
  auto listener = listenOn(checks, AF_INET6, SOCK_STREAM, port);
  auto client = connectTo(AF_INET6, SOCK_STREAM, port);
  if (!checks.check(client >= 0, "connect over IPv6 loopback")) {
    ::close(listener);
    return;
  }
  auto server = accept(listener, nullptr, nullptr);
  char buffer[8] = {};
  checks.check(server >= 0 && send(client, "six", 3, 0) == 3 &&
                   recv(server, buffer, sizeof(buffer), 0) == 3 && !memcmp(buffer, "six", 3),
               "an exchange over IPv6 loopback");
  int only = 0;
  socklen_t size = sizeof(only);
  checks.check(!getsockopt(client, IPPROTO_IPV6, IPV6_V6ONLY, &only, &size) && only == 1,
               "IPv6 sockets are IPv6 only");
  ::close(server);
  ::close(client);
  ::close(listener);
}

// The echo server tools/run.py starts on the host returns whatever it is sent.
void hostEcho(Checks &checks, uint16_t port) {
  constexpr size_t kTotal = 256 * 1024;
  auto client = open(AF_INET, SOCK_STREAM);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  inet_pton(AF_INET, kHost, &address.sin_addr);
  if (!checks.check(!connect(client, reinterpret_cast<sockaddr *>(&address), sizeof(address)),
                    "connecting to the host's echo server")) {
    ::close(client);
    return;
  }

  bool sent = false;
  std::thread sender([&] {
    sent = sendPattern(client, kTotal);
    shutdown(client, SHUT_WR);
  });
  size_t mismatches = 0;
  auto received = drain(client, mismatches);
  sender.join();
  checks.check(sent, "sending to the host");
  checks.check(received == static_cast<ssize_t>(kTotal) && !mismatches,
               "the host echoed everything intact");
  ::close(client);
}

// A connected datagram socket that was never bound is named by the address its route sends from:
// QEMU's lease over IPv4, and over IPv6 one in the prefix QEMU's router advertises. Until
// autoconfiguration has that address there is no route beyond the link, and connecting fails.
void routedSources(Checks &checks) {
  auto v4 = open(AF_INET, SOCK_DGRAM);
  sockaddr_in host{};
  host.sin_family = AF_INET;
  host.sin_port = htons(53);
  inet_pton(AF_INET, kHost, &host.sin_addr);
  in_addr lease{};
  inet_pton(AF_INET, "10.0.2.15", &lease);
  sockaddr_in named{};
  socklen_t length = sizeof(named);
  checks.check(!connect(v4, reinterpret_cast<sockaddr *>(&host), sizeof(host)) &&
                   !getsockname(v4, reinterpret_cast<sockaddr *>(&named), &length) &&
                   named.sin_addr.s_addr == lease.s_addr && named.sin_port,
               "a connected IPv4 datagram socket is named by the lease");
  ::close(v4);

  // A documentation address, which nothing is sent to.
  auto v6 = open(AF_INET6, SOCK_DGRAM);
  sockaddr_in6 beyond{};
  beyond.sin6_family = AF_INET6;
  beyond.sin6_port = htons(53);
  inet_pton(AF_INET6, "2001:db8::1", &beyond.sin6_addr);
  auto connected = false;
  for (int tries = 0; tries < kTimeoutSeconds * 10; ++tries) {
    connected = !connect(v6, reinterpret_cast<sockaddr *>(&beyond), sizeof(beyond));
    if (connected || errno != ENETUNREACH) {
      break;
    }
    usleep(100'000);
  }
  constexpr uint8_t kSitePrefix[8] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0};
  sockaddr_in6 source{};
  length = sizeof(source);
  checks.check(connected && !getsockname(v6, reinterpret_cast<sockaddr *>(&source), &length) &&
                   !memcmp(source.sin6_addr.s6_addr, kSitePrefix, 8) && source.sin6_port,
               "a connected IPv6 datagram socket is named by its autoconfigured address");
  ::close(v6);
}
} // namespace
} // namespace desktop::sockets_test

int useSockets() {
  using namespace desktop::sockets_test;
  Checks checks;
  charged(checks);
  exchange(checks, AF_INET);
  refused(checks);
  nonblocking(checks);
  pollThenRead(checks);
  watched(checks);
  datagrams(checks);
  wrappedDatagrams(checks);
  version6(checks);

  // Only runs with a network attached, which is when tools/run.py starts the server and names its
  // port.
  auto echo = desktop::base::commandLineOption("netecho");
  if (echo && !echo->empty()) {
    hostEcho(checks, static_cast<uint16_t>(strtoul(echo->c_str(), nullptr, 10)));
    routedSources(checks);
  } else if (desktop::base::commandLineOption("nettest") == "required") {
    checks.check(false, "the run attached a network but named no echo server");
  }
  return checks.failures;
}
