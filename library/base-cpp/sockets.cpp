/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sockets in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "sockets.h"

#include <abi-bits/errno.h>
#include <algorithm>
#include <base/registry.h>
#include <base/system/event.h>
#include <base/system/futex.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

namespace desktop::files {
namespace {
// How long a client waits on a notify in progress before checking that the service is still there.
constexpr int64_t kNotifyCheckMicroseconds = 10'000;

int64_t now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return int64_t{time.tv_sec} * 1'000'000 + time.tv_nsec / 1000;
}

// The bytes the iovecs describe, or -1 if they add up to more than a call can report.
ssize_t vectorTotal(const msghdr &message) {
  size_t total = 0;
  for (int index = 0; index < message.msg_iovlen; ++index) {
    auto length = message.msg_iov[index].iov_len;
    if (length > static_cast<size_t>(SSIZE_MAX) - total) {
      return -1;
    }
    total += length;
  }
  return static_cast<ssize_t>(total);
}

// Copies `count` bytes between a ring, from index `at`, and the iovecs, from byte `skip` of them.
template <bool kIntoRing>
void copyVectors(const msghdr &message, size_t skip, uint8_t *ring, uint32_t size, uint32_t at,
                 size_t count) {
  for (int index = 0; index < message.msg_iovlen && count; ++index) {
    auto &vector = message.msg_iov[index];
    if (skip >= vector.iov_len) {
      skip -= vector.iov_len;
      continue;
    }

    auto *bytes = static_cast<uint8_t *>(vector.iov_base) + skip;
    auto step = static_cast<uint32_t>(std::min(count, vector.iov_len - skip));
    if constexpr (kIntoRing) {
      base::ringWrite(ring, size, at, bytes, step);
    } else {
      base::ringRead(ring, size, at, bytes, step);
    }
    at += step;
    count -= step;
    skip = 0;
  }
}

// An address as the ring and the schema carry it: 4 or 6, the address bytes and a host-order port.
struct Endpoint {
  uint8_t family = 0;
  uint8_t address[16] = {};
  uint16_t port = 0;
};

// The endpoint a sockaddr names, for a socket of `family`. Returns an errno.
int toEndpoint(int family, const sockaddr *address, socklen_t length, Endpoint &into) {
  if (!address) {
    return EFAULT;
  }
  if (length < static_cast<socklen_t>(sizeof(sa_family_t))) {
    return EINVAL;
  }
  if (address->sa_family != family) {
    return EAFNOSUPPORT;
  }

  if (family == AF_INET) {
    if (length < static_cast<socklen_t>(sizeof(sockaddr_in))) {
      return EINVAL;
    }
    sockaddr_in given;
    memcpy(&given, address, sizeof(given));
    into.family = 4;
    memcpy(into.address, &given.sin_addr, 4);
    into.port = ntohs(given.sin_port);
    return 0;
  }

  if (length < static_cast<socklen_t>(sizeof(sockaddr_in6))) {
    return EINVAL;
  }
  sockaddr_in6 given;
  memcpy(&given, address, sizeof(given));
  into.family = 6;
  memcpy(into.address, &given.sin6_addr, 16);
  into.port = ntohs(given.sin6_port);
  return 0;
}

void setEndpoint(::Socket::Endpoint::Builder builder, const Endpoint &from) {
  auto address = builder.initAddress();
  if (from.family == 6) {
    address.setIpv6(capnp::Data::Reader(from.address, 16));
  } else {
    address.setIpv4(capnp::Data::Reader(from.address, 4));
  }
  builder.setPort(from.port);
}

Endpoint endpointOf(::Socket::Endpoint::Reader reader) {
  Endpoint endpoint;
  endpoint.port = reader.getPort();
  auto address = reader.getAddress();
  if (address.isIpv6() && address.getIpv6().size() == 16) {
    endpoint.family = 6;
    memcpy(endpoint.address, address.getIpv6().begin(), 16);
  } else if (address.isIpv4() && address.getIpv4().size() == 4) {
    endpoint.family = 4;
    memcpy(endpoint.address, address.getIpv4().begin(), 4);
  }
  return endpoint;
}

// Writes an endpoint as a sockaddr. As POSIX asks, a short buffer gets what fits and `length` the
// size of the whole address.
void fromEndpoint(const Endpoint &from, sockaddr *address, socklen_t capacity, socklen_t *length) {
  sockaddr_storage built{};
  socklen_t size = 0;
  if (from.family == 6) {
    sockaddr_in6 v6{};
    v6.sin6_family = AF_INET6;
    v6.sin6_port = htons(from.port);
    memcpy(&v6.sin6_addr, from.address, 16);
    memcpy(&built, &v6, sizeof(v6));
    size = sizeof(v6);
  } else {
    sockaddr_in v4{};
    v4.sin_family = AF_INET;
    v4.sin_port = htons(from.port);
    memcpy(&v4.sin_addr, from.address, 4);
    memcpy(&built, &v4, sizeof(v4));
    size = sizeof(v4);
  }

  if (address && capacity) {
    memcpy(address, &built, std::min(capacity, size));
  }
  *length = size;
}

// A failed call's errno. The service fails calls with errno values; a channel that has gone means
// the service has.
int errnoOf(SystemCallError status, const base::rpc::Client &transport) {
  if (status == SystemCallError::kPeerClosed || status == SystemCallError::kCanceled ||
      transport.finished()) {
    return ENETDOWN;
  }
  return static_cast<int>(status);
}

int intOption(const void *value, socklen_t length, int &into) {
  if (!value || length < static_cast<socklen_t>(sizeof(int))) {
    return EINVAL;
  }
  memcpy(&into, value, sizeof(int));
  return 0;
}

int putOption(void *value, socklen_t *length, const void *from, socklen_t size) {
  if (!value || !length) {
    return EFAULT;
  }
  auto copied = std::min(*length, size);
  memcpy(value, from, copied);
  *length = copied;
  return 0;
}

int putInt(void *value, socklen_t *length, int from) {
  return putOption(value, length, &from, sizeof(from));
}

bool isReceiveTimeout(int name) { return name == SO_RCVTIMEO || name == SO_RCVTIMEO_OLD; }
bool isSendTimeout(int name) { return name == SO_SNDTIMEO || name == SO_SNDTIMEO_OLD; }

// The header's traffic class, under the name each family's level gives it.
bool isTrafficClass(int level, int name, int family) {
  return (level == IPPROTO_IP && name == IP_TOS && family == AF_INET) ||
         (level == IPPROTO_IPV6 && name == IPV6_TCLASS && family == AF_INET6);
}
} // namespace

