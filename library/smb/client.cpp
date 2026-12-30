/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SMB 3.1.1 client
 *   Desktop SMB Client
 **********************************************************/
#include <algorithm>
#include <arpa/inet.h>
#include <base/clock.h>
#include <base/event.h>
#include <base/files.h>
#include <base/log.h>
#include <base/readiness.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <coroutine>
#include <deque>
#include <errno.h>
#include <map>
#include <netinet/in.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <optional>
#include <smb/client.h>
#include <smb/srvsvc.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

namespace desktop::smb {
namespace {

constexpr uint16_t kDialect = 0x0311;
constexpr uint32_t kCapabilityLeasing = 0x00000002;
constexpr uint32_t kCapabilityLargeMtu = 0x00000004;
constexpr uint32_t kCapabilityDirectoryLeasing = 0x00000020;
constexpr uint32_t kCapabilityEncryption = 0x00000040;
constexpr uint16_t kSigningEnabled = 0x0001;
constexpr uint16_t kSigningRequired = 0x0002;
constexpr uint16_t kContextPreauth = 1;
constexpr uint16_t kContextEncryption = 2;
constexpr uint16_t kContextSigning = 8;
constexpr uint16_t kSha512 = 1;
constexpr uint16_t kSessionGuest = 0x0001;
constexpr uint16_t kSessionNull = 0x0002;
constexpr uint16_t kSessionEncrypt = 0x0004;
constexpr uint32_t kShareFlagEncrypt = 0x00008000;
constexpr uint8_t kInfoFile = 1;
constexpr uint8_t kInfoFilesystem = 2;
constexpr uint8_t kFileBasicInformation = 4;
constexpr uint8_t kFileInternalInformation = 6;
constexpr uint8_t kFileRenameInformation = 10;
constexpr uint8_t kFileDispositionInformation = 13;
constexpr uint8_t kFileEndOfFileInformation = 20;
constexpr uint8_t kFileNetworkOpenInformation = 34;
constexpr uint8_t kFileFsFullSizeInformation = 7;
constexpr uint8_t kFileIdFullDirectoryInformation = 38;
constexpr uint8_t kRestartScans = 0x01;
constexpr uint32_t kNotifyNames = 0x00000003;    // FILE_NOTIFY_CHANGE_FILE_NAME, _DIR_NAME
constexpr uint32_t kNotifyContents = 0x0000005c; // _ATTRIBUTES, _SIZE, _LAST_WRITE, _CREATION
constexpr uint32_t kNotifyBuffer = 4096;
constexpr uint32_t kFsctlPipeTransceive = 0x0011c017;

// Copies the server makes ([MS-SMB2] 2.2.31.1): naming a file to copy from, and copying pieces of
// it into one open for writing, with what each answers at most.
constexpr uint32_t kRequestResumeKey = 0x00140078;
constexpr uint32_t kResumeKeyAnswer = 32;
constexpr uint32_t kCopyChunkWrite = 0x001480f2;
constexpr uint32_t kCopyChunkAnswer = 12;
constexpr uint8_t kOplockLevelLease = 0xff;
constexpr uint32_t kLeaseParentKeySet = 0x00000004;
constexpr uint32_t kLeaseBreakAckRequired = 0x00000001;
constexpr uint16_t kLeaseBreakSize = 44;
constexpr uint16_t kLeaseAcknowledgmentSize = 36;
// A version 2 lease context's data: key, state, flags, duration, parent key, epoch and two reserved
// bytes ([MS-SMB2] 2.2.13.2.10).
constexpr uint32_t kLeaseContextData = 52;

// The names of the contexts an open carries: a lease, and asking what identifies the file on its
// server ([MS-SMB2] 2.2.13.2.9), which has no data.
constexpr const char *kLeaseContext = "RqLs";
constexpr const char *kIdentityContext = "QFid";
// What a named pipe is opened with: reading and writing its data, attributes and extended
// attributes, as Windows opens one.
constexpr uint32_t kPipeAccess = 0x0012019f;

// The credits this client keeps asking for until it holds them: enough for a few large reads and
// many small requests in flight at once.
constexpr uint32_t kCreditTarget = 256;

// How long a request may go unanswered, and how long connecting and negotiating may take, before
// the connection is taken for lost. A request the server said it is working on (STATUS_PENDING)
// waits as long as the server takes.
constexpr auto kRequestTimeout = std::chrono::seconds(60);
constexpr auto kConnectTimeout = std::chrono::seconds(15);

// What a listing or an information query asks for at most at a time.
constexpr uint32_t kListingBuffer = 64 * 1024;

struct Response {
  Status status = kSuccess;
  Header header;
  // The whole SMB2 message, header first, since a response's offsets count from its header.
  Bytes message;

  std::span<const uint8_t> view() const { return message; }
};

// A session's keys, which the connection needs to check and decrypt what arrives for it.
struct SessionKeys {
  Keys keys;
  bool ready = false;
};

struct Request {
  Command command = Command::kNegotiate;
  uint64_t sessionId = 0;
  uint32_t treeId = 0;
  Bytes body;
  // The largest response expected, which with what is sent decides the credits charged.
  uint32_t expected = 0;
  std::shared_ptr<SessionKeys> keys;
  bool sign = false;
  bool encrypt = false;
  // Receives the message as sent, for the pre-authentication hash.
  Bytes *sent = nullptr;
};

struct Pending;

struct Wake {
  std::coroutine_handle<> &slot;
  bool ready;
  bool await_ready() const noexcept { return ready; }
  void await_suspend(std::coroutine_handle<> handle) noexcept { slot = handle; }
  void await_resume() const noexcept {}
};
} // namespace

struct Connection::State : std::enable_shared_from_this<State> {
  explicit State(base::Executor &executor) : executor(executor), sending(executor) {}
  ~State() {
    if (socket >= 0) {
      ::close(socket);
    }
  }

  base::Executor &executor;
  std::string host;
  int socket = -1;
  base::Event readiness;
  Status failed = kSuccess;

  // What negotiation settled.
  Cipher cipher = Cipher::kNone;
  Signing signing = Signing::kAesCmac;
  uint32_t maxRead = 65536;
  uint32_t maxWrite = 65536;
  uint32_t maxTransact = 65536;
  bool multiCredit = false;
  bool leasing = false;
  bool directoryLeasing = false;
  std::function<void(const LeaseBreak &)> leaseBroken;
  uint8_t preauth[64] = {};
  uint8_t clientGuid[16] = {};

  uint64_t nextMessageId = 0;
  uint32_t credits = 1;
  std::deque<std::coroutine_handle<>> creditWaiters;
  base::AsyncMutex sending;
  std::map<uint64_t, Pending *> pending;
  std::map<uint64_t, std::shared_ptr<SessionKeys>> sessions;

  // Each encrypted message's nonce: a count that never repeats under one key, after a random salt.
  uint64_t nonceCount = 0;
  uint8_t nonceSalt[4] = {};

  // Until negotiation ends, when the connection is given up on.
  std::optional<base::Deadline> connecting;
  bool watching = false;

  void fail(Status status);
  void complete(Pending &pending, Response response);
  // Whether a request is waiting for an answer the server has not said it is working on.
  bool awaited() const;
  void watch();
  base::Async<bool> readExactly(uint8_t *into, size_t length);
  base::Async<bool> writeAll(std::span<const uint8_t> data);
  base::Async<Response> transact(Request request);
  void received(std::span<const uint8_t> frame);
  void dispatch(std::span<const uint8_t> message, const Header &header, bool encrypted);
  bool verify(std::span<const uint8_t> message, const Header &header, const SessionKeys &keys);
};

namespace {

struct Pending {
  Connection::State *owner = nullptr;
  uint64_t messageId = 0;
  bool encrypted = false;
  bool interim = false;
  base::Deadline sent;
  bool done = false;
  Response response;
  std::coroutine_handle<> waiter;

