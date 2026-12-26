/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's sockets to the host
 *   Desktop VM Manager
 **********************************************************/
#include "sockets.h"
#include <algorithm>
#include <base/files.h>
#include <base/log.h>
#include <base/readiness.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/random.h>
#include <base/system/time.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vms/bridge.h>

namespace desktop::vms::worker::virtio {
namespace {
// The queues.
constexpr unsigned kReceive = 0;
constexpr unsigned kTransmit = 1;
constexpr unsigned kEvents = 2;

// The event that says every connection is gone.
constexpr uint32_t kTransportReset = 0;

// The bytes of the host's randomness a resumed guest is given.
constexpr size_t kRandomness = 64;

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

// The most threads that look up names at once.
constexpr unsigned kMostResolvers = 8;

// The most a datagram carries, and what a relay reads at once.
constexpr size_t kMostDatagram = 65536;

// The connections a listener waits with, and the most it takes at once before the others have a
// turn.
constexpr int kBacklog = 16;
constexpr unsigned kMostAccepted = 16;

uint64_t now(clockid_t clock) {
  timespec time = {};
  clock_gettime(clock, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000000 + static_cast<uint64_t>(time.tv_nsec);
}

// A lookup's status, from what the resolver answered (user-include/base/files.h).
uint32_t statusOf(int error) {
  switch (error) {
  case 0:
    return agent::kResolveFound;
  case EAI_NONAME:
    return agent::kResolveMissing;
  // The worker may not ask DNS servers: Linux was not given the internet
  // (services/network.md#reach).
  case EAI_FAIL:
    return agent::kResolveRefused;
  default:
    return agent::kResolveFailed;
  }
}

// The answer to Resolve or ResolveAddress, looked up as the host does.
std::string answerTo(agent::Type type, const std::string &message) {
  agent::Reader reader(reinterpret_cast<const uint8_t *>(message.data()), message.size());
  auto id = reader.u32();
  const auto *files = base::fileOperations();
  if (type == agent::Type::kResolve) {
    std::string name(reader.text());
    struct Found {
      uint32_t family;
      uint8_t address[16];
    };
    std::vector<Found> found;
    char canonical[256] = "";
    auto error = EAI_FAIL;
    if (!reader.failed() && files && files->resolveName && (name.find('\0') == std::string::npos)) {
      error = files->resolveName(
          name.c_str(), AF_UNSPEC,
          [](void *context, int family, const uint8_t *address) {
            Found each = {(family == AF_INET6) ? 6u : 4u, {}};
            memcpy(each.address, address, (family == AF_INET6) ? 16 : 4);
            static_cast<std::vector<Found> *>(context)->push_back(each);
          },
          &found, canonical, sizeof(canonical));
    }
    auto status = statusOf(error);
    if (status != agent::kResolveFound) {
      found.clear();
    }
    agent::Writer writer(agent::Type::kResolved);
    writer.u32(id).u32(status).text(canonical).u32(static_cast<uint32_t>(found.size()));
    for (const auto &each : found) {
      writer.u32(each.family).bytes(each.address, sizeof(each.address));
    }
    return writer.finish();
  }

  auto family = reader.u32();
  auto address = reader.bytes(16);
  char name[256] = "";
  auto error = EAI_FAIL;
  if (!reader.failed() && ((family == 4) || (family == 6)) && files && files->resolveAddress) {
    error = files->resolveAddress((family == 6) ? AF_INET6 : AF_INET,
                                  reinterpret_cast<const uint8_t *>(address.data()), name,
                                  sizeof(name));
  }
  auto status = statusOf(error);
  return agent::Writer(agent::Type::kResolvedAddress)
      .u32(id)
      .u32(status)
      .text((status == agent::kResolveFound) ? name : "")
      .finish();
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
    (void)base::handleClose(connection->readiness);
    if (connection->socket >= 0) {
      close(connection->socket);
    }
  }
  for (auto &[id, listener] : listeners_) {
    (void)base::handleClose(listener.readiness);
    close(listener.socket);
  }
  for (const auto &waiting : waiting_) {
    (void)base::handleClose(waiting.session);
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
  closeListeners({});
}

void Sockets::add(ChannelHandle session, Session kind, uint32_t port, bool ipv6) {
  std::lock_guard held(lock_);
  if (kind == Session::kFiles) {
    touched(false);
  } else if (kind != Session::kController) {
    sessions_ += 1;
  }
  Given given = {session, kind, port, ipv6};
  if (ready_) {
    connect(given);
    deliver();
  } else {
    waiting_.push_back(given);
  }
}

void Sockets::use(bool &held, bool holds) {
  if (holds == held) {
    return;
  }
  held = holds;
  if (holds) {
    sessions_ += 1;
  } else if (sessions_.fetch_sub(1) == 1) {
    idleSince_ = now(CLOCK_MONOTONIC);
  }
}

void Sockets::touched(bool byHost) {
  activity_ += 1;
  if (!sessions_.load()) {
    idleSince_ = now(CLOCK_MONOTONIC);
  }
  wantedByFiles_ = wantedByFiles_ || byHost;
}

void Sockets::connect(const Given &given) {
  auto kind = given.kind;
  auto connection = std::make_unique<Connection>();
  connection->id = nextId_++;
  connection->hostPort = nextPort_++;
  connection->guestPort = (kind == Session::kFiles)        ? agent::kFilesPort
                          : (kind == Session::kDocker)     ? agent::kDockerPort
                          : (kind == Session::kServer)     ? agent::kForwardPort
                          : (kind == Session::kController) ? agent::kControllerPort
                                                           : agent::kCommandPort;
  connection->kind = kind;
  connection->files = kind == Session::kFiles;
  connection->channel = given.session;
  // The agent connects a server's connection to the server Forward names, as one the host took.
  if (kind == Session::kServer) {
    connection->toGuest =
        agent::Writer(agent::Type::kForward).u32(given.ipv6 ? 6 : 4).u32(given.port).finish();
  }
  replies_.push_back(headerFor(*connection, kRequest));
  byId_[connection->id] = connection.get();
  connections_[keyOf(connection->hostPort, connection->guestPort)] = std::move(connection);
}

void Sockets::remove(Connection &connection) {
  if (connection.counts()) {
    if (sessions_.fetch_sub(1) == 1) {
      idleSince_ = now(CLOCK_MONOTONIC);
    }
  }
  // The agent has gone, and with it what Linux listened on and its containers.
  if (connection.control) {
    closeListeners({});
    containers(false);
  }
  // Closing the channel or the event ends its waits too; their last packets name an ID no longer
  // here. The socket is closed outside the lock.
  (void)base::handleClose(connection.channel);
  (void)base::handleClose(connection.readiness);
  if (connection.socket >= 0) {
    closing_.push_back(connection.socket);
    wake();
  }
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
    // A connection a program in Linux makes elsewhere, which the next message says where to.
    if ((header.destinationPort == agent::kRelayPort) && network && ready_) {
      admit(header).relay = true;
      return;
    }
    if ((header.destinationPort == DESKTOP_BRIDGE_PORT) && bridged && ready_) {
      ChannelHandle ends[2];
      if (base::channelCreate(&ends[0], &ends[1]) != SystemCallError::kSuccess) {
        refuse(header);
        return;
      }
      auto &connection = admit(header);
      connection.bridge = true;
      connection.channel = ends[0];
      bridged(ends[1]);
      wake();
      return;
    }
    // A command of the host's a program in Linux runs, whose bytes are the service's to read.
    if ((header.destinationPort == agent::kDesktopPort) && commanded && ready_) {
      ChannelHandle ends[2];
      if (base::channelCreate(&ends[0], &ends[1]) != SystemCallError::kSuccess) {
        refuse(header);
        return;
      }
      auto &connection = admit(header);
      connection.channel = ends[0];
      sessions_ += 1;
      commanded(ends[1]);
      wake();
      return;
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
    admit(header).control = true;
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
    if (connection.relay && !connection.asked) {
      connection.framer.add(payload, size);
      connection.forwarded += static_cast<uint32_t>(size);
      credit(connection);
      request(connection);
      break;
    }
    connection.toHost.append(reinterpret_cast<const char *>(payload), size);
    if (connection.files) {
      touched(false);
    }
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

Sockets::Connection &Sockets::admit(const Header &header) {
  auto connection = std::make_unique<Connection>();
  auto &accepted = *connection;
  accepted.id = nextId_++;
  accepted.hostPort = header.destinationPort;
  accepted.guestPort = header.sourcePort;
  accepted.open = true;
  accepted.peerBuffer = header.buffer;
  accepted.peerForwarded = header.forwarded;
  replies_.push_back(headerFor(accepted, kResponse));
  byId_[accepted.id] = &accepted;
  connections_[keyOf(accepted.hostPort, accepted.guestPort)] = std::move(connection);
  return accepted;
}

void Sockets::control(Connection &connection, const uint8_t *payload, size_t size) {
  connection.framer.add(payload, size);
  connection.forwarded += static_cast<uint32_t>(size);
  credit(connection);

  agent::Type type;
  std::string message;
  bool malformed = false;
  while (connection.framer.next(type, message, malformed)) {
    if ((type == agent::Type::kResolve) || (type == agent::Type::kResolveAddress)) {
      ask(type, message);
      continue;
    }
    if (type == agent::Type::kListening) {
      listen(message);
      continue;
    }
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
    if (!helloed_) {
      helloed_ = true;
      base::logInfo("Linux %s in %llu ms.", resumed_ ? "resumed" : "started",
                    static_cast<unsigned long long>((now(CLOCK_MONOTONIC) - started_) / 1000000));
    }
    // An agent of another version may not know Save.
    if (saveFirst && (version == agent::kVersion)) {
      saveFirst = false;
      connection.toGuest += agent::Writer(agent::Type::kSave).u32(0).finish();
    } else {
      answer(connection);
    }
    if (listener) {
      listener(type, message);
    }
  }
  if (malformed) {
    base::logError("Linux's agent sent a malformed message.");
    replies_.push_back(headerFor(connection, kReset));
    remove(connection);
  }
}

void Sockets::answer() {
  for (auto &[key, connection] : connections_) {
    if (connection->control && connection->open) {
      answer(*connection);
      deliver();
      return;
    }
  }
}

void Sockets::answer(Connection &connection) {
  // The randomness first, since what follows may use it.
  if (resumed_) {
    resumed_ = false;
    uint8_t random[kRandomness];
    if (base::randomRead(random, sizeof(random), kDeadlineNever) == SystemCallError::kSuccess) {
      connection.toGuest +=
          agent::Writer(agent::Type::kRandom).bytes(random, sizeof(random)).finish();
    }
  }
  connection.toGuest +=
      agent::Writer(agent::Type::kTime).i64(static_cast<int64_t>(now(CLOCK_REALTIME))).finish();
  connection.toGuest += zone;
  connection.toGuest += agent::Writer(agent::Type::kPrepare).finish();
  if (network) {
    connection.toGuest += agent::Writer(agent::Type::kNetwork).u32(network).finish();
  }
  connection.toGuest += agent::Writer(agent::Type::kUser).text(user).finish();
  ready_ = true;
  for (const auto &waiting : waiting_) {
    connect(waiting);
  }
  waiting_.clear();
}

bool Sockets::saveable() const {
  for (const auto &[key, connection] : connections_) {
    if (!connection->control && !connection->files && !connection->bridge &&
        (connection->kind != Session::kController)) {
      return false;
    }
  }
  return true;
}

bool Sockets::save(Saved &saved) {
  if (!saveable()) {
    base::logInfo("Linux's open connections end as it is saved.");
  }
  Device::save(saved);
  saved.put(nextPort_);
  saved.put(static_cast<uint32_t>(ports_.size()));
  for (auto port : ports_) {
    saved.put(port);
  }
  return true;
}

bool Sockets::load(Loaded &loaded) {
  uint32_t count = 0;
  if (!Device::load(loaded) || !loaded.get(nextPort_) || !loaded.get(count)) {
    return false;
  }
  for (uint32_t index = 0; index < count; ++index) {
    uint32_t port = 0;
    if (!loaded.get(port)) {
      return false;
    }
    ports_.insert(port);
  }
  resumed_ = true;
  return true;
}

void Sockets::resumed() {
  // Every connection Linux had is gone, which the event queue's TRANSPORT_RESET says: its sockets
  // are reset, and the agent connects again.
  auto &events = queue(kEvents);
  Chain chain;
  if (running() && events.usable() && events.take(memory_, chain)) {
    uint32_t event = kTransportReset;
    auto written = chain.write(0, &event, sizeof(event));
    events.give(memory_, chain.head, static_cast<uint32_t>(written));
    if (events.interrupts(memory_)) {
      used();
    }
  }
  // The host listens again where Linux's servers did.
  for (auto port : ports_) {
    listening_.push_back({.port = port, .family = AF_INET});
    listening_.push_back({.port = port, .family = AF_INET6});
  }
  wake();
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
        // A relay's host, a Docker session's caller and a server's connection may still take what
        // the guest sends, as a stream half closed does.
        auto half = connection.relay || (connection.kind == Session::kDocker) ||
                    (connection.kind == Session::kServer);
        connection.shutdownSent = true;
        replies_.push_back(headerFor(connection, kShutdown,
                                     half ? kShutdownSend : kShutdownReceive | kShutdownSend));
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
  auto key = (connection.id << 2) | (write ? kChannelWritable : kChannelReadable);
  watching = base::objectWaitAsync(connection.channel, port_, key, signals, kWaitOnce) ==
             SystemCallError::kSuccess;
}

void Sockets::watchSocket(Connection &connection, bool write) {
  auto &watching = write ? connection.socketWriting : connection.socketReading;
  if (watching) {
    return;
  }
  auto signals =
      base::readinessSignals(write ? base::kReadinessWritable : base::kReadinessReadable);
  auto key = (connection.id << 2) | (write ? kSocketWritable : kSocketReadable);
  watching = base::objectWaitAsync(connection.readiness, port_, key, signals, kWaitOnce) ==
             SystemCallError::kSuccess;
}

void Sockets::relay() {
  std::vector<Opening> opening;
  std::vector<Listener> listening, accepting;
  std::vector<Accepted> accepted;
  std::vector<int> shutting, closing;
  bool wantedByFiles = false;
  for (;;) {
    PortPacket packets[16];
    size_t count = 16;
    if (base::portWait(port_, packets, &count, kDeadlineNever) != SystemCallError::kSuccess) {
      base::logError("The worker's sockets stopped.");
      return;
    }
    {
      std::lock_guard held(lock_);
      woken_ = false;
      for (size_t i = 0; i < count; ++i) {
        if (packets[i].type != PortPacket::Type::kSignal) {
          continue;
        }
        auto found = byId_.find(packets[i].key >> 2);
        if (found == byId_.end()) {
          // A listener with a connection to take.
          auto listener = listeners_.find(packets[i].key >> 2);
          if (listener != listeners_.end()) {
            accepting_.push_back(listener->second);
          }
          continue;
        }
        auto &connection = *found->second;
        switch (packets[i].key & 3) {
        case kChannelReadable:
          connection.reading = false;
          break;
        case kChannelWritable:
          connection.writing = false;
          break;
        case kSocketReadable:
          connection.socketReading = false;
          break;
        case kSocketWritable:
          connection.socketWriting = false;
          break;
        }
      }
      for (auto &each : opened_) {
        opened(each);
      }
      opened_.clear();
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
      opening.swap(opening_);
      listening.swap(listening_);
      accepting.swap(accepting_);
      shutting.swap(shutting_);
      closing.swap(closing_);
      wantedByFiles = std::exchange(wantedByFiles_, false);
    }
    if (wantedByFiles && wanted) {
      wanted();
    }

    // What may wait on the network service, without the lock. A socket is shut before any close
    // of it.
    for (auto socket : shutting) {
      ::shutdown(socket, SHUT_WR);
    }
    for (auto socket : closing) {
      close(socket);
    }
    shutting.clear();
    closing.clear();
    if (!opening.empty()) {
      for (auto &each : opening) {
        open(each);
      }
      std::lock_guard held(lock_);
      for (auto &each : opening) {
        opened_.push_back(std::move(each));
      }
      opening.clear();
      wake();
    }

    // Linux's servers: listeners to open, and connections to take.
    if (listening.empty() && accepting.empty()) {
      continue;
    }
    for (auto &each : listening) {
      open(each);
    }
    for (const auto &each : accepting) {
      accept(each, accepted);
    }
    {
      std::lock_guard held(lock_);
      for (auto &each : listening) {
        listened(each);
      }
      for (auto &each : accepted) {
        forward(each);
      }
      for (const auto &each : accepting) {
        auto found = listeners_.find(each.id);
        if (found != listeners_.end()) {
          watchListener(found->second);
        }
      }
      deliver();
    }
    auto any = !accepted.empty();
    listening.clear();
    accepting.clear();
    accepted.clear();
    if (any && wanted) {
      wanted();
    }
  }
}

void Sockets::request(Connection &connection) {
  agent::Type type;
  std::string message;
  bool malformed = false;
  if (!connection.framer.next(type, message, malformed)) {
    if (malformed) {
      fail(connection);
    }
    return;
  }
  agent::Reader reader(reinterpret_cast<const uint8_t *>(message.data()), message.size());
  auto protocol = reader.u32();
  auto family = reader.u32();
  auto address = reader.bytes(16);
  auto port = reader.u32();
  if ((type != agent::Type::kConnect) || reader.failed() ||
      ((protocol != agent::kProtocolTcp) && (protocol != agent::kProtocolUdp)) ||
      ((family != 4) && (family != 6)) || (port > 65535)) {
    fail(connection);
    return;
  }
  Opening opening;
  opening.id = connection.id;
  opening.protocol = protocol;
  if (family == 4) {
    auto *ipv4 = reinterpret_cast<sockaddr_in *>(&opening.address);
    ipv4->sin_family = AF_INET;
    ipv4->sin_port = htons(static_cast<uint16_t>(port));
    memcpy(&ipv4->sin_addr, address.data(), 4);
    opening.length = sizeof(sockaddr_in);
  } else {
    auto *ipv6 = reinterpret_cast<sockaddr_in6 *>(&opening.address);
    ipv6->sin6_family = AF_INET6;
    ipv6->sin6_port = htons(static_cast<uint16_t>(port));
    memcpy(&ipv6->sin6_addr, address.data(), 16);
    opening.length = sizeof(sockaddr_in6);
  }
  connection.asked = true;
  connection.protocol = protocol;
  opening_.push_back(opening);
  wake();
}

void Sockets::open(Opening &opening) {
  auto type = (opening.protocol == agent::kProtocolTcp) ? SOCK_STREAM : SOCK_DGRAM;
  opening.socket = ::socket(opening.address.ss_family, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (opening.socket < 0) {
    opening.error = errno;
    return;
  }
  const auto *files = base::fileOperations();
  opening.error = (files && files->readinessEvent)
                      ? files->readinessEvent(opening.socket, &opening.readiness)
                      : ENOSYS;
  if (!opening.error &&
      ::connect(opening.socket, reinterpret_cast<const sockaddr *>(&opening.address),
                opening.length)) {
    opening.error = errno;
  }
  if (opening.error && (opening.error != EINPROGRESS)) {
    close(opening.socket);
    opening.socket = -1;
    (void)base::handleClose(opening.readiness);
    opening.readiness = EventHandle();
  }
}

void Sockets::opened(Opening &opening) {
  auto found = byId_.find(opening.id);
  if (found == byId_.end()) {
    if (opening.socket >= 0) {
      closing_.push_back(opening.socket);
    }
    (void)base::handleClose(opening.readiness);
    return;
  }
  auto &connection = *found->second;
  connection.socket = opening.socket;
  connection.readiness = opening.readiness;
  if (opening.error == EINPROGRESS) {
    connection.connecting = true;
    watchSocket(connection, true);
    return;
  }
  // Made at once, as a datagram socket's is, or not at all: the agent closes its end once told.
  connection.toGuest +=
      agent::Writer(agent::Type::kConnected).u32(static_cast<uint32_t>(opening.error)).finish();
  connection.hostEnded = opening.error != 0;
}

void Sockets::fail(Connection &connection) {
  replies_.push_back(headerFor(connection, kReset));
  remove(connection);
}

void Sockets::serveRelay(Connection &connection) {
  if (connection.connecting) {
    uint32_t signals = 0;
    (void)base::objectSignals(connection.readiness, &signals);
    if (!(base::readinessOf(signals) & base::kReadinessWritable)) {
      watchSocket(connection, true);
      return;
    }
    int error = 0;
    socklen_t size = sizeof(error);
    if (getsockopt(connection.socket, SOL_SOCKET, SO_ERROR, &error, &size)) {
      error = errno;
    }
    connection.connecting = false;
    connection.toGuest +=
        agent::Writer(agent::Type::kConnected).u32(static_cast<uint32_t>(error)).finish();
    if (error) {
      connection.hostEnded = true;
      (void)base::handleClose(connection.readiness);
      connection.readiness = EventHandle();
      closing_.push_back(connection.socket);
      connection.socket = -1;
    }
  }

  if (connection.socket >= 0) {
    if (received_.empty()) {
      received_.resize(kMostDatagram);
    }
    auto stream = connection.protocol == agent::kProtocolTcp;

    // What the guest sent, to the host. A datagram the host has no room for is dropped, as UDP may.
    if (stream) {
      while (!connection.toHost.empty()) {
        auto sent = ::send(connection.socket, connection.toHost.data(), connection.toHost.size(),
                           MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent > 0) {
          connection.toHost.erase(0, static_cast<size_t>(sent));
          connection.forwarded += static_cast<uint32_t>(sent);
          continue;
        }
        if ((sent < 0) && ((errno == EAGAIN) || (errno == EWOULDBLOCK))) {
          watchSocket(connection, true);
          break;
        }
        fail(connection);
        return;
      }
      if (connection.guestEnded && connection.toHost.empty() && !connection.shut) {
        connection.shut = true;
        shutting_.push_back(connection.socket);
      }
    } else if (!connection.toHost.empty()) {
      connection.framer.add(connection.toHost.data(), connection.toHost.size());
      connection.forwarded += static_cast<uint32_t>(connection.toHost.size());
      connection.toHost.clear();
      agent::Type type;
      std::string message;
      bool malformed = false;
      while (connection.framer.next(type, message, malformed)) {
        if (type == agent::Type::kDatagram) {
          (void)::send(connection.socket, message.data(), message.size(),
                       MSG_DONTWAIT | MSG_NOSIGNAL);
        }
      }
      if (malformed) {
        fail(connection);
        return;
      }
    }
    credit(connection);

    // What the host received, to the guest.
    while (!connection.hostEnded && (connection.toGuest.size() < kBuffer)) {
      auto room = stream ? std::min(received_.size(), kBuffer - connection.toGuest.size())
                         : received_.size();
      auto got = ::recv(connection.socket, received_.data(), room, MSG_DONTWAIT);
      if (got > 0 || (!stream && (got == 0))) {
        auto bytes = reinterpret_cast<const char *>(received_.data());
        if (stream) {
          connection.toGuest.append(bytes, static_cast<size_t>(got));
        } else {
          connection.toGuest +=
              agent::Writer(agent::Type::kDatagram).bytes(bytes, static_cast<size_t>(got)).finish();
        }
        continue;
      }
      if (got == 0) {
        connection.hostEnded = true;
        break;
      }
      if ((errno == EAGAIN) || (errno == EWOULDBLOCK)) {
        watchSocket(connection, false);
        break;
      }
      // What one datagram met, such as a refusal, which the next is not stopped by.
      if (!stream && ((errno == ECONNREFUSED) || (errno == EACCES) || (errno == EHOSTUNREACH) ||
                      (errno == ENETUNREACH) || (errno == EINTR))) {
        continue;
      }
      fail(connection);
      return;
    }
  }

  // Ended both ways, or ended by the guest before it said where to.
  if (connection.guestEnded &&
      ((connection.toHost.empty() && connection.hostEnded && connection.toGuest.empty()) ||
       !connection.asked)) {
    fail(connection);
  }
}

void Sockets::ask(agent::Type type, std::string_view message) {
  std::lock_guard held(questionsLock_);
  questions_.push_back({type, std::string(message)});
  if (idleResolvers_ || (resolvers_ >= kMostResolvers)) {
    asked_.notify_one();
    return;
  }
  try {
    std::thread([this] { resolve(); }).detach();
    ++resolvers_;
  } catch (const std::exception &) {
    // The question waits for a thread there is, or for the agent to give up on it.
    base::logWarning("The worker could not start a thread to look up names.");
  }
}

void Sockets::resolve() {
  std::unique_lock held(questionsLock_);
  for (;;) {
    ++idleResolvers_;
    asked_.wait(held, [this] { return !questions_.empty(); });
    --idleResolvers_;
    auto question = std::move(questions_.front());
    questions_.pop_front();
    held.unlock();
    auto answer = answerTo(question.type, question.message);
    {
      std::lock_guard machine(lock_);
      (void)tell(answer);
    }
    held.lock();
  }
}

void Sockets::listen(std::string_view payload) {
  agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
  std::set<uint32_t> ports;
  auto count = reader.u32();
  for (uint32_t index = 0; (index < count) && !reader.failed(); ++index) {
    auto port = reader.u32();
    if ((port > 0) && (port <= 65535)) {
      ports.insert(port);
    }
  }
  if (reader.failed()) {
    base::logError("Linux's agent sent a malformed list of ports.");
    return;
  }
  closeListeners(ports);
  for (auto port : ports) {
    if (!ports_.contains(port)) {
      listening_.push_back({.port = port, .family = AF_INET});
      listening_.push_back({.port = port, .family = AF_INET6});
    }
  }
  ports_ = std::move(ports);
  wake();
}

void Sockets::closeListeners(const std::set<uint32_t> &kept) {
  for (auto each = listeners_.begin(); each != listeners_.end();) {
    if (kept.contains(each->second.port)) {
      ++each;
      continue;
    }
    // Closing the event ends its wait; the socket is closed outside the lock.
    (void)base::handleClose(each->second.readiness);
    closing_.push_back(each->second.socket);
    each = listeners_.erase(each);
    wake();
  }
  if (kept.empty()) {
    ports_.clear();
  }
}

void Sockets::open(Listener &listener) {
  sockaddr_storage address = {};
  socklen_t length = 0;
  if (listener.family == AF_INET) {
    auto *ipv4 = reinterpret_cast<sockaddr_in *>(&address);
    ipv4->sin_family = AF_INET;
    ipv4->sin_port = htons(static_cast<uint16_t>(listener.port));
    ipv4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    length = sizeof(sockaddr_in);
  } else {
    auto *ipv6 = reinterpret_cast<sockaddr_in6 *>(&address);
    ipv6->sin6_family = AF_INET6;
    ipv6->sin6_port = htons(static_cast<uint16_t>(listener.port));
    ipv6->sin6_addr = in6addr_loopback;
    length = sizeof(sockaddr_in6);
  }
  listener.socket = ::socket(listener.family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (listener.socket < 0) {
    listener.error = errno;
    return;
  }
  const auto *files = base::fileOperations();
  if (::bind(listener.socket, reinterpret_cast<const sockaddr *>(&address), length) ||
      ::listen(listener.socket, kBacklog)) {
    listener.error = errno;
  } else {
    listener.error = (files && files->readinessEvent)
                         ? files->readinessEvent(listener.socket, &listener.readiness)
                         : ENOSYS;
  }
  if (listener.error) {
    close(listener.socket);
    listener.socket = -1;
  }
}

void Sockets::listened(Listener &listener) {
  if (listener.error) {
    base::logWarning("Port %u of Linux's cannot be reached over IPv%d from this computer: %s.",
                     listener.port, (listener.family == AF_INET6) ? 6 : 4,
                     strerror(listener.error));
    return;
  }
  // Linux has stopped listening there since, or listens there anew and another took the port.
  auto taken = std::ranges::any_of(listeners_, [&](const auto &each) {
    return (each.second.port == listener.port) && (each.second.family == listener.family);
  });
  if (!ports_.contains(listener.port) || taken) {
    (void)base::handleClose(listener.readiness);
    closing_.push_back(listener.socket);
    wake();
    return;
  }
  listener.id = nextId_++;
  auto &kept = listeners_[listener.id] = listener;
  watchListener(kept);
}

void Sockets::watchListener(Listener &listener) {
  auto signals = base::readinessSignals(base::kReadinessReadable);
  (void)base::objectWaitAsync(listener.readiness, port_, (listener.id << 2) | kSocketReadable,
                              signals, kWaitOnce);
}

void Sockets::accept(const Listener &listener, std::vector<Accepted> &accepted) {
  const auto *files = base::fileOperations();
  for (unsigned taken = 0; taken < kMostAccepted; ++taken) {
    auto socket = ::accept4(listener.socket, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (socket < 0) {
      return;
    }
    Accepted each = {listener.id, listener.port, listener.family, socket, EventHandle()};
    if (!files || !files->readinessEvent || files->readinessEvent(socket, &each.readiness)) {
      close(socket);
      continue;
    }
    accepted.push_back(each);
  }
}

void Sockets::forward(Accepted &accepted) {
  if (!ready_ || !listeners_.contains(accepted.listener)) {
    (void)base::handleClose(accepted.readiness);
    closing_.push_back(accepted.socket);
    wake();
    return;
  }
  // Counted as a session as soon as it is made, so that the guest is not paused under it.
  sessions_ += 1;
  auto connection = std::make_unique<Connection>();
  connection->id = nextId_++;
  connection->hostPort = nextPort_++;
  connection->guestPort = agent::kForwardPort;
  connection->relay = true;
  connection->asked = true;
  connection->incoming = true;
  connection->protocol = agent::kProtocolTcp;
  connection->socket = accepted.socket;
  connection->readiness = accepted.readiness;
  connection->toGuest = agent::Writer(agent::Type::kForward)
                            .u32((accepted.family == AF_INET6) ? 6 : 4)
                            .u32(accepted.port)
                            .finish();
  replies_.push_back(headerFor(*connection, kRequest));
  byId_[connection->id] = connection.get();
  connections_[keyOf(connection->hostPort, connection->guestPort)] = std::move(connection);
}

void Sockets::serve(Connection &connection) {
  if (connection.relay) {
    serveRelay(connection);
    return;
  }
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
    connection.forwarded += static_cast<uint32_t>(connection.toHost.size());
    connection.toHost.clear();
    if (connection.hostPort == agent::kDesktopPort) {
      // A command of the host's that has ended, whose last output and status are still to be read.
      break;
    }
    (void)base::handleClose(connection.channel);
    connection.channel = ChannelHandle();
    connection.toGuest.clear();
    connection.hostEnded = true;
  }
  if (!connection.channel.isValid()) {
    connection.forwarded += static_cast<uint32_t>(connection.toHost.size());
    connection.toHost.clear();
  }
  credit(connection);

  // A Docker session and a server's connection carry each side's end of sending. The caller's
  // going takes the connection with it. Once the guest has ended its side and the caller has all it
  // sent, the caller is sent an empty message, and the connection ends when the caller has ended
  // its side too.
  auto halves = (connection.kind == Session::kDocker) || (connection.kind == Session::kServer);
  if (halves && connection.guestEnded && connection.toHost.empty() && !connection.markSent &&
      connection.channel.isValid()) {
    auto error = base::channelWrite(connection.channel, nullptr, 0, nullptr, 0);
    if (error == SystemCallError::kNotReady) {
      watch(connection, true);
    } else {
      connection.markSent = true;
    }
  }
  if (halves && (!connection.channel.isValid() ||
                 (connection.markSent && connection.hostEnded && connection.shutdownSent))) {
    replies_.push_back(headerFor(connection, kReset));
    remove(connection);
    return;
  }

  // The command has ended and the caller has all it wrote: the caller sees the channel close.
  if (!halves && connection.guestEnded && connection.toHost.empty()) {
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
      // An empty message, which a partial read never takes: on a Docker session or a server's
      // connection, the end of what the caller sends.
      size_t none = 0;
      size_t handles = 0;
      (void)base::channelRead(connection.channel, nullptr, &none, nullptr, &handles);
      if (halves) {
        connection.hostEnded = true;
        break;
      }
      continue;
    }
    connection.toGuest.append(reinterpret_cast<const char *>(buffer), arguments.size);
    if (connection.files) {
      touched(true);
    }
  }

  // Such a caller that has ended its side is watched for going, which ends the connection, and what
  // it sends after is dropped.
  if (halves && connection.hostEnded && connection.channel.isValid()) {
    for (;;) {
      ChannelReceiveArguments arguments = {};
      arguments.bytes = buffer;
      arguments.size = sizeof(buffer);
      arguments.mode = ChannelReadMode::kPartial;
      auto error = base::channelReceive(connection.channel, &arguments);
      if (error == SystemCallError::kNotReady) {
        watch(connection, false);
        return;
      }
      if (error != SystemCallError::kSuccess) {
        break;
      }
      if (!arguments.size) {
        size_t none = 0;
        size_t handles = 0;
        (void)base::channelRead(connection.channel, nullptr, &none, nullptr, &handles);
      }
    }
    replies_.push_back(headerFor(connection, kReset));
    remove(connection);
  }
}
} // namespace desktop::vms::worker::virtio