SocketData::SocketData(int family, int type, base::Pageset pages, base::Event event)
    : family_(family), type_(type), pages_(std::move(pages)), event_(std::move(event)) {
  auto size = pages_.size();
  mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
  auto *base = reinterpret_cast<uint8_t *>(mapping_.map(
      pages_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));
  header_ = reinterpret_cast<network::SocketHeader *>(base);

  auto fits = [&](uint32_t offset, uint32_t length) {
    return offset >= sizeof(network::SocketHeader) && length && !(length & (length - 1)) &&
           uint64_t{offset} + length <= size;
  };
  valid_ = size >= sizeof(network::SocketHeader) &&
           fits(header_->receiveOffset, header_->receiveSize) &&
           fits(header_->transmitOffset, header_->transmitSize);
  receive_ = base + header_->receiveOffset;
  transmit_ = base + header_->transmitOffset;
}

void SocketData::arm(uint32_t bit) { (void)base::eventSignal(event_.handle(), bit, 0); }

void SocketData::refresh(uint32_t bit) {
  // Orders the index stores of the receive or send that found the bit stale before the reads of
  // `notifying`, as the service orders its increment before reading the indices. A notify that
  // starts after a read here so computes from the rings as this thread left them.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  for (;;) {
    auto sequence = header_->notifying.load(std::memory_order_seq_cst);
    if (sequence & 1) {
      if (!waitForNotify(sequence)) {
        return;
      }
      continue;
    }

    (void)base::eventSignal(event_.handle(), bit, 0);
    if (network::socketReadiness(*header_) & bit) {
      // True, and only this side can make it false again, so nothing the service sets is stale.
      (void)base::eventSignal(event_.handle(), 0, bit);
      return;
    }

    // No notify began since the read above, so none set the bit again behind the clear.
    if (header_->notifying.load(std::memory_order_seq_cst) == sequence) {
      return;
    }
  }
}