  ~Pending() {
    if (owner && !done) {
      owner->pending.erase(messageId);
    }
  }
};

void sleepFor(base::Timer &timer, std::chrono::nanoseconds delay) {
  timer.setAfter(delay, delay / 2);
}

// Every coroutine here holds the connection's state for as long as it runs, so the state outlives
// whatever it reads from or writes to.
base::Task readFrames(std::shared_ptr<Connection::State> state) {
  Bytes frame;
  while (!state->failed) {
    uint8_t prefix[4];
    if (!co_await state->readExactly(prefix, sizeof(prefix))) {
      break;
    }
    // Direct TCP's four-byte prefix: a zero, then a 24-bit length ([MS-SMB2] 2.1).
    size_t length = (size_t{prefix[1]} << 16) | (size_t{prefix[2]} << 8) | prefix[3];
    if (prefix[0] || (length < kHeaderSize)) {
      state->fail(kInvalidNetworkResponse);
      break;
    }
    frame.resize(length);
    if (!co_await state->readExactly(frame.data(), length)) {
      break;
    }
    state->received(frame);
  }
  state->fail(kConnectionDisconnected);
}

// Fails requests that have gone unanswered too long, and a connection that does not finish
// negotiating in time. Runs only while something is outstanding, so an idle connection costs no
// wakeups.
base::Task watchRequests(std::shared_ptr<Connection::State> state) {
  auto timer = base::Timer::create();
  while (!state->failed && (state->connecting || state->awaited())) {
    sleepFor(timer, std::chrono::seconds(1));
    co_await base::Awaitable(state->executor, timer.handle());
    auto now = base::MonotonicClock::now();
    if (state->connecting && (now > *state->connecting)) {
      state->fail(kIoTimeout);
      break;
    }
    for (const auto &[id, pending] : state->pending) {
      if (!pending->interim && (now - pending->sent > kRequestTimeout)) {
        base::logWarning("%s did not answer request %llu in time.", state->host.c_str(),
                         static_cast<unsigned long long>(id));
        state->fail(kIoTimeout);
        break;
      }
    }
  }
  state->watching = false;
}
} // namespace

bool Connection::State::awaited() const {
  return std::any_of(pending.begin(), pending.end(),
                     [](const auto &entry) { return !entry.second->interim; });
}

void Connection::State::watch() {
  if (!watching && !failed) {
    watching = true;
    executor.spawn(watchRequests(shared_from_this()));
  }
}

void Connection::State::fail(Status status) {
  if (failed) {
    return;
  }
  failed = status;
  if (socket >= 0) {
    // Wakes the reader, which ends, and with it the last hold on this state but its users'.
    ::shutdown(socket, SHUT_RDWR);
  }
  auto waiting = std::move(pending);
  pending.clear();
  for (auto &[id, request] : waiting) {
    Response response;
    response.status = status;
    complete(*request, std::move(response));
  }
  while (!creditWaiters.empty()) {
    executor.ready(creditWaiters.front());
    creditWaiters.pop_front();
  }
}

void Connection::State::complete(Pending &request, Response response) {
  pending.erase(request.messageId);
  request.response = std::move(response);
  request.done = true;
  if (auto waiter = std::exchange(request.waiter, {})) {
    executor.ready(waiter);
  }
}

base::Async<bool> Connection::State::readExactly(uint8_t *into, size_t length) {
  while (length) {
    auto got = ::recv(socket, into, length, 0);
    if (got > 0) {
      into += got;
      length -= static_cast<size_t>(got);
      continue;
    }
    // The server closed the connection, or the network ended it: each said apart, for whatever
    // was waiting on an answer.
    if (got == 0) {
      fail(kConnectionDisconnected);
      co_return false;
    }
    if ((errno != EAGAIN) && (errno != EINTR)) {
      base::logDebug("Receiving from %s failed: %d.", host.c_str(), errno);
      fail(kConnectionReset);
      co_return false;
    }
    co_await base::Awaitable(executor, readiness.handle(),
                             base::readinessSignals(base::kReadinessReadable));
    if (failed) {
      co_return false;
    }
  }
  co_return true;
}

base::Async<bool> Connection::State::writeAll(std::span<const uint8_t> data) {
  while (!data.empty()) {
    auto sent = ::send(socket, data.data(), data.size(), 0);
    if (sent > 0) {
      data = data.subspan(static_cast<size_t>(sent));
      continue;
    }
    if ((sent < 0) && (errno != EAGAIN) && (errno != EINTR)) {
      co_return false;
    }
    co_await base::Awaitable(executor, readiness.handle(),
                             base::readinessSignals(base::kReadinessWritable));
    if (failed) {
      co_return false;
    }
  }
  co_return true;
}

base::Async<Response> Connection::State::transact(Request request) {
  auto self = shared_from_this();
  Response failure;

  // Credits: one per 64 KB of the larger of what is sent and what may come back ([MS-SMB2]
  // 3.2.4.1.5).
  auto largest = std::max<size_t>(request.body.size() + kHeaderSize, request.expected);
  auto charge =
      multiCredit ? static_cast<uint32_t>(std::max<size_t>(1, (largest + 65535) / 65536)) : 1u;
  if (charge > kCreditTarget) {
    failure.status = kInvalidParameter;
    co_return failure;
  }

  // Outlives the send below, which registers it, for the reply to be delivered into.
  Pending waiting;
  {
    // Requests go out one at a time, each taking its message identifiers in order, and wait here,
    // holding the others back, while the server has granted too few credits for this one.
    auto held = co_await sending.lock();
    while (!failed && (credits < charge)) {
      creditWaiters.emplace_back();
      co_await Wake{creditWaiters.back(), false};
    }
    if (failed) {
      failure.status = failed;
      co_return failure;
    }

    Header header;
    header.command = request.command;
    header.creditCharge = multiCredit ? static_cast<uint16_t>(charge) : 0;
    credits -= charge;
    header.credits = static_cast<uint16_t>(
        charge + ((credits < kCreditTarget) ? std::min<uint32_t>(kCreditTarget - credits, 64) : 0));
    header.messageId = nextMessageId;
    nextMessageId += charge;
    header.sessionId = request.sessionId;
    header.treeId = request.treeId;
    if (request.sign && !request.encrypt) {
      header.flags |= kFlagSigned;
    }

    Bytes message;
    Writer writer(message);
    encode(header, writer);
    writer.bytes(request.body);
    if (header.flags & kFlagSigned) {
      uint8_t signature[16];
      if (!request.keys || !sign(signing, request.keys->keys.signing, message, signature)) {
        failure.status = kInvalidSignature;
        co_return failure;
      }
      memcpy(message.data() + kSignatureOffset, signature, sizeof(signature));
    }
    if (request.sent) {
      *request.sent = message;
    }

    Bytes frame(4);
    if (request.encrypt) {
      uint8_t nonce[16] = {};
      store64(nonce, ++nonceCount);
      memcpy(nonce + 8, nonceSalt, sizeof(nonceSalt));
      Bytes transformed;
      if (!request.keys || !encrypt(cipher, {request.keys->keys.encryption, keyLength(cipher)},
                                    request.sessionId, nonce, message, transformed)) {
        failure.status = kInvalidSignature;
        co_return failure;
      }
      frame.insert(frame.end(), transformed.begin(), transformed.end());
    } else {
      frame.insert(frame.end(), message.begin(), message.end());
    }
    auto length = frame.size() - 4;
    frame[1] = static_cast<uint8_t>(length >> 16);
    frame[2] = static_cast<uint8_t>(length >> 8);
    frame[3] = static_cast<uint8_t>(length);

    waiting.owner = this;
    waiting.messageId = header.messageId;
    waiting.encrypted = request.encrypt;
    waiting.sent = base::MonotonicClock::now();
    pending[header.messageId] = &waiting;
    watch();

    if (!co_await writeAll(frame)) {
      fail(kConnectionDisconnected);
    }
  }

  co_await Wake{waiting.waiter, waiting.done};
  co_return std::move(waiting.response);
}

void Connection::State::received(std::span<const uint8_t> frame) {
  Bytes plain;
  auto data = frame;
  auto encrypted = false;
  if (load32(frame.data()) == kTransformProtocolId) {
    auto session = sessions.find(transformSession(frame));
    if ((session == sessions.end()) || !session->second->ready ||
        !decrypt(cipher, {session->second->keys.decryption, keyLength(cipher)}, frame, plain)) {
      base::logWarning("A message from %s could not be decrypted.", host.c_str());
      fail(kInvalidSignature);
      return;
    }
    data = plain;
    encrypted = true;
  }

  // A compound response is several messages in one frame, each but the last naming where the next
  // starts.
  for (size_t offset = 0;;) {
    auto rest = data.subspan(offset);
    Header header;
    if (!decode(rest, header)) {
      fail(kInvalidNetworkResponse);
      return;
    }
    auto size = header.nextCommand ? header.nextCommand : rest.size();
    if ((size < kHeaderSize) || (size > rest.size())) {
      fail(kInvalidNetworkResponse);
      return;
    }
    dispatch(rest.first(size), header, encrypted);
    if (failed || !header.nextCommand) {
      return;
    }
    offset += header.nextCommand;
  }
}

bool Connection::State::verify(std::span<const uint8_t> message, const Header &header,
                               const SessionKeys &keys) {
  uint8_t expected[16];
  if (!sign(signing, keys.keys.signing, message, expected)) {
    return false;
  }
  uint8_t difference = 0;
  for (size_t index = 0; index < sizeof(expected); ++index) {
    difference |= static_cast<uint8_t>(expected[index] ^ header.signature[index]);
  }
  return !difference;
}

void Connection::State::dispatch(std::span<const uint8_t> message, const Header &header,
                                 bool encrypted) {
  if (!header.response()) {
    fail(kInvalidNetworkResponse);
    return;
  }

  // Lease breaks come unasked, and unsigned, since they belong to no session. Oplock breaks, which
  // only an open that asked for an oplock is sent, never come.
  if (header.messageId == kUnsolicitedMessage) {
    Reader reader(message);
    reader.seek(kHeaderSize);
    if ((header.command != Command::kOplockBreak) || (reader.u16() != kLeaseBreakSize)) {
      base::logDebug("%s sent an unasked %u.", host.c_str(), static_cast<unsigned>(header.command));
      return;
    }
    LeaseBreak broken;
    broken.epoch = reader.u16();
    broken.acknowledge = reader.u32() & kLeaseBreakAckRequired;
    auto key = reader.bytes(broken.key.size());
    broken.from = reader.u32();
    broken.to = reader.u32();
    if (!reader.ok()) {
      fail(kInvalidNetworkResponse);
      return;
    }
    std::copy(key.begin(), key.end(), broken.key.begin());
    if (leaseBroken) {
      leaseBroken(broken);
    }
    return;
  }

  auto found = pending.find(header.messageId);
  if (found == pending.end()) {
    return;
  }
  auto &request = *found->second;

  credits += header.credits;
  while (!creditWaiters.empty()) {
    executor.ready(creditWaiters.front());
    creditWaiters.pop_front();
  }

  // The server is working on it: the real answer follows, as long after as it takes.
  if ((header.status == kPending) && header.async()) {
    request.interim = true;
    return;
  }

  // What was sent encrypted must come back so; what came back signed is checked; and on a session
  // whose keys are known, nothing may come back unprotected but the two endings a server sends
  // unsigned.
  auto session = sessions.find(header.sessionId);
  auto established = (session != sessions.end()) && session->second->ready;
  auto intact = true;
  if (request.encrypted && !encrypted) {
    intact = false;
  } else if (!encrypted && established) {
    if (header.flags & kFlagSigned) {
      intact = verify(message, header, *session->second);
    } else {
      intact = (header.status == kUserSessionDeleted) || (header.status == kNetworkSessionExpired);
    }
  }
  if (!intact) {
    base::logWarning("A response from %s to %u was not signed as it should have been.",
                     host.c_str(), static_cast<unsigned>(header.command));
    fail(kInvalidSignature);
    return;
  }

  Response response;
  response.status = header.status;
  response.header = header;
  response.message.assign(message.begin(), message.end());
  complete(request, std::move(response));
}

namespace {

// Looks `host` up through the network service, which also answers for an address written out.
base::Async<Status> resolve(base::Executor &executor, const std::string &host,
                            std::vector<sockaddr_storage> &into, uint16_t port) {
  auto opened = co_await base::openService(executor, "network");
  if (!opened.ok()) {
    co_return kNameNotResolved;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Network::kInterfaceId);
  rpc::Network::Client network(transport);
  transport.start();
  auto request = network.resolveRequest();
  request.setName(host.c_str());
  request.setIpv4(true);
  request.setIpv6(true);
  auto answered = co_await request.send();
  transport.stop();
  if (!answered.ok()) {
    co_return kNameNotResolved;
  }
  for (auto address : answered.results().getAddresses()) {
    sockaddr_storage storage{};
    if (address.isIpv4() && (address.getIpv4().size() == 4)) {
      auto *ipv4 = reinterpret_cast<sockaddr_in *>(&storage);
      ipv4->sin_family = AF_INET;
      ipv4->sin_port = htons(port);
      memcpy(&ipv4->sin_addr, address.getIpv4().begin(), 4);
    } else if (address.isIpv6() && (address.getIpv6().size() == 16)) {
      auto *ipv6 = reinterpret_cast<sockaddr_in6 *>(&storage);
      ipv6->sin6_family = AF_INET6;
      ipv6->sin6_port = htons(port);
      memcpy(&ipv6->sin6_addr, address.getIpv6().begin(), 16);
    } else {
      continue;
    }
    into.push_back(storage);
  }
  co_return into.empty() ? kNameNotResolved : kSuccess;
}

// Connects a nonblocking socket, giving up when the connection fails, which the deadline the
// watcher keeps does by shutting the socket.
base::Async<Status> connectSocket(std::shared_ptr<Connection::State> state,
                                  const sockaddr_storage &address) {
  auto family = address.ss_family;
  state->socket = ::socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (state->socket < 0) {
    co_return kInsufficientResources;
  }
  EventHandle event;
  if (base::fileOperations()->readinessEvent(state->socket, &event)) {
    co_return kInsufficientResources;
  }
  state->readiness = base::Event(event);

  auto length = (family == AF_INET6) ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
  if (::connect(state->socket, reinterpret_cast<const sockaddr *>(&address),
                static_cast<socklen_t>(length)) &&
      (errno != EINPROGRESS)) {
    co_return (errno == ECONNREFUSED) ? kConnectionRefused : kHostUnreachable;
  }
  for (;;) {
    int error = 0;
    socklen_t size = sizeof(error);
    if (::getsockopt(state->socket, SOL_SOCKET, SO_ERROR, &error, &size)) {
      co_return kHostUnreachable;
    }
    if (error == ECONNREFUSED) {
      co_return kConnectionRefused;
    }
    if (error && (error != EINPROGRESS)) {
      co_return (error == ENETUNREACH) ? kNetworkUnreachable : kHostUnreachable;
    }
    sockaddr_storage peer{};
    socklen_t peerLength = sizeof(peer);
    if (!::getpeername(state->socket, reinterpret_cast<sockaddr *>(&peer), &peerLength)) {
      co_return kSuccess;
    }
    co_await base::Awaitable(state->executor, state->readiness.handle(),
                             base::readinessSignals(base::kReadinessWritable));
    if (state->failed) {
      co_return state->failed;
    }
  }
}

// Offsets count from the header, but the header is a multiple of eight bytes long, so aligning
// within the body aligns from the header too.
void context(Writer &writer, uint16_t type, const Bytes &data) {
  writer.align(8);
  writer.u16(type);
  writer.u16(static_cast<uint16_t>(data.size()));
  writer.u32(0);
  writer.bytes(data);
}

// NEGOTIATE, offering 3.1.1 alone with SHA-512 pre-authentication integrity, every cipher, and
// GMAC before CMAC for signing ([MS-SMB2] 2.2.3).
base::Async<Status> negotiate(std::shared_ptr<Connection::State> state) {
  uint8_t salt[32];
  if (getentropy(salt, sizeof(salt)) || getentropy(state->clientGuid, sizeof(state->clientGuid)) ||
      getentropy(state->nonceSalt, sizeof(state->nonceSalt))) {
    co_return kInsufficientResources;
  }

  Request request;
  request.command = Command::kNegotiate;
  Writer writer(request.body);
  writer.u16(36);
  writer.u16(1);
  writer.u16(kSigningEnabled | kSigningRequired);
  writer.u16(0);
  writer.u32(kCapabilityLeasing | kCapabilityLargeMtu | kCapabilityDirectoryLeasing |
             kCapabilityEncryption);
  writer.bytes(state->clientGuid);
  auto offsetAt = writer.size();
  writer.u32(0);
  writer.u16(3);
  writer.u16(0);
  writer.u16(kDialect);

  writer.align(8);
  writer.put32(offsetAt, static_cast<uint32_t>(writer.size() + kHeaderSize));
  {
    Bytes data;
    Writer preauth(data);
    preauth.u16(1);
    preauth.u16(sizeof(salt));
    preauth.u16(kSha512);
    preauth.bytes(salt);
    context(writer, kContextPreauth, data);
  }
  {
    Bytes data;
    Writer ciphers(data);
    ciphers.u16(4);
    ciphers.u16(static_cast<uint16_t>(Cipher::kAes128Gcm));
    ciphers.u16(static_cast<uint16_t>(Cipher::kAes256Gcm));
    ciphers.u16(static_cast<uint16_t>(Cipher::kAes128Ccm));
    ciphers.u16(static_cast<uint16_t>(Cipher::kAes256Ccm));
    context(writer, kContextEncryption, data);
  }
  {
    Bytes data;
    Writer algorithms(data);
    algorithms.u16(2);
    algorithms.u16(static_cast<uint16_t>(Signing::kAesGmac));
    algorithms.u16(static_cast<uint16_t>(Signing::kAesCmac));
    context(writer, kContextSigning, data);
  }

  Bytes sent;
  request.sent = &sent;
  auto response = co_await state->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  preauthenticate(state->preauth, sent);
  preauthenticate(state->preauth, response.message);

  Reader reader(response.view());
  reader.seek(kHeaderSize);
  reader.skip(2); // StructureSize
  reader.skip(2); // SecurityMode
  auto dialect = reader.u16();
  auto contexts = reader.u16();
  reader.skip(16); // ServerGuid
  auto capabilities = reader.u32();
  state->maxTransact = reader.u32();
  state->maxRead = reader.u32();
  state->maxWrite = reader.u32();
  reader.skip(16); // SystemTime, ServerStartTime
  reader.skip(4);  // the security buffer, an SPNEGO hint this client does not need
  auto contextsAt = reader.u32();
  if (!reader.ok()) {
    co_return kInvalidNetworkResponse;
  }
  if (dialect != kDialect) {
    co_return kDialectRefused;
  }
  state->multiCredit = capabilities & kCapabilityLargeMtu;
  state->leasing = capabilities & kCapabilityLeasing;
  state->directoryLeasing = capabilities & kCapabilityDirectoryLeasing;

  // A server that names no signing algorithm signs with CMAC; one with no cipher encrypts nothing.
  auto preauthenticated = false;
  reader.seek(contextsAt);
  for (unsigned index = 0; (index < contexts) && reader.ok(); ++index) {
    reader.seek((reader.offset() + 7) & ~size_t{7});
    auto type = reader.u16();
    auto length = reader.u16();
    reader.skip(4);
    Reader data(reader.bytes(length));
    switch (type) {
    case kContextPreauth:
      data.skip(4);
      preauthenticated = (data.u16() == kSha512) && data.ok();
      break;
    case kContextEncryption:
      if (data.u16() == 1) {
        auto cipher = static_cast<Cipher>(data.u16());
        if ((cipher >= Cipher::kAes128Ccm) && (cipher <= Cipher::kAes256Gcm)) {
          state->cipher = cipher;
        }
      }
      break;
    case kContextSigning:
      if (data.u16() == 1) {
        auto signing = static_cast<Signing>(data.u16());
        if ((signing == Signing::kAesCmac) || (signing == Signing::kAesGmac)) {
          state->signing = signing;
        }
      }
      break;
    default:
      break;
    }
  }
  if (!reader.ok() || !preauthenticated) {
    co_return kInvalidNetworkResponse;
  }
  co_return kSuccess;
}
} // namespace

base::Async<Status> Connection::open(base::Executor &executor, std::string host, uint16_t port,
                                     std::shared_ptr<Connection> &into) {
  std::vector<sockaddr_storage> addresses;
  if (auto status = co_await resolve(executor, host, addresses, port)) {
    co_return status;
  }

  Status status = kHostUnreachable;
  for (const auto &address : addresses) {
    auto state = std::make_shared<State>(executor);
    state->host = host;
    state->connecting = base::MonotonicClock::now() + kConnectTimeout;
    state->watch();
    status = co_await connectSocket(state, address);
    if (status) {
      state->fail(status);
      continue;
    }
    executor.spawn(readFrames(state));
    status = co_await negotiate(state);
    state->connecting.reset();
    if (status) {
      state->fail(status);
      if (status == kDialectRefused) {
        break;
      }
      continue;
    }
    into = std::shared_ptr<Connection>(new Connection(std::move(state)));
    co_return kSuccess;
  }
  co_return status;
}

Connection::Connection(std::shared_ptr<State> state) : state_(std::move(state)) {}

Connection::~Connection() { close(); }

void Connection::close() { state_->fail(kConnectionDisconnected); }

Status Connection::failure() const { return state_->failed; }

const std::string &Connection::host() const { return state_->host; }

Cipher Connection::cipher() const { return state_->cipher; }

Signing Connection::signing() const { return state_->signing; }

uint32_t Connection::maxRead() const { return state_->maxRead; }

uint32_t Connection::maxWrite() const { return state_->maxWrite; }

uint32_t Connection::maxTransact() const { return state_->maxTransact; }

void Connection::onLeaseBreak(std::function<void(const LeaseBreak &)> handler) {
  state_->leaseBroken = std::move(handler);
}

bool Connection::leasing() const { return state_->leasing; }

bool Connection::directoryLeasing() const { return state_->directoryLeasing; }

struct Session::State {
  uint64_t id = 0;
  bool encrypt = false;
  std::shared_ptr<SessionKeys> keys;
};

struct Tree::State {
  uint32_t id = 0;
  std::string share;
  uint32_t maximalAccess = 0;
  bool encrypt = false;

