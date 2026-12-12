/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's sockets to the host
 *   Desktop Machines Service
 **********************************************************/
#include "sockets.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/time.h>
#include <string.h>
#include <time.h>
#include <utility>

namespace desktop::machines::monitor::virtio {
namespace {
// The queues.
constexpr unsigned kReceive = 0;
constexpr unsigned kTransmit = 1;

constexpr uint16_t kStream = 1;

// Operations.
constexpr uint16_t kRequest = 1;
constexpr uint16_t kResponse = 2;
constexpr uint16_t kReset = 3;
constexpr uint16_t kShutdown = 4;
constexpr uint16_t kData = 5;
constexpr uint16_t kCreditUpdate = 6;
constexpr uint16_t kCreditRequest = 7;

// A shutdown's flags: the sender will take nothing more, and will send nothing more.
constexpr uint32_t kShutdownReceive = 1;
constexpr uint32_t kShutdownSend = 2;

// What each side of a connection may have waiting for the other.
constexpr uint32_t kBuffer = 256 << 10;

// The most a packet from the guest carries.
constexpr size_t kMostPacket = 64 << 10;

// A channel message, the most one write takes.
constexpr size_t kMostWrite = 65536;

uint64_t now(clockid_t clock) {
  timespec time = {};
  clock_gettime(clock, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000000 + static_cast<uint64_t>(time.tv_nsec);
}
} // namespace

Sockets::Sockets(Memory &memory, std::function<void()> raise, std::mutex &lock)
    : Device(kSockets, 0, 3, memory, std::move(raise)), lock_(lock),
      started_(now(CLOCK_MONOTONIC)) {
  idleSince_ = started_;
}

Sockets::~Sockets() {
  for (auto &[key, connection] : connections_) {
    (void)base::handleClose(connection->channel);
  }
  for (auto channel : waiting_) {
    (void)base::handleClose(channel);
  }
}

SystemCallError Sockets::start() {
  auto error = base::portCreate(&port_);
  if (error != SystemCallError::kSuccess) {
    return error;
  }
  thread_ = std::thread([this] { relay(); });
  thread_.detach();
  return SystemCallError::kSuccess;
}

uint32_t Sockets::configuration(uint64_t offset, unsigned size) {
  uint64_t cid = agent::kGuestCid;
  return field(&cid, sizeof(cid), offset, size);
}

void Sockets::reset() {
  while (!connections_.empty()) {
    remove(*connections_.begin()->second);
  }
  replies_.clear();
  ready_ = false;
}

void Sockets::add(ChannelHandle session) {
  std::lock_guard held(lock_);
  sessions_ += 1;
  if (ready_) {
    connect(session);
    deliver();
  } else {
    waiting_.push_back(session);
  }
}

void Sockets::connect(ChannelHandle session) {
  auto connection = std::make_unique<Connection>();
  connection->id = nextId_++;
  connection->hostPort = nextPort_++;
  connection->guestPort = agent::kCommandPort;
  connection->channel = session;
  replies_.push_back(headerFor(*connection, kRequest));
  byId_[connection->id] = connection.get();
  connections_[keyOf(connection->hostPort, connection->guestPort)] = std::move(connection);
}

void Sockets::remove(Connection &connection) {
  if (!connection.control) {
    if (sessions_.fetch_sub(1) == 1) {
      idleSince_ = now(CLOCK_MONOTONIC);
    }
  }
  // Closing the channel ends its waits too; their last packets name an ID no longer here.
  (void)base::handleClose(connection.channel);
  byId_.erase(connection.id);
  connections_.erase(keyOf(connection.hostPort, connection.guestPort));
}

Sockets::Header Sockets::headerFor(Connection &connection, uint16_t operation, uint32_t flags) {
  Header header = {};
  header.sourceCid = agent::kHostCid;
  header.destinationCid = agent::kGuestCid;
  header.sourcePort = connection.hostPort;
  header.destinationPort = connection.guestPort;
  header.type = kStream;
  header.operation = operation;
  header.flags = flags;
  return header;
}

void Sockets::refuse(const Header &packet) {
  Header header = {};
  header.sourceCid = agent::kHostCid;
  header.destinationCid = agent::kGuestCid;
  header.sourcePort = packet.destinationPort;
  header.destinationPort = packet.sourcePort;
  header.type = kStream;
  header.operation = kReset;
  replies_.push_back(header);
}

void Sockets::credit(Connection &connection) {
  if (connection.forwarded - connection.reported >= kBuffer / 4) {
    connection.reported = connection.forwarded;
    replies_.push_back(headerFor(connection, kCreditUpdate));
  }
}

void Sockets::notified(unsigned index) {
  if (index == kTransmit) {
    auto &transmit = queue(kTransmit);
    Chain chain;
    bool any = false;
    while (transmit.take(memory_, chain)) {
      Header header;
      if ((chain.read(0, &header, sizeof(header)) == sizeof(header)) &&
          (header.length <= kMostPacket) &&
          (chain.readableSize() - sizeof(header) >= header.length)) {
        packet_.resize(header.length);
        chain.read(sizeof(header), packet_.data(), header.length);
        receive(header, packet_.data(), header.length);
      }
      transmit.give(memory_, chain.head, 0);
      any = true;
    }
    if (any && transmit.interrupts(memory_)) {
      used();
    }
  }
  // Buffers to receive into, or packets that need answers.
  deliver();
}

void Sockets::receive(const Header &header, const uint8_t *payload, size_t size) {
  if ((header.type != kStream) || (header.sourceCid != agent::kGuestCid) ||
      (header.destinationCid != agent::kHostCid)) {
    return;
  }
  auto found = connections_.find(keyOf(header.destinationPort, header.sourcePort));
  if (header.operation == kRequest) {
    if (found != connections_.end()) {
      remove(*found->second);
    }
    if (header.destinationPort != agent::kControlPort) {
      refuse(header);
      return;
    }
    // The agent again: the one before it has gone.
    for (auto &[key, connection] : connections_) {
      if (connection->control) {
        remove(*connection);
        break;
      }
    }
    auto connection = std::make_unique<Connection>();
    connection->id = nextId_++;
    connection->hostPort = header.destinationPort;
    connection->guestPort = header.sourcePort;
    connection->control = true;
    connection->open = true;
    connection->peerBuffer = header.buffer;
    connection->peerForwarded = header.forwarded;
    replies_.push_back(headerFor(*connection, kResponse));
    byId_[connection->id] = connection.get();
    connections_[keyOf(connection->hostPort, connection->guestPort)] = std::move(connection);
    return;
  }

  if (found == connections_.end()) {
    if (header.operation != kReset) {
      refuse(header);
    }
    return;
  }
  auto &connection = *found->second;
  connection.peerBuffer = header.buffer;
  connection.peerForwarded = header.forwarded;
  switch (header.operation) {
  case kResponse:
    if (!connection.open) {
      connection.open = true;
      wake();
    }
    break;
  case kReset:
    remove(connection);
    break;
  case kShutdown:
    if (header.flags & kShutdownSend) {
      connection.guestEnded = true;
    }
    if (header.flags & kShutdownReceive) {
      connection.toGuest.clear();
      connection.hostEnded = true;
    }
    if (connection.control) {
      if (connection.guestEnded) {
        replies_.push_back(headerFor(connection, kReset));
        remove(connection);
      }
      break;
    }
    wake();
    break;
  case kData:
    // More than the credit given breaks the connection.
    if (size > kBuffer - (connection.received - connection.forwarded)) {
      replies_.push_back(headerFor(connection, kReset));
      remove(connection);
      break;
    }
    connection.received += static_cast<uint32_t>(size);
    if (connection.control) {
      control(connection, payload, size);
      break;
    }
    connection.toHost.append(reinterpret_cast<const char *>(payload), size);
    wake();
    break;
  case kCreditRequest:
    connection.reported = connection.forwarded;
    replies_.push_back(headerFor(connection, kCreditUpdate));
    break;
  default:
    break;
  }
}

void Sockets::control(Connection &connection, const uint8_t *payload, size_t size) {
  connection.framer.add(payload, size);
  connection.forwarded += static_cast<uint32_t>(size);
  credit(connection);

  agent::Type type;
  std::string message;
  bool malformed = false;
  while (connection.framer.next(type, message, malformed)) {
    if (type != agent::Type::kHello) {
      if (listener) {
        listener(type, message);
      }
      continue;
    }
    agent::Reader reader(reinterpret_cast<const uint8_t *>(message.data()), message.size());
    auto version = reader.u32();
    if (version != agent::kVersion) {
      base::logError("Linux's agent speaks version %u, not %u.", version, agent::kVersion);
    }
    base::logInfo("Linux started in %llu ms.",
                  static_cast<unsigned long long>((now(CLOCK_MONOTONIC) - started_) / 1000000));
    connection.toGuest +=
        agent::Writer(agent::Type::kTime).i64(static_cast<int64_t>(now(CLOCK_REALTIME))).finish();
    connection.toGuest += agent::Writer(agent::Type::kUser).text(user).finish();
    ready_ = true;
    for (auto session : waiting_) {
      connect(session);
    }
    waiting_.clear();
  }
  if (malformed) {
    base::logError("Linux's agent sent a malformed message.");
    replies_.push_back(headerFor(connection, kReset));
    remove(connection);
  }
}

bool Sockets::tell(const std::string &message) {
  if (!ready_) {
    return false;
  }
  for (auto &[key, connection] : connections_) {
    if (connection->control && connection->open) {
      connection->toGuest += message;
      deliver();
      return true;
    }
  }
  return false;
}

void Sockets::deliver() {
  auto &receiving = queue(kReceive);
  if (!running() || !receiving.usable()) {
    return;
  }
  Chain chain;
  bool any = false;
  for (bool progress = true; progress;) {
    progress = false;
    while (!replies_.empty()) {
      if (!receiving.take(memory_, chain)) {
        goto done;
      }
      auto header = replies_.front();
      replies_.erase(replies_.begin());
      // Every packet carries the host's credit.
      auto found = connections_.find(keyOf(header.sourcePort, header.destinationPort));
      if (found != connections_.end()) {
        header.buffer = kBuffer;
        header.forwarded = found->second->forwarded;
        found->second->reported = header.forwarded;
      }
      receiving.give(memory_, chain.head,
                     static_cast<uint32_t>(chain.write(0, &header, sizeof(header))));
      any = true;
    }

    // A packet of data from each connection in turn, and a shutdown once a host that has ended
    // has sent all it had.
    for (auto &[key, entry] : connections_) {
      auto &connection = *entry;
      if (!connection.open) {
        continue;
      }
      auto unread = connection.sent - connection.peerForwarded;
      auto credit = (unread < connection.peerBuffer) ? connection.peerBuffer - unread : 0;
      if (!connection.toGuest.empty() && credit) {
        if (!receiving.take(memory_, chain)) {
          goto done;
        }
        auto room = chain.writableSize();
        size_t count = 0;
        if (room > sizeof(Header)) {
          count = std::min<size_t>({connection.toGuest.size(), credit, room - sizeof(Header)});
        }
        auto header = headerFor(connection, kData);
        header.length = static_cast<uint32_t>(count);
        header.buffer = kBuffer;
        header.forwarded = connection.reported = connection.forwarded;
        chain.write(0, &header, sizeof(header));
        chain.write(sizeof(header), connection.toGuest.data(), count);
        connection.toGuest.erase(0, count);
        connection.sent += static_cast<uint32_t>(count);
        receiving.give(memory_, chain.head, static_cast<uint32_t>(sizeof(header) + count));
        any = progress = true;
        if (connection.toGuest.empty()) {
          wake();
        }
      } else if (connection.hostEnded && connection.toGuest.empty() && !connection.shutdownSent) {
        connection.shutdownSent = true;
        replies_.push_back(headerFor(connection, kShutdown, kShutdownReceive | kShutdownSend));
        progress = true;
      }
    }
  }
done:
  if (any && receiving.interrupts(memory_)) {
    used();
  }
}

void Sockets::wake() {
  if (!woken_.exchange(true)) {
    PortPacket packet = {};
    packet.type = PortPacket::Type::kUser;
    (void)base::portSend(port_, &packet);
  }
}

void Sockets::watch(Connection &connection, bool write) {
  auto &watching = write ? connection.writing : connection.reading;
  if (watching) {
    return;
  }
  auto signals = (write ? kSignalWritable : kSignalReady) | kSignalPeerClosed;
  watching = base::objectWaitAsync(connection.channel, port_, (connection.id << 1) | write, signals,
                                   kWaitOnce) == SystemCallError::kSuccess;
}

void Sockets::relay() {
  for (;;) {
    PortPacket packets[16];
    size_t count = 16;
    if (base::portWait(port_, packets, &count, kDeadlineNever) != SystemCallError::kSuccess) {
      base::logError("The monitor's sockets stopped.");
      return;
    }
    std::lock_guard held(lock_);
    woken_ = false;
    for (size_t i = 0; i < count; ++i) {
      if (packets[i].type != PortPacket::Type::kSignal) {
        continue;
      }
      auto found = byId_.find(packets[i].key >> 1);
      if (found != byId_.end()) {
        (packets[i].key & 1 ? found->second->writing : found->second->reading) = false;
      }
    }
    std::vector<uint64_t> serving;
    for (auto &[id, connection] : byId_) {
      if (!connection->control && connection->open) {
        serving.push_back(id);
      }
    }
    for (auto id : serving) {
      auto found = byId_.find(id);
      if (found != byId_.end()) {
        serve(*found->second);
      }
    }
    deliver();
  }
}

void Sockets::serve(Connection &connection) {
  // The guest's output to the caller.
  while (!connection.toHost.empty() && connection.channel.isValid()) {
    auto count = std::min(connection.toHost.size(), kMostWrite);
    auto error =
        base::channelWrite(connection.channel, connection.toHost.data(), count, nullptr, 0);
    if (error == SystemCallError::kSuccess) {
      connection.toHost.erase(0, count);
      connection.forwarded += static_cast<uint32_t>(count);
      continue;
    }
    if (error == SystemCallError::kNotReady) {
      watch(connection, true);
      break;
    }
    // The caller has gone: the guest is told, and what it sends from now on is dropped.
    (void)base::handleClose(connection.channel);
    connection.channel = ChannelHandle();
    connection.forwarded += static_cast<uint32_t>(connection.toHost.size());
    connection.toHost.clear();
    connection.toGuest.clear();
    connection.hostEnded = true;
  }
  if (!connection.channel.isValid()) {
    connection.forwarded += static_cast<uint32_t>(connection.toHost.size());
    connection.toHost.clear();
  }
  credit(connection);

  // The command has ended and the caller has all it wrote: the caller sees the channel close.
  if (connection.guestEnded && connection.toHost.empty()) {
    replies_.push_back(headerFor(connection, kReset));
    remove(connection);
    return;
  }

  // The caller's input to the guest.
  uint8_t buffer[16 << 10];
  while (connection.channel.isValid() && !connection.hostEnded &&
         (connection.toGuest.size() < kBuffer)) {
    ChannelReceiveArguments arguments = {};
    arguments.bytes = buffer;
    arguments.size = std::min(sizeof(buffer), kBuffer - connection.toGuest.size());
    arguments.mode = ChannelReadMode::kPartial;
    auto error = base::channelReceive(connection.channel, &arguments);
    if (error == SystemCallError::kNotReady) {
      watch(connection, false);
      break;
    }
    if (error != SystemCallError::kSuccess) {
      connection.hostEnded = true;
      break;
    }
    if (!arguments.size) {
      // An empty message, which a partial read never takes.
      size_t none = 0;
      size_t handles = 0;
      (void)base::channelRead(connection.channel, nullptr, &none, nullptr, &handles);
      continue;
    }
    connection.toGuest.append(reinterpret_cast<const char *>(buffer), arguments.size);
  }
}
} // namespace desktop::machines::monitor::virtio