bool SocketData::waitForNotify(uint32_t sequence) {
  header_->notifyWaiters.fetch_add(1, std::memory_order_seq_cst);
  auto deadline = static_cast<uint64_t>(now() + kNotifyCheckMicroseconds) * 1000;
  auto waited = base::futexWait(reinterpret_cast<int *>(&header_->notifying),
                                static_cast<int>(sequence), deadline);
  header_->notifyWaiters.fetch_sub(1, std::memory_order_relaxed);
  if (waited != SystemCallError::kTimedOut) {
    return true;
  }

  // A notify takes one system call, so one this long is a service that has stopped or gone.
  uint32_t bits = 0;
  return base::objectSignals(event_.handle(), &bits) == SystemCallError::kSuccess &&
         !(bits & kSignalPeerClosed);
}

int SocketData::wait(uint32_t bit, int64_t started, int64_t timeout) {
  uint32_t bits = 0;
  if (base::objectSignals(event_.handle(), &bits) != SystemCallError::kSuccess ||
      (bits & kSignalPeerClosed)) {
    return ENETDOWN;
  }
  if (bits & bit) {
    return 0;
  }

  // A port of this wait's own, as poll() uses: the binding is cancelled and its packets drained
  // before the port closes.
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return ENOMEM;
  }
  if (base::objectWaitAsync(event_.handle(), port, 0, bit | kSignalPeerClosed, kWaitOnce) !=
      SystemCallError::kSuccess) {
    (void)base::handleClose(port);
    return ENOMEM;
  }

  // `started` is a monotonic reading in microseconds, as deadlines are in nanoseconds.
  auto deadline = kDeadlineNever;
  if (timeout > 0) {
    deadline = static_cast<uint64_t>(std::max<int64_t>(0, started + timeout)) * 1000;
  }
  PortPacket packets[4];
  size_t taken = 1;
  auto waited = base::portWait(port, packets, &taken, deadline);

  (void)base::objectWaitCancel(event_.handle(), port, 0);
  for (;;) {
    taken = 4;
    if (base::portWait(port, packets, &taken, 0) != SystemCallError::kSuccess || !taken) {
      break;
    }
  }
  (void)base::handleClose(port);

  if (waited == SystemCallError::kTimedOut) {
    return ETIMEDOUT;
  }
  if (base::objectSignals(event_.handle(), &bits) != SystemCallError::kSuccess ||
      (bits & kSignalPeerClosed)) {
    return ENETDOWN;
  }
  return 0;
}

SocketData::Outcome SocketData::trySendStream(const msghdr &message, size_t total, size_t &done,
                                              int &error) {
  std::lock_guard held(transmitLock_);
  auto current = state();
  if (current & network::kSocketFailed) {
    error = takeError();
    error = error ? error : EPIPE;
    return Outcome::kDone;
  }
  if (current & network::kSocketSendClosed) {
    error = EPIPE;
    return Outcome::kDone;
  }
  if (!(current & network::kSocketConnected)) {
    if (current & network::kSocketConnecting) {
      return Outcome::kWouldBlock;
    }
    error = ENOTCONN;
    return Outcome::kDone;
  }

  auto size = header_->transmitSize;
  auto head = header_->transmitHead.load(std::memory_order_relaxed);
  auto room = size - (head - header_->transmitTail.load(std::memory_order_acquire));
  if (!room) {
    return Outcome::kWouldBlock;
  }

  auto count = static_cast<uint32_t>(std::min<size_t>(room, total - done));
  copyVectors<true>(message, done, transmit_, size, head, count);
  header_->transmitHead.store(head + count, std::memory_order_release);
  (void)base::eventSignalPeer(event_.handle(), 0, network::kSocketTransmitted);
  done += count;

  // A full ring is no longer writable; say so now rather than when the next send finds out.
  if (count == room) {
    refresh(base::kReadinessWritable);
  }
  return Outcome::kMoved;
}