  // How many pieces the server copies for one request, how long each may be, and how much they come
  // to: what Windows and Samba take, until a server answers with less.
  uint32_t copyPieces = 16;
  uint32_t copyPiece = 1024 * 1024;
  uint32_t copyAtOnce = 16 * 1024 * 1024;
};

namespace {
Bytes setupBody(std::span<const uint8_t> token) {
  Bytes body;
  Writer writer(body);
  writer.u16(25);
  writer.u8(0);
  writer.u8(kSigningEnabled);
  writer.u32(0);
  writer.u32(0);
  writer.u16(static_cast<uint16_t>(kHeaderSize + 24));
  writer.u16(static_cast<uint16_t>(token.size()));
  writer.u64(0);
  writer.bytes(token);
  return body;
}

// The security buffer of a SESSION_SETUP response, and its session flags.
bool setupReply(const Response &response, std::span<const uint8_t> &token, uint16_t &flags) {
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  flags = reader.u16();
  auto offset = reader.u16();
  auto length = reader.u16();
  token = reader.at(offset, length);
  return reader.ok();
}
} // namespace

base::Async<Status> Connection::logon(Authenticator &authenticator,
                                      std::shared_ptr<Session> &into) {
  auto state = state_;
  auto keys = std::make_shared<SessionKeys>();
  uint8_t preauth[64];
  memcpy(preauth, state->preauth, sizeof(preauth));

  // NEGOTIATE_MESSAGE, answered with the challenge and the session's identifier.
  Request first;
  first.command = Command::kSessionSetup;
  first.body = setupBody(ntlm::negotiate());
  Bytes sent;
  first.sent = &sent;
  auto challenged = co_await state->transact(std::move(first));
  if (challenged.status != kMoreProcessingRequired) {
    co_return challenged.status ? challenged.status : kInvalidNetworkResponse;
  }
  preauthenticate(preauth, sent);
  preauthenticate(preauth, challenged.message);
  auto sessionId = challenged.header.sessionId;
  if (!sessionId) {
    co_return kInvalidNetworkResponse;
  }
  std::span<const uint8_t> token;
  uint16_t flags = 0;
  ntlm::Challenge challenge;
  if (!setupReply(challenged, token, flags) || !ntlm::parse(token, challenge)) {
    co_return kInvalidNetworkResponse;
  }

  // Windows clients name the service they expect, which a server may check.
  challenge.targetInfo = ntlm::withTargetName(challenge.targetInfo, "cifs/" + state->host);
  Login login;
  if (auto status = co_await authenticator.answer(challenge, login)) {
    co_return status;
  }
  ntlm::Authenticate message;
  message.user = login.user;
  message.domain = login.domain;
  message.ntResponse = std::move(login.ntResponse);
  message.lmResponse = std::move(login.lmResponse);
  Bytes authenticate;
  if (!ntlm::authenticate(message, authenticate) || (login.sessionKey.size() < 16)) {
    co_return kInvalidParameter;
  }

  Request second;
  second.command = Command::kSessionSetup;
  second.sessionId = sessionId;
  second.body = setupBody(authenticate);
  second.sent = &sent;
  // Registered first, so the final response, which is signed, is kept for checking below rather
  // than checked before the keys exist.
  state->sessions[sessionId] = keys;
  auto answered = co_await state->transact(std::move(second));
  if (answered.status) {
    state->sessions.erase(sessionId);
    co_return answered.status;
  }
  preauthenticate(preauth, sent);

  // The final response is not hashed: the keys derive from everything before it, and it is signed
  // with them.
  if (!setupReply(answered, token, flags) ||
      !derive({login.sessionKey.data(), 16}, preauth, state->cipher, keys->keys)) {
    state->sessions.erase(sessionId);
    co_return kInvalidNetworkResponse;
  }
  if (flags & (kSessionGuest | kSessionNull)) {
    state->sessions.erase(sessionId);
    co_return kLogonFailure;
  }
  if (!(answered.header.flags & kFlagSigned) ||
      !state->verify(answered.message, answered.header, *keys)) {
    state->sessions.erase(sessionId);
    co_return kInvalidSignature;
  }
  if ((flags & kSessionEncrypt) && (state->cipher == Cipher::kNone)) {
    state->sessions.erase(sessionId);
    co_return kNotSupported;
  }
  keys->ready = true;

  auto session = std::make_shared<Session::State>();
  session->id = sessionId;
  session->encrypt = flags & kSessionEncrypt;
  session->keys = keys;
  into = std::shared_ptr<Session>(new Session(shared_from_this(), std::move(session)));
  co_return kSuccess;
}

Session::Session(std::shared_ptr<Connection> connection, std::shared_ptr<State> state)
    : connection_(std::move(connection)), state_(std::move(state)) {}

Session::~Session() { connection_->state_->sessions.erase(state_->id); }

uint64_t Session::id() const { return state_->id; }

bool Session::encrypted() const { return state_->encrypt; }

base::Async<Status> Session::logoff() {
  Request request;
  request.command = Command::kLogoff;
  request.sessionId = state_->id;
  request.keys = state_->keys;
  request.sign = true;
  request.encrypt = state_->encrypt;
  Writer writer(request.body);
  writer.u16(4);
  writer.u16(0);
  auto response = co_await connection_->state_->transact(std::move(request));
  co_return response.status;
}

base::Async<Status> Session::connect(std::string share, bool encrypt, std::shared_ptr<Tree> &into) {
  auto connection = connection_->state_;
  if (encrypt && (connection->cipher == Cipher::kNone)) {
    co_return kNotSupported;
  }
  Bytes path;
  if (!toUtf16("\\\\" + connection->host + "\\" + share, path)) {
    co_return kObjectNameInvalid;
  }
  Request request;
  request.command = Command::kTreeConnect;
  request.sessionId = state_->id;
  request.keys = state_->keys;
  request.sign = true;
  request.encrypt = state_->encrypt;
  Writer writer(request.body);
  writer.u16(9);
  writer.u16(0);
  writer.u16(static_cast<uint16_t>(kHeaderSize + 8));
  writer.u16(static_cast<uint16_t>(path.size()));
  writer.bytes(path);
  auto response = co_await connection->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  reader.skip(2); // ShareType, Reserved
  auto flags = reader.u32();
  reader.skip(4); // Capabilities
  auto access = reader.u32();
  if (!reader.ok()) {
    co_return kInvalidNetworkResponse;
  }
  auto tree = std::make_shared<Tree::State>();
  tree->id = response.header.treeId;
  tree->share = std::move(share);
  tree->maximalAccess = access;
  tree->encrypt = encrypt || state_->encrypt || (flags & kShareFlagEncrypt);
  if (tree->encrypt && (connection->cipher == Cipher::kNone)) {
    co_return kNotSupported;
  }
  into = std::shared_ptr<Tree>(new Tree(shared_from_this(), std::move(tree)));
  co_return kSuccess;
}

Tree::Tree(std::shared_ptr<Session> session, std::shared_ptr<State> state)
    : session_(std::move(session)), state_(std::move(state)) {}

Tree::~Tree() = default;

const std::string &Tree::share() const { return state_->share; }

uint32_t Tree::id() const { return state_->id; }

uint32_t Tree::maximalAccess() const { return state_->maximalAccess; }

bool Tree::encrypted() const { return state_->encrypt; }

namespace {
Request treeRequest(const Session::State &session, const Tree::State &tree, Command command) {
  Request request;
  request.command = command;
  request.sessionId = session.id;
  request.treeId = tree.id;
  request.keys = session.keys;
  request.sign = true;
  request.encrypt = tree.encrypt;
  return request;
}

void putFileId(Writer &writer, FileId file) {
  writer.u64(file.persistent);
  writer.u64(file.volatileId);
}

Attributes readAttributes(Reader &reader) {
  Attributes attributes;
  attributes.created = reader.u64();
  attributes.accessed = reader.u64();
  attributes.written = reader.u64();
  attributes.changed = reader.u64();
  attributes.allocation = reader.u64();
  attributes.size = reader.u64();
  attributes.attributes = reader.u32();
  return attributes;
}

// A path without the separators it starts with, since paths on the wire are relative to the share.
std::string_view relative(std::string_view path) {
  path.remove_prefix(std::min(path.find_first_not_of('/'), path.size()));
  return path;
}
} // namespace

base::Async<Status> Tree::create(const Open &open, Opened &into) {
  Bytes name;
  if (!toWirePath(relative(open.path), name) || (name.size() > UINT16_MAX)) {
    co_return kObjectNameInvalid;
  }

  auto request = treeRequest(*session_->state_, *state_, Command::kCreate);
  Writer writer(request.body);
  writer.u16(57);
  writer.u8(0); // SecurityFlags
  writer.u8(open.lease ? kOplockLevelLease : 0);
  writer.u32(2); // ImpersonationLevel: impersonation
  writer.u64(0); // SmbCreateFlags
  writer.u64(0); // Reserved
  writer.u32(open.access);
  writer.u32(open.attributes);
  writer.u32(open.shareAccess);
  writer.u32(open.disposition);
  writer.u32(open.options);
  writer.u16(static_cast<uint16_t>(kHeaderSize + 56));
  writer.u16(static_cast<uint16_t>(name.size()));
  auto contextsAt = writer.size();
  writer.u32(0); // CreateContextsOffset
  writer.u32(0); // CreateContextsLength
  writer.bytes(name);
  // The buffer has at least one byte even for the root's empty name.
  if (name.empty()) {
    writer.u8(0);
  }

  // The contexts: each its header, its name padded to eight bytes, then its data, the header giving
  // where the next begins.
  size_t first = 0;
  size_t last = 0;
  auto begin = [&](const char *called, uint32_t length) {
    writer.align(8);
    auto start = writer.size();
    if (first) {
      writer.put32(last, static_cast<uint32_t>(start - last));
    } else {
      first = start;
    }
    last = start;
    writer.u32(0);               // Next: none yet
    writer.u16(16);              // NameOffset
    writer.u16(4);               // NameLength
    writer.u16(0);               // Reserved
    writer.u16(length ? 24 : 0); // DataOffset
    writer.u32(length);
    writer.bytes(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(called), 4));
    writer.u32(0);
  };
  if (open.lease) {
    begin(kLeaseContext, kLeaseContextData);
    writer.bytes(open.lease->key);
    writer.u32(open.lease->state);
    writer.u32(open.lease->parent ? kLeaseParentKeySet : 0);
    writer.u64(0); // LeaseDuration
    writer.bytes(open.lease->parent.value_or(LeaseKey{}));
    writer.u16(0); // Epoch
    writer.u16(0); // Reserved
  }
  if (open.identify) {
    begin(kIdentityContext, 0);
  }
  if (first) {
    writer.put32(contextsAt, static_cast<uint32_t>(kHeaderSize + first));
    writer.put32(contextsAt + 4, static_cast<uint32_t>(writer.size() - first));
  }
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  auto oplockLevel = reader.u8();
  reader.seek(kHeaderSize + 8);
  into.attributes = readAttributes(reader);
  reader.skip(4); // Reserved2
  into.id.persistent = reader.u64();
  into.id.volatileId = reader.u64();
  auto contexts = reader.u32();
  auto contextsLength = reader.u32();
  if (!reader.ok()) {
    co_return kInvalidNetworkResponse;
  }

