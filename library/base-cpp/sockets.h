/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sockets in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/channel.h>
#include <base/event.h>
#include <base/pageset.h>
#include <base/region.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <memory>
#include <mutex>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/socket.h>
#include <sys/socket.h>
#include <sys/types.h>

// BSD sockets over the network service, for files.cpp's descriptor table. A socket is two objects:
// the data side, which sends and receives through the shared rings and waits on the event, and the
// control side, whose calls go to the service through a blocking client. Both may be used from any
// thread, and the descriptor table holds no lock while either is. See services/network.md#sockets.
namespace desktop::files {

// The rings, the event and what the C library keeps beside them. Descriptors share it, and a thread
// sending or receiving holds a reference, so it can outlive every descriptor; it makes only system
// calls, never RPC, so it can be released on any thread.
class SocketData {
public:
  // Maps `pages`. Throws if they cannot be mapped.
  SocketData(int family, int type, base::Pageset pages, base::Event event);
  SocketData(const SocketData &) = delete;
  SocketData &operator=(const SocketData &) = delete;

  int family() const { return family_; }
  int type() const { return type_; }
  bool datagram() const { return header_->datagram != 0; }
  uint32_t state() const { return header_->state.load(std::memory_order_acquire); }
  base::EventRef event() const { return event_; }

  // Whether the layout the service described fits the pages.
  bool valid() const { return valid_; }

  // O_NONBLOCK, shared by duplicates as the open file description's flags are.
  std::atomic<bool> nonblocking{false};

  // SO_RCVTIMEO and SO_SNDTIMEO in microseconds, or zero for none.
  std::atomic<int64_t> receiveTimeout{0};
  std::atomic<int64_t> sendTimeout{0};

  // sendmsg() and recvmsg(). The results are errno values.
  int send(const msghdr &message, int flags, ssize_t *sent);
  int receive(msghdr &message, int flags, ssize_t *received);

  // Waits for a connection the service started to finish, or reports EINPROGRESS without waiting
  // for a nonblocking socket. Returns zero once connected, or why it failed.
  int finishConnect();

  // Waits for a listening socket to have a connection to accept. Zero when one may be there,
  // EAGAIN when SO_RCVTIMEO passed, ENETDOWN when the service has gone.
  int waitForConnection();

  // Clears the private bit a blocked caller waits for, before it looks once more and waits.
  void arm(uint32_t bit);

  // Clears a readiness bit an operation found stale, and sets it again if it came true meanwhile.
  // Returns once the bit says what the rings do, or the service has gone. See socketReadiness.
  void refresh(uint32_t bit);

  // FIONREAD: bytes waiting in a stream, or the size of the next datagram.
  int pending(int *bytes);

  // SO_ERROR: takes the recorded error, leaving none.
  int takeError() { return header_->error.exchange(0, std::memory_order_acq_rel); }

  uint32_t receiveSize() const { return header_->receiveSize; }
  uint32_t transmitSize() const { return header_->transmitSize; }

private:
  enum class Outcome { kMoved, kWouldBlock, kDone };

  // One attempt each, under the ring's lock, never waiting.
  Outcome tryReceiveStream(msghdr &message, int flags, size_t &done, int &error);
  Outcome tryReceiveDatagram(msghdr &message, int flags, ssize_t &length, int &error);
  Outcome trySendStream(const msghdr &message, size_t total, size_t &done, int &error);
  Outcome trySendDatagram(const msghdr &message, size_t total, int &error);

  // Waits for the service to finish the notify that made `notifying` the odd `sequence`. False if
  // the service has gone.
  bool waitForNotify(uint32_t sequence);

  // Waits for `bit` until `timeout` microseconds from `started` (zero for no limit). Zero when it
  // was set, ETIMEDOUT when the time passed, ENETDOWN when the service has gone.
  int wait(uint32_t bit, int64_t started, int64_t timeout);

  int family_;
  int type_;
  base::Pageset pages_;
  base::Vmar mapping_;
  network::SocketHeader *header_ = nullptr;
  uint8_t *receive_ = nullptr;
  uint8_t *transmit_ = nullptr;
  base::Event event_;
  bool valid_ = false;

  // One thread at a time takes from or adds to each ring, since each has one consumer or producer
  // as far as the service is concerned. Not held while waiting.
  std::mutex receiveLock_;
  std::mutex transmitLock_;
};

// The Socket channel, as a blocking client, which any thread may call through.
class SocketControl {
public:
  SocketControl(base::Channel channel, std::shared_ptr<SocketData> data);
  SocketControl(const SocketControl &) = delete;
  SocketControl &operator=(const SocketControl &) = delete;

  const std::shared_ptr<SocketData> &data() const { return data_; }

  int bind(const sockaddr *address, socklen_t length);
  // Sends the connect call. A stream socket then waits in SocketData::finishConnect.
  int connect(const sockaddr *address, socklen_t length);
  int listen(int backlog);
  // EAGAIN when nothing is waiting.
  int accept(std::shared_ptr<SocketControl> &accepted, sockaddr *address, socklen_t *length);
  int shutdown(int how);
  int name(bool peer, sockaddr *address, socklen_t capacity, socklen_t *length);
  int getOption(int level, int name, void *value, socklen_t *length);
  int setOption(int level, int name, const void *value, socklen_t length);

private:
  base::rpc::Client transport_;
  rpc::Socket::Client client_;
  std::shared_ptr<SocketData> data_;
};

// Host name lookups through the network service, the FileOperations entries of the same names. Each
// makes its own connection and takes no lock. See names.cpp.
int resolveName(const char *name, int family,
                void (*found)(void *context, int family, const uint8_t *address), void *context,
                char *canonical, size_t capacity);
int resolveAddress(int family, const uint8_t *address, char *name, size_t capacity);
int addressesConfigured(bool *ipv4, bool *ipv6);
int interfaceAddresses(void (*found)(void *context, const char *name, bool up, bool loopback,
                                     int family, const uint8_t *address, uint8_t prefixLength),
                       void *context);
int interfaces(void (*found)(void *context, const char *name, unsigned index), void *context);

// The page the Time service publishes the system's zone and locale in, the FileOperations entry of
// the same name. See region.cpp.
int systemRegion(const base::PublishedRegion **page);

// The process's connection to the network service, opened on first use under its own lock, and
// opened again once the service has ended, which starts it again (see
// library/loader.md#when-a-service-ends). Sockets already open have channels of their own and end
// with the service.
class NetworkConnection {
public:
  int open(int family, int type, int protocol, std::shared_ptr<SocketControl> &opened);

private:
  // A client and the transport it calls through. Shared, so a call on one thread keeps the one it
  // started with while another thread replaces it.
  struct Connected {
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::Network::Client> client;
  };

  std::shared_ptr<Connected> reach();

  // Guards reaching the service, held for the call that does. A call holds its own reference to
  // the connection and makes it without the lock.
  std::mutex lock_;
  bool reached_ = false;
  std::shared_ptr<Connected> connected_;
};
} // namespace desktop::files