SocketData::Outcome SocketData::trySendDatagram(const msghdr &message, size_t total, int &error) {
  std::lock_guard held(transmitLock_);
  auto current = state();
  if (current & network::kSocketSendClosed) {
    error = EPIPE;
    return Outcome::kDone;
  }
  if (total > network::kMaxDatagram) {
    error = EMSGSIZE;
    return Outcome::kDone;
  }

  Endpoint destination;
  if (message.msg_name) {
    if (auto refused = toEndpoint(family_, static_cast<const sockaddr *>(message.msg_name),
                                  message.msg_namelen, destination)) {
      error = refused;
      return Outcome::kDone;
    }
  } else if (!(current & network::kSocketConnected)) {
    error = EDESTADDRREQ;
    return Outcome::kDone;
  }

  auto length = static_cast<uint32_t>(total);
  auto size = header_->transmitSize;
  auto head = header_->transmitHead.load(std::memory_order_relaxed);
  auto room = size - (head - header_->transmitTail.load(std::memory_order_acquire));
  auto need = network::datagramNeed(head, size, length);
  if (need > room) {
    return Outcome::kWouldBlock;
  }

  auto offset = head & (size - 1);
  if (need != network::datagramSpace(length)) {
    auto wrap = network::kDatagramWrap;
    memcpy(transmit_ + offset, &wrap, sizeof(wrap));
    head += size - offset;
    offset = 0;
  }

  network::DatagramRecord record{};
  record.length = length;
  record.family = destination.family;
  record.port = destination.port;
  memcpy(record.address, destination.address, sizeof(record.address));
  memcpy(transmit_ + offset, &record, sizeof(record));
  copyVectors<true>(message, 0, transmit_, size, head + sizeof(record), length);

  header_->transmitHead.store(head + network::datagramSpace(length), std::memory_order_release);
  (void)base::eventSignalPeer(event_.handle(), 0, network::kSocketTransmitted);
  return Outcome::kMoved;
}

int SocketData::send(const msghdr &message, int flags, ssize_t *sent) {
  if (flags & MSG_OOB) {
    return EOPNOTSUPP;
  }
  auto counted = vectorTotal(message);
  if (counted < 0) {
    return EINVAL;
  }

  auto total = static_cast<size_t>(counted);
  auto dontWait = (flags & MSG_DONTWAIT) || nonblocking.load(std::memory_order_relaxed);
  auto started = now();
  auto timeout = sendTimeout.load(std::memory_order_relaxed);
  size_t done = 0;
  bool armed = false;

  for (;;) {
    int error = 0;
    auto outcome = datagram() ? trySendDatagram(message, total, error)
                              : trySendStream(message, total, done, error);
    if (outcome == Outcome::kMoved) {
      armed = false;
      if (datagram() || done == total) {
        *sent = static_cast<ssize_t>(total);
        return 0;
      }
      continue;
    }

    if (outcome == Outcome::kDone) {
      if (done) {
        *sent = static_cast<ssize_t>(done);
        return 0;
      }
      return error;
    }

    if (dontWait) {
      refresh(base::kReadinessWritable);
      if (done) {
        *sent = static_cast<ssize_t>(done);
        return 0;
      }
      return EAGAIN;
    }

    // Cleared, then one more look, so what the service did in between is not missed.
    if (!armed) {
      arm(network::kSocketSent);
      armed = true;
      continue;
    }

    auto waited = wait(network::kSocketSent, started, timeout);
    armed = false;
    if (waited) {
      if (done) {
        *sent = static_cast<ssize_t>(done);
        return 0;
      }
      return (waited == ETIMEDOUT) ? EAGAIN : (datagram() ? ENETDOWN : ECONNRESET);
    }
  }
}

SocketData::Outcome SocketData::tryReceiveStream(msghdr &message, int flags, size_t &done,
                                                 int &error) {
  std::lock_guard held(receiveLock_);

  // The state before the ring: the service fills the ring before it records the end, so an end
  // seen here means everything before it is already in the ring.
  auto current = state();
  auto size = header_->receiveSize;
  auto head = header_->receiveHead.load(std::memory_order_acquire);
  auto tail = header_->receiveTail.load(std::memory_order_relaxed);
  auto total = static_cast<size_t>(vectorTotal(message));
  if (head != tail) {
    auto count = static_cast<uint32_t>(std::min<size_t>(head - tail, total - done));
    copyVectors<false>(message, done, receive_, size, tail, count);
    done += count;
    if (!(flags & MSG_PEEK)) {
      tail += count;
      header_->receiveTail.store(tail, std::memory_order_release);
      (void)base::eventSignalPeer(event_.handle(), 0, network::kSocketConsumed);
      if (tail == head) {
        refresh(base::kReadinessReadable);
      }
    }
    return Outcome::kMoved;
  }

  if (current & network::kSocketFailed) {
    // Zero once taken: the stream reads as ended after its failure has been reported.
    error = takeError();
    return Outcome::kDone;
  }
  if (current & network::kSocketReceiveEnded) {
    error = 0;
    return Outcome::kDone;
  }
  if ((current & network::kSocketListening) ||
      !(current & (network::kSocketConnected | network::kSocketConnecting))) {
    error = ENOTCONN;
    return Outcome::kDone;
  }
  return Outcome::kWouldBlock;
}