  // What was granted of a lease, and the file's identity, are in the response's own contexts.
  into.lease = 0;
  into.epoch = 0;
  into.identity = 0;
  for (size_t at = contexts; contextsLength && (at < contexts + contextsLength);) {
    reader.seek(at);
    auto next = reader.u32();
    auto nameOffset = reader.u16();
    auto nameLength = reader.u16();
    reader.skip(2);
    auto dataOffset = reader.u16();
    auto dataLength = reader.u32();
    auto named = reader.at(at + nameOffset, nameLength);
    if (!reader.ok()) {
      co_return kInvalidNetworkResponse;
    }
    if ((nameLength == 4) && !memcmp(named.data(), kIdentityContext, 4) && (dataLength >= 8)) {
      reader.seek(at + dataOffset);
      into.identity = reader.u64();
    }
    if ((nameLength == 4) && !memcmp(named.data(), kLeaseContext, 4) && (dataLength >= 32) &&
        (oplockLevel == kOplockLevelLease) && open.lease) {
      reader.seek(at + dataOffset);
      auto key = reader.bytes(16);
      auto state = reader.u32();
      if (reader.ok() && std::equal(key.begin(), key.end(), open.lease->key.begin())) {
        into.lease = state;
      }
      // Version 2 goes on with the duration and the parent's key, then the epoch.
      if (dataLength >= kLeaseContextData) {
        reader.seek(at + dataOffset + 48);
        into.epoch = reader.u16();
      }
    }
    if (!reader.ok()) {
      co_return kInvalidNetworkResponse;
    }
    if (!next) {
      break;
    }
    at += next;
  }
  co_return kSuccess;
}

base::Async<Status> Tree::close(FileId file) {
  auto request = treeRequest(*session_->state_, *state_, Command::kClose);
  Writer writer(request.body);
  writer.u16(24);
  writer.u16(0);
  writer.u32(0);
  putFileId(writer, file);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  co_return response.status;
}

base::Async<Status> Tree::read(FileId file, uint64_t offset, uint32_t length, Bytes &into) {
  auto connection = session_->connection_->state_;
  length = std::min(length, connection->maxRead);
  auto request = treeRequest(*session_->state_, *state_, Command::kRead);
  request.expected = static_cast<uint32_t>(kHeaderSize + 16 + length);
  Writer writer(request.body);
  writer.u16(49);
  writer.u8(0x50); // Padding: the data's offset from the header
  writer.u8(0);    // Flags
  writer.u32(length);
  writer.u64(offset);
  putFileId(writer, file);
  writer.u32(0); // MinimumCount
  writer.u32(0); // Channel
  writer.u32(0); // RemainingBytes
  writer.u16(0); // ReadChannelInfoOffset
  writer.u16(0); // ReadChannelInfoLength
  writer.u8(0);  // the one byte of the buffer
  auto response = co_await connection->transact(std::move(request));
  // A pipe that holds more than was asked for answers what fit with kBufferOverflow.
  if (response.status && (response.status != kBufferOverflow)) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  auto dataOffset = reader.u8();
  reader.skip(1);
  auto dataLength = reader.u32();
  auto data = reader.at(dataOffset, dataLength);
  if (!reader.ok()) {
    co_return kInvalidNetworkResponse;
  }
  into.assign(data.begin(), data.end());
  co_return response.status;
}