SocketData::Outcome SocketData::tryReceiveDatagram(msghdr &message, int flags, ssize_t &length,
                                                   int &error) {
  std::lock_guard held(receiveLock_);
  auto current = state();
  auto size = header_->receiveSize;
  auto head = header_->receiveHead.load(std::memory_order_acquire);
  auto tail = header_->receiveTail.load(std::memory_order_relaxed);
  auto start = tail;
  while (tail != head) {
    auto offset = tail & (size - 1);
    network::DatagramRecord record;
    memcpy(&record, receive_ + offset, sizeof(record.length));
    if (record.length == network::kDatagramWrap) {
      tail += size - offset;
      continue;
    }

    memcpy(&record, receive_ + offset, sizeof(record));
    auto space = network::datagramSpace(record.length);
    if (record.length > network::kMaxDatagram || space > head - tail || space > size - offset) {
      error = EIO;
      return Outcome::kDone;
    }

    auto total = static_cast<size_t>(vectorTotal(message));
    auto count = static_cast<uint32_t>(std::min<size_t>(record.length, total));
    copyVectors<false>(message, 0, receive_, size, tail + sizeof(record), count);
    if (count < record.length) {
      message.msg_flags |= MSG_TRUNC;
    }

    if (message.msg_name) {
      Endpoint from;
      from.family = record.family;
      from.port = record.port;
      memcpy(from.address, record.address, sizeof(from.address));
      socklen_t written = 0;
      fromEndpoint(from, static_cast<sockaddr *>(message.msg_name), message.msg_namelen, &written);
      message.msg_namelen = written;
    }
    length = (flags & MSG_TRUNC) ? record.length : count;

    if (!(flags & MSG_PEEK)) {
      tail += space;
    }
    if (tail != start) {
      header_->receiveTail.store(tail, std::memory_order_release);
      (void)base::eventSignalPeer(event_.handle(), 0, network::kSocketConsumed);
      if (tail == head) {
        refresh(base::kReadinessReadable);
      }
    }
    return Outcome::kMoved;
  }

  if (tail != start) {
    header_->receiveTail.store(tail, std::memory_order_release);
  }
  if (current & (network::kSocketReceiveEnded | network::kSocketFailed)) {
    error = 0;
    length = 0;
    return Outcome::kDone;
  }
  return Outcome::kWouldBlock;
}

int SocketData::receive(msghdr &message, int flags, ssize_t *received) {
  if (flags & MSG_OOB) {
    return EOPNOTSUPP;
  }
  auto counted = vectorTotal(message);
  if (counted < 0) {
    return EINVAL;
  }

  auto total = static_cast<size_t>(counted);
  message.msg_flags = 0;
  message.msg_controllen = 0;
  if (!datagram()) {
    message.msg_namelen = 0;
  }
  if (!total && !datagram()) {
    *received = 0;
    return 0;
  }

  auto dontWait = (flags & MSG_DONTWAIT) || nonblocking.load(std::memory_order_relaxed);
  auto waitAll = (flags & MSG_WAITALL) && !(flags & MSG_PEEK);
  auto started = now();
  auto timeout = receiveTimeout.load(std::memory_order_relaxed);
  size_t done = 0;
  bool armed = false;

  for (;;) {
    int error = 0;
    ssize_t length = 0;
    auto outcome = datagram() ? tryReceiveDatagram(message, flags, length, error)
                              : tryReceiveStream(message, flags, done, error);
    if (datagram()) {
      done = static_cast<size_t>(length);
    }

    if (outcome == Outcome::kMoved) {
      armed = false;
      if (datagram() || !waitAll || done == total) {
        *received = static_cast<ssize_t>(done);
        return 0;
      }
      continue;
    }

    if (outcome == Outcome::kDone) {
      if (done || !error) {
        *received = static_cast<ssize_t>(done);
        return 0;
      }
      return error;
    }

    if (dontWait) {
      refresh(base::kReadinessReadable);
      if (done) {
        *received = static_cast<ssize_t>(done);
        return 0;
      }
      return EAGAIN;
    }

    if (!armed) {
      arm(network::kSocketReceived);
      armed = true;
      continue;
    }

    auto waited = wait(network::kSocketReceived, started, timeout);
    armed = false;
    if (waited) {
      if (done) {
        *received = static_cast<ssize_t>(done);
        return 0;
      }
      return (waited == ETIMEDOUT) ? EAGAIN : (datagram() ? ENETDOWN : ECONNRESET);
    }
  }
}