base::Async<Status> Tree::write(FileId file, uint64_t offset, std::span<const uint8_t> data,
                                uint32_t &written) {
  auto connection = session_->connection_->state_;
  data = data.first(std::min<size_t>(data.size(), connection->maxWrite));
  auto request = treeRequest(*session_->state_, *state_, Command::kWrite);
  Writer writer(request.body);
  writer.u16(49);
  writer.u16(static_cast<uint16_t>(kHeaderSize + 48)); // DataOffset
  writer.u32(static_cast<uint32_t>(data.size()));
  writer.u64(offset);
  putFileId(writer, file);
  writer.u32(0); // Channel
  writer.u32(0); // RemainingBytes
  writer.u16(0); // WriteChannelInfoOffset
  writer.u16(0); // WriteChannelInfoLength
  writer.u32(0); // Flags
  writer.bytes(data);
  auto response = co_await connection->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 4);
  written = reader.u32();
  co_return reader.ok() ? kSuccess : kInvalidNetworkResponse;
}

base::Async<Status> Tree::flush(FileId file) {
  auto request = treeRequest(*session_->state_, *state_, Command::kFlush);
  Writer writer(request.body);
  writer.u16(24);
  writer.u16(0);
  writer.u32(0);
  putFileId(writer, file);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  co_return response.status;
}