int SocketData::finishConnect() {
  if (datagram()) {
    return 0;
  }

  auto started = now();
  auto timeout = sendTimeout.load(std::memory_order_relaxed);
  bool armed = false;
  for (;;) {
    auto current = state();
    if (current & network::kSocketConnected) {
      return 0;
    }
    if (current & network::kSocketFailed) {
      auto error = takeError();
      return error ? error : ECONNREFUSED;
    }
    if (!(current & network::kSocketConnecting)) {
      return 0;
    }
    if (nonblocking.load(std::memory_order_relaxed)) {
      return EINPROGRESS;
    }

    if (!armed) {
      arm(network::kSocketSent);
      armed = true;
      continue;
    }

    auto waited = wait(network::kSocketSent, started, timeout);
    armed = false;
    if (waited == ETIMEDOUT) {
      return EINPROGRESS;
    }
    if (waited) {
      return waited;
    }
  }
}

int SocketData::waitForConnection() {
  auto waited =
      wait(network::kSocketReceived, now(), receiveTimeout.load(std::memory_order_relaxed));
  return (waited == ETIMEDOUT) ? EAGAIN : waited;
}

int SocketData::pending(int *bytes) {
  std::lock_guard held(receiveLock_);
  auto size = header_->receiveSize;
  auto head = header_->receiveHead.load(std::memory_order_acquire);
  auto tail = header_->receiveTail.load(std::memory_order_relaxed);
  if (!datagram()) {
    *bytes = static_cast<int>(head - tail);
    return 0;
  }

  *bytes = 0;
  while (tail != head) {
    auto offset = tail & (size - 1);
    uint32_t length = 0;
    memcpy(&length, receive_ + offset, sizeof(length));
    if (length != network::kDatagramWrap) {
      *bytes = static_cast<int>(std::min(length, network::kMaxDatagram));
      break;
    }
    tail += size - offset;
  }
  return 0;
}

SocketControl::SocketControl(base::Channel channel, std::shared_ptr<SocketData> data)
    : transport_(std::move(channel), rpc::Socket::kInterfaceId), client_(transport_),
      data_(std::move(data)) {}

int SocketControl::bind(const sockaddr *address, socklen_t length) {
  Endpoint local;
  if (auto error = toEndpoint(data_->family(), address, length, local)) {
    return error;
  }

  int error = EIO;
  [&] {
    auto request = client_.bindRequest();
    setEndpoint(request.initLocal(), local);
    auto response = request.send().wait();
    error = response.ok() ? 0 : errnoOf(response.status(), transport_);
    return;
  }();
  return error;
}

int SocketControl::connect(const sockaddr *address, socklen_t length) {
  Endpoint remote;
  if (auto error = toEndpoint(data_->family(), address, length, remote)) {
    return error;
  }

  int error = EIO;
  [&] {
    auto request = client_.connectRequest();
    setEndpoint(request.initRemote(), remote);
    auto response = request.send().wait();
    error = response.ok() ? 0 : errnoOf(response.status(), transport_);
    return;
  }();
  return error;
}

int SocketControl::listen(int backlog) {
  int error = EIO;
  [&] {
    auto request = client_.listenRequest();
    request.setBacklog(static_cast<uint32_t>(std::max(backlog, 1)));
    auto response = request.send().wait();
    error = response.ok() ? 0 : errnoOf(response.status(), transport_);
    return;
  }();
  return error;
}

int SocketControl::accept(std::shared_ptr<SocketControl> &accepted, sockaddr *address,
                          socklen_t *length) {
  int error = EIO;
  [&] {
    auto response = client_.acceptRequest().send().wait();
    if (!response.ok()) {
      error = errnoOf(response.status(), transport_);
      return;
    }

    auto results = response.results();
    base::Channel channel = response.handles.socket.take();
    base::Pageset pages = response.handles.pages.take();
    base::Event event = response.handles.event.take();
    try {
      auto data = std::make_shared<SocketData>(data_->family(), data_->type(), std::move(pages),
                                               std::move(event));
      if (!data->valid()) {
        error = EIO;
        return;
      }
      accepted = std::make_shared<SocketControl>(std::move(channel), std::move(data));
    } catch (const std::bad_alloc &) {
      error = ENOMEM;
      return;
    } catch (const std::exception &) {
      error = ENFILE;
      return;
    }

    if (address && length) {
      fromEndpoint(endpointOf(results.getRemote()), address, *length, length);
    }
    error = 0;
    return;
  }();
  return error;
}