namespace {
// SET_INFO of one FILE information class ([MS-SMB2] 2.2.39).
Request setInfo(const Session::State &session, const Tree::State &tree, FileId file,
                uint8_t infoClass, std::span<const uint8_t> data) {
  auto request = treeRequest(session, tree, Command::kSetInfo);
  Writer writer(request.body);
  writer.u16(33);
  writer.u8(kInfoFile);
  writer.u8(infoClass);
  writer.u32(static_cast<uint32_t>(data.size()));
  writer.u16(static_cast<uint16_t>(kHeaderSize + 32)); // BufferOffset
  writer.u16(0);
  writer.u32(0); // AdditionalInformation
  putFileId(writer, file);
  writer.bytes(data);
  return request;
}
} // namespace

base::Async<Status> Tree::setLength(FileId file, uint64_t length) {
  Bytes data;
  Writer(data).u64(length);
  auto response = co_await session_->connection_->state_->transact(
      setInfo(*session_->state_, *state_, file, kFileEndOfFileInformation, data));
  co_return response.status;
}

base::Async<Status> Tree::setBasic(FileId file, uint64_t written, uint32_t attributes) {
  Bytes data;
  Writer writer(data);
  writer.u64(0); // CreationTime
  writer.u64(0); // LastAccessTime
  writer.u64(written);
  writer.u64(0); // ChangeTime
  writer.u32(attributes);
  writer.u32(0);
  auto response = co_await session_->connection_->state_->transact(
      setInfo(*session_->state_, *state_, file, kFileBasicInformation, data));
  co_return response.status;
}

base::Async<Status> Tree::setDeleting(FileId file) {
  const uint8_t deleting[1] = {1};
  auto response = co_await session_->connection_->state_->transact(
      setInfo(*session_->state_, *state_, file, kFileDispositionInformation, deleting));
  co_return response.status;
}

base::Async<Status> Tree::rename(FileId file, const std::string &to, bool replace) {
  Bytes name;
  if (!toWirePath(relative(to), name)) {
    co_return kObjectNameInvalid;
  }
  Bytes data;
  Writer writer(data);
  writer.u8(replace ? 1 : 0);
  writer.zeros(7);
  writer.u64(0); // RootDirectory
  writer.u32(static_cast<uint32_t>(name.size()));
  writer.bytes(name);
  auto response = co_await session_->connection_->state_->transact(
      setInfo(*session_->state_, *state_, file, kFileRenameInformation, data));
  co_return response.status;
}

base::Async<Status> Tree::list(FileId directory, std::vector<Entry> &into) {
  auto connection = session_->connection_->state_;
  into.clear();
  for (auto restart = true;; restart = false) {
    auto limit = std::min(kListingBuffer, connection->maxTransact);
    auto request = treeRequest(*session_->state_, *state_, Command::kQueryDirectory);
    request.expected = static_cast<uint32_t>(kHeaderSize + 8 + limit);
    Bytes pattern;
    (void)toUtf16("*", pattern);
    Writer writer(request.body);
    writer.u16(33);
    writer.u8(kFileIdFullDirectoryInformation);
    writer.u8(restart ? kRestartScans : 0);
    writer.u32(0); // FileIndex
    putFileId(writer, directory);
    writer.u16(static_cast<uint16_t>(kHeaderSize + 32));
    writer.u16(static_cast<uint16_t>(pattern.size()));
    writer.u32(limit);
    writer.bytes(pattern);
    auto response = co_await connection->transact(std::move(request));
    if (response.status == kNoMoreFiles) {
      co_return kSuccess;
    }
    if (response.status) {
      co_return response.status;
    }
    Reader reader(response.view());
    reader.seek(kHeaderSize + 2);
    auto offset = reader.u16();
    auto length = reader.u32();
    auto buffer = reader.at(offset, length);
    if (!reader.ok()) {
      co_return kInvalidNetworkResponse;
    }

    // FILE_ID_FULL_DIR_INFORMATION records ([MS-FSCC] 2.4.18), each naming where the next starts.
    for (size_t at = 0; at < buffer.size();) {
      Reader record(buffer.subspan(at));
      auto next = record.u32();
      record.skip(4); // FileIndex
      Entry entry;
      entry.attributes.created = record.u64();
      entry.attributes.accessed = record.u64();
      entry.attributes.written = record.u64();
      entry.attributes.changed = record.u64();
      entry.attributes.size = record.u64();
      entry.attributes.allocation = record.u64();
      entry.attributes.attributes = record.u32();
      auto nameLength = record.u32();
      record.skip(8); // EaSize, Reserved
      entry.fileId = record.u64();
      auto name = record.bytes(nameLength);
      if (!record.ok()) {
        co_return kInvalidNetworkResponse;
      }
      entry.name = fromWireName(name);
      if ((entry.name != ".") && (entry.name != "..")) {
        into.push_back(std::move(entry));
      }
      if (!next) {
        break;
      }
      at += next;
    }
  }
}

base::Async<Status> Tree::notify(FileId directory) {
  auto request = treeRequest(*session_->state_, *state_, Command::kChangeNotify);
  request.expected = static_cast<uint32_t>(kHeaderSize + 8 + kNotifyBuffer);
  Writer writer(request.body);
  writer.u16(32);
  writer.u16(0); // Flags: this directory alone
  writer.u32(kNotifyBuffer);
  putFileId(writer, directory);
  writer.u32(kNotifyNames | kNotifyContents);
  writer.u32(0);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  co_return response.status;
}

base::Async<Status> Tree::acknowledge(const LeaseKey &key, uint32_t state) {
  auto request = treeRequest(*session_->state_, *state_, Command::kOplockBreak);
  Writer writer(request.body);
  writer.u16(kLeaseAcknowledgmentSize);
  writer.u16(0); // Reserved
  writer.u32(0); // Flags
  writer.bytes(key);
  writer.u32(state);
  writer.u64(0); // LeaseDuration
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  co_return response.status;
}

base::Async<Status> Tree::attributes(FileId file, Attributes &into) {
  auto request = treeRequest(*session_->state_, *state_, Command::kQueryInfo);
  constexpr uint32_t kLength = 56;
  request.expected = static_cast<uint32_t>(kHeaderSize + 8 + kLength);
  Writer writer(request.body);
  writer.u16(41);
  writer.u8(kInfoFile);
  writer.u8(kFileNetworkOpenInformation);
  writer.u32(kLength);
  writer.u16(0); // InputBufferOffset
  writer.u16(0);
  writer.u32(0); // InputBufferLength
  writer.u32(0); // AdditionalInformation
  writer.u32(0); // Flags
  putFileId(writer, file);
  writer.u8(0); // the one byte of the buffer StructureSize counts
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  auto offset = reader.u16();
  auto length = reader.u32();
  Reader info(reader.at(offset, length));
  into = readAttributes(info);
  co_return (reader.ok() && info.ok()) ? kSuccess : kInvalidNetworkResponse;
}

base::Async<Status> Tree::identity(FileId file, uint64_t &into) {
  auto request = treeRequest(*session_->state_, *state_, Command::kQueryInfo);
  constexpr uint32_t kLength = 8;
  request.expected = static_cast<uint32_t>(kHeaderSize + 8 + kLength);
  Writer writer(request.body);
  writer.u16(41);
  writer.u8(kInfoFile);
  writer.u8(kFileInternalInformation);
  writer.u32(kLength);
  writer.u16(0);
  writer.u16(0);
  writer.u32(0);
  writer.u32(0);
  writer.u32(0);
  putFileId(writer, file);
  writer.u8(0);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  auto offset = reader.u16();
  auto length = reader.u32();
  Reader info(reader.at(offset, length));
  into = info.u64();
  co_return (reader.ok() && info.ok()) ? kSuccess : kInvalidNetworkResponse;
}

base::Async<Status> Tree::space(FileId file, Space &into) {
  auto request = treeRequest(*session_->state_, *state_, Command::kQueryInfo);
  constexpr uint32_t kLength = 32;
  request.expected = static_cast<uint32_t>(kHeaderSize + 8 + kLength);
  Writer writer(request.body);
  writer.u16(41);
  writer.u8(kInfoFilesystem);
  writer.u8(kFileFsFullSizeInformation);
  writer.u32(kLength);
  writer.u16(0);
  writer.u16(0);
  writer.u32(0);
  writer.u32(0);
  writer.u32(0);
  putFileId(writer, file);
  writer.u8(0);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  if (response.status) {
    co_return response.status;
  }
  Reader reader(response.view());
  reader.seek(kHeaderSize + 2);
  auto offset = reader.u16();
  auto length = reader.u32();
  Reader info(reader.at(offset, length));
  into.totalUnits = info.u64();
  into.availableUnits = info.u64(); // CallerAvailableAllocationUnits
  info.skip(8);                     // ActualAvailableAllocationUnits
  into.sectorsPerUnit = info.u32();
  into.bytesPerSector = info.u32();
  co_return (reader.ok() && info.ok()) ? kSuccess : kInvalidNetworkResponse;
}

base::Async<Status> Tree::control(FileId file, uint32_t code, std::span<const uint8_t> input,
                                  uint32_t limit, Bytes &output) {
  auto request = treeRequest(*session_->state_, *state_, Command::kIoctl);
  request.expected = static_cast<uint32_t>(kHeaderSize + 48 + limit);
  Writer writer(request.body);
  writer.u16(57);
  writer.u16(0);
  writer.u32(code);
  putFileId(writer, file);
  writer.u32(input.empty() ? 0 : static_cast<uint32_t>(kHeaderSize + 56)); // InputOffset
  writer.u32(static_cast<uint32_t>(input.size()));
  writer.u32(0); // MaxInputResponse
  writer.u32(0); // OutputOffset
  writer.u32(0); // OutputCount
  writer.u32(limit);
  writer.u32(1); // SMB2_0_IOCTL_IS_FSCTL
  writer.u32(0);
  writer.bytes(input);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  Reader reader(response.view());
  reader.seek(kHeaderSize);
  auto answered = (response.status == kInvalidParameter) && (reader.u16() == 49);
  if (response.status && (response.status != kBufferOverflow) && !answered) {
    co_return response.status;
  }
  reader.seek(kHeaderSize + 32);
  auto offset = reader.u32();
  auto count = reader.u32();
  auto data = reader.at(offset, count);
  if (!reader.ok()) {
    co_return kInvalidNetworkResponse;
  }
  output.assign(data.begin(), data.end());
  co_return response.status;
}

base::Async<Status> Tree::copySource(FileId file, CopySource &into) {
  Bytes answer;
  auto status = co_await control(file, kRequestResumeKey, {}, kResumeKeyAnswer, answer);
  if (status) {
    co_return status;
  }
  if (answer.size() < into.size()) {
    co_return kInvalidNetworkResponse;
  }
  std::copy_n(answer.begin(), into.size(), into.begin());
  co_return kSuccess;
}

base::Async<Status> Tree::copy(const CopySource &from, uint64_t fromOffset, FileId into,
                               uint64_t offset, uint64_t length, uint64_t &copied) {
  copied = 0;
  auto state = state_;
  for (;;) {
    auto piece = state->copyPiece;
    auto total =
        std::min({length, uint64_t{state->copyAtOnce}, uint64_t{piece} * state->copyPieces});
    if (!total) {
      co_return kInvalidParameter;
    }
    auto pieces = static_cast<uint32_t>((total + piece - 1) / piece);
    Bytes request;
    Writer writer(request);
    writer.bytes(from);
    writer.u32(pieces);
    writer.u32(0);
    for (uint64_t done = 0; done < total; done += piece) {
      writer.u64(fromOffset + done);
      writer.u64(offset + done);
      writer.u32(static_cast<uint32_t>(std::min<uint64_t>(piece, total - done)));
      writer.u32(0);
    }

    Bytes answer;
    auto status = co_await control(into, kCopyChunkWrite, request, kCopyChunkAnswer, answer);
    Reader reader(answer);
    auto taken = reader.u32();
    auto takenPiece = reader.u32();
    auto takenAtOnce = reader.u32();
    if (!status) {
      if (!reader.ok() || !takenAtOnce || (takenAtOnce > total)) {
        co_return kInvalidNetworkResponse;
      }
      copied = takenAtOnce;
      co_return kSuccess;
    }

    // Asked for more than the server takes, which it answers with what that is.
    if ((status != kInvalidParameter) || !reader.ok() || !taken || !takenPiece || !takenAtOnce ||
        ((taken >= state->copyPieces) && (takenPiece >= state->copyPiece) &&
         (takenAtOnce >= state->copyAtOnce))) {
      co_return status;
    }
    state->copyPieces = std::min(state->copyPieces, taken);
    state->copyPiece = std::min(state->copyPiece, takenPiece);
    state->copyAtOnce = std::min(state->copyAtOnce, takenAtOnce);
  }
}

base::Async<Status> Tree::disconnect() {
  auto request = treeRequest(*session_->state_, *state_, Command::kTreeDisconnect);
  Writer writer(request.body);
  writer.u16(4);
  writer.u16(0);
  auto response = co_await session_->connection_->state_->transact(std::move(request));
  co_return response.status;
}

base::Async<Status> Session::shares(std::vector<Share> &into) {
  std::shared_ptr<Tree> ipc;
  if (auto status = co_await connect("IPC$", false, ipc)) {
    co_return status;
  }
  Open open;
  open.path = std::string(srvsvc::kPipe);
  open.access = kPipeAccess;
  open.shareAccess = kShareRead | kShareWrite;
  Opened pipe;
  if (auto status = co_await ipc->create(open, pipe)) {
    (void)co_await ipc->disconnect();
    co_return status;
  }

  // One exchange through the pipe: a PDU written, and the fragments of the answer read until the
  // last, the first through the same call and any more by reading the pipe.
  auto exchange = [&](Bytes pdu, Bytes &answer) -> base::Async<Status> {
    auto status =
        co_await ipc->control(pipe.id, kFsctlPipeTransceive, pdu, srvsvc::kFragment, answer);
    while ((status == kBufferOverflow) || ((status == kSuccess) && !srvsvc::complete(answer))) {
      Bytes more;
      status = co_await ipc->read(pipe.id, 0, srvsvc::kFragment, more);
      if (more.empty() && !status) {
        status = kInvalidNetworkResponse;
      }
      answer.insert(answer.end(), more.begin(), more.end());
    }
    co_return status;
  };

  Bytes answer;
  auto status = co_await exchange(srvsvc::bind(1), answer);
  if (!status && !srvsvc::bound(answer)) {
    status = kNotSupported;
  }
  Bytes request;
  if (!status && !srvsvc::enumerate(2, connection_->host(), request)) {
    status = kObjectNameInvalid;
  }
  if (!status) {
    status = co_await exchange(std::move(request), answer);
  }
  std::vector<srvsvc::Listed> listed;
  uint32_t error = 0;
  if (!status && !srvsvc::shares(answer, listed, error)) {
    status = kInvalidNetworkResponse;
  }
  if (!status && error) {
    // WERROR 5 is ERROR_ACCESS_DENIED.
    status = (error == 5) ? kAccessDenied : kNotSupported;
  }
  (void)co_await ipc->close(pipe.id);
  (void)co_await ipc->disconnect();
  if (status) {
    co_return status;
  }
  into.clear();
  for (auto &share : listed) {
    into.push_back({std::move(share.name), std::move(share.remark), share.type});
  }
  co_return kSuccess;
}
} // namespace desktop::smb