int SocketControl::shutdown(int how) {
  if (how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR) {
    return EINVAL;
  }

  int error = EIO;
  [&] {
    auto request = client_.shutdownRequest();
    request.setReceive(how != SHUT_WR);
    request.setSend(how != SHUT_RD);
    auto response = request.send().wait();
    error = response.ok() ? 0 : errnoOf(response.status(), transport_);
    return;
  }();
  return error;
}

int SocketControl::name(bool peer, sockaddr *address, socklen_t capacity, socklen_t *length) {
  int error = EIO;
  [&] {
    auto response = client_.namesRequest().send().wait();
    if (!response.ok()) {
      error = errnoOf(response.status(), transport_);
      return;
    }

    auto results = response.results();
    if (peer && !results.getConnected()) {
      error = ENOTCONN;
      return;
    }
    fromEndpoint(endpointOf(peer ? results.getRemote() : results.getLocal()), address, capacity,
                 length);
    error = 0;
    return;
  }();
  return error;
}

int SocketControl::getOption(int level, int name, void *value, socklen_t *length) {
  auto &data = *data_;
  ::Socket::Option option;
  if (level == SOL_SOCKET) {
    switch (name) {
    case SO_ERROR:
      return putInt(value, length, data.takeError());
    case SO_TYPE:
      return putInt(value, length, data.type());
    case SO_DOMAIN:
      return putInt(value, length, data.family());
    case SO_PROTOCOL:
      return putInt(value, length, data.datagram() ? IPPROTO_UDP : IPPROTO_TCP);
    case SO_ACCEPTCONN:
      return putInt(value, length, (data.state() & network::kSocketListening) ? 1 : 0);
    case SO_RCVBUF:
      return putInt(value, length, static_cast<int>(data.receiveSize()));
    case SO_SNDBUF:
      return putInt(value, length, static_cast<int>(data.transmitSize()));
    case SO_LINGER: {
      linger off{};
      return putOption(value, length, &off, sizeof(off));
    }
    case SO_REUSEADDR:
      option = ::Socket::Option::REUSE_ADDRESS;
      break;
    case SO_KEEPALIVE:
      option = ::Socket::Option::KEEP_ALIVE;
      break;
    case SO_BROADCAST:
      option = ::Socket::Option::BROADCAST;
      break;
    default:
      if (isReceiveTimeout(name) || isSendTimeout(name)) {
        auto microseconds =
            isReceiveTimeout(name) ? data.receiveTimeout.load() : data.sendTimeout.load();
        timeval interval{};
        interval.tv_sec = microseconds / 1'000'000;
        interval.tv_usec = static_cast<suseconds_t>(microseconds % 1'000'000);
        return putOption(value, length, &interval, sizeof(interval));
      }
      return ENOPROTOOPT;
    }
  } else if (level == IPPROTO_TCP && name == TCP_NODELAY && !data.datagram()) {
    option = ::Socket::Option::NO_DELAY;
  } else if (isTrafficClass(level, name, data.family())) {
    option = ::Socket::Option::TRAFFIC_CLASS;
  } else if (level == IPPROTO_IPV6 && name == IPV6_V6ONLY && data.family() == AF_INET6) {
    // IPv6 sockets never carry IPv4.
    return putInt(value, length, 1);
  } else {
    return ENOPROTOOPT;
  }

  int error = EIO;
  int32_t answer = 0;
  [&] {
    auto request = client_.getOptionRequest();
    request.setOption(option);
    auto response = request.send().wait();
    if (response.ok()) {
      answer = response.results().getValue();
      error = 0;
    } else {
      error = errnoOf(response.status(), transport_);
    }
    return;
  }();
  return error ? error : putInt(value, length, answer);
}

int SocketControl::setOption(int level, int name, const void *value, socklen_t length) {
  auto &data = *data_;
  ::Socket::Option option;
  int number = 0;
  if (level == SOL_SOCKET) {
    if (isReceiveTimeout(name) || isSendTimeout(name)) {
      timeval interval{};
      if (!value || length < static_cast<socklen_t>(sizeof(interval))) {
        return EINVAL;
      }
      memcpy(&interval, value, sizeof(interval));
      if (interval.tv_sec < 0 || interval.tv_usec < 0 || interval.tv_usec >= 1'000'000) {
        return EDOM;
      }
      auto microseconds = int64_t{interval.tv_sec} * 1'000'000 + interval.tv_usec;
      (isReceiveTimeout(name) ? data.receiveTimeout : data.sendTimeout).store(microseconds);
      return 0;
    }

    switch (name) {
    case SO_RCVBUF:
    case SO_SNDBUF:
      // The rings are a fixed size; a request is accepted and changes nothing, as a kernel
      // clamping it would.
      return intOption(value, length, number);
    case SO_LINGER: {
      // Only lingering off, what closing does anyway.
      linger requested{};
      if (!value || length < static_cast<socklen_t>(sizeof(requested))) {
        return EINVAL;
      }
      memcpy(&requested, value, sizeof(requested));
      return requested.l_onoff ? ENOPROTOOPT : 0;
    }
    case SO_REUSEADDR:
      option = ::Socket::Option::REUSE_ADDRESS;
      break;
    case SO_KEEPALIVE:
      option = ::Socket::Option::KEEP_ALIVE;
      break;
    case SO_BROADCAST:
      option = ::Socket::Option::BROADCAST;
      break;
    default:
      return ENOPROTOOPT;
    }
  } else if (level == IPPROTO_TCP && name == TCP_NODELAY && !data.datagram()) {
    option = ::Socket::Option::NO_DELAY;
  } else if (isTrafficClass(level, name, data.family())) {
    option = ::Socket::Option::TRAFFIC_CLASS;
  } else if (level == IPPROTO_IPV6 && name == IPV6_V6ONLY && data.family() == AF_INET6) {
    // An IPv6 socket that also carries IPv4 is not offered.
    if (auto error = intOption(value, length, number)) {
      return error;
    }
    return number ? 0 : ENOPROTOOPT;
  } else {
    return ENOPROTOOPT;
  }

  if (auto error = intOption(value, length, number)) {
    return error;
  }

  // IPV6_TCLASS takes -1 for the default, which is zero.
  if (option == ::Socket::Option::TRAFFIC_CLASS && number == -1 && level == IPPROTO_IPV6) {
    number = 0;
  }

  int error = EIO;
  [&] {
    auto request = client_.setOptionRequest();
    request.setOption(option);
    request.setValue(number);
    auto response = request.send().wait();
    error = response.ok() ? 0 : errnoOf(response.status(), transport_);
    return;
  }();
  return error;
}

bool NetworkConnection::reach() {
  std::lock_guard held(lock_);
  if (reached_) {
    return client_ != nullptr;
  }
  reached_ = true;

  base::Channel found;
  [&] {
    auto opened = base::openService("network");
    if (opened.ok()) {
      found = opened.handles.service.take();
    }
    return;
  }();
  if (!found.valid()) {
    return false;
  }

  transport_ = std::make_unique<base::rpc::Client>(std::move(found), rpc::Network::kInterfaceId);
  client_ = std::make_unique<rpc::Network::Client>(*transport_);
  return true;
}

int NetworkConnection::open(int family, int type, int protocol,
                            std::shared_ptr<SocketControl> &opened) {
  if (family != AF_INET && family != AF_INET6) {
    return EAFNOSUPPORT;
  }

  auto kind = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
  if (kind != SOCK_STREAM && kind != SOCK_DGRAM) {
    return ESOCKTNOSUPPORT;
  }
  if (protocol && protocol != (kind == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP)) {
    return EPROTONOSUPPORT;
  }

  if (!reach()) {
    return ENETDOWN;
  }

  int error = EIO;
  [&] {
    auto request = client_->socketRequest();
    request.setFamily(family == AF_INET6 ? ::Network::Family::IPV6 : ::Network::Family::IPV4);
    request.setType(kind == SOCK_STREAM ? ::Network::SocketType::STREAM
                                        : ::Network::SocketType::DATAGRAM);
    auto response = request.send().wait();
    if (!response.ok()) {
      error = errnoOf(response.status(), *transport_);
      return;
    }

    base::Channel channel = response.handles.socket.take();
    base::Pageset pages = response.handles.pages.take();
    base::Event event = response.handles.event.take();
    try {
      auto data = std::make_shared<SocketData>(family, kind, std::move(pages), std::move(event));
      if (!data->valid()) {
        error = EIO;
        return;
      }
      data->nonblocking = (type & SOCK_NONBLOCK) != 0;
      opened = std::make_shared<SocketControl>(std::move(channel), std::move(data));
      error = 0;
    } catch (const std::bad_alloc &) {
      error = ENOMEM;
    } catch (const std::exception &) {
      error = ENFILE;
    }
    return;
  }();
  return error;
}
} // namespace desktop::files
