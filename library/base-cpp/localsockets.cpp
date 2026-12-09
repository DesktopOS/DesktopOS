/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Local (AF_UNIX) sockets in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "localsockets.h"

#include <abi-bits/errno.h>
#include <algorithm>
#include <base/process.h>
#include <base/signal.h>
#include <base/system/channel.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

namespace desktop::files {
namespace {

// The kernel's limits on one message (see <base/system/channel.h>).
constexpr size_t kMaxMessage = 65536;
constexpr size_t kMaxHandles = 64;

// What SO_RCVBUF and SO_SNDBUF report: the most a channel queues for its reader.
constexpr int kQueueBytes = 1024 * 1024;

// A message carrying descriptors starts with this, then one record per descriptor, in the order
// they were given, then the bytes they travel with. Every other message is only bytes. The kernel
// says which a message is: only these carry handles. See services/local-sockets.md#messages.
struct PassedHeader {
  uint16_t count;
  uint16_t reserved;
};

struct PassedRecord {
  uint8_t kind;
  uint8_t type;

  // How many of the message's handles, in order, belong to this descriptor: up to two, the
  // descriptor's own handle and then a file's position.
  uint8_t handles;
  uint8_t reserved;

  // A file's or device's; see PassedDescriptor.
  uint32_t flags;
  uint32_t mode;
  uint32_t reserved2;
  uint64_t device;
  uint64_t inode;
  uint64_t modified;
};

// The most handles one descriptor travels with.
constexpr size_t kMaxHandlesPerDescriptor = 2;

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

// Copies `count` bytes between a buffer and the iovecs, from byte `skip` of them.
template <bool kIntoVectors>
void copyVectors(const msghdr &message, size_t skip, uint8_t *bytes, size_t count) {
  for (int index = 0; (index < message.msg_iovlen) && count; ++index) {
    auto &vector = message.msg_iov[index];
    if (skip >= vector.iov_len) {
      skip -= vector.iov_len;
      continue;
    }

    auto *at = static_cast<uint8_t *>(vector.iov_base) + skip;
    auto step = std::min(count, vector.iov_len - skip);
    if constexpr (kIntoVectors) {
      memcpy(at, bytes, step);
    } else {
      memcpy(bytes, at, step);
    }
    bytes += step;
    count -= step;
    skip = 0;
  }
}

// The run of bytes from byte `skip` of the iovecs that one iovec holds, at most `most` long.
iovec runAt(const msghdr &message, size_t skip, size_t most) {
  for (int index = 0; index < message.msg_iovlen; ++index) {
    auto &vector = message.msg_iov[index];
    if (skip < vector.iov_len) {
      return {static_cast<uint8_t *>(vector.iov_base) + skip,
              std::min(most, vector.iov_len - skip)};
    }
    skip -= vector.iov_len;
  }
  return {nullptr, 0};
}

// Waits for `signals` on `object` until `deadline` (kDeadlineNever for none). Zero when one is set,
// ETIMEDOUT when the deadline passed, EINTR for a caught attention event (see
// base::awaitSignals), ENOMEM if the wait could not be made.
int waitFor(Handle object, uint32_t signals, uint64_t deadline) {
  return base::awaitSignals(object, signals, deadline);
}

// The descriptors in a message's SCM_RIGHTS control messages, as they will travel. EINVAL for any
// other control message, and ETOOMANYREFS for descriptors needing more handles than one message
// can carry.
int collect(const msghdr &message, std::vector<PassedDescriptor> &passed) {
  if (!message.msg_control || !message.msg_controllen) {
    return 0;
  }

  for (auto *header = CMSG_FIRSTHDR(&message); header;
       header = CMSG_NXTHDR(const_cast<msghdr *>(&message), header)) {
    if ((header->cmsg_len < CMSG_LEN(0)) || (header->cmsg_level != SOL_SOCKET) ||
        (header->cmsg_type != SCM_RIGHTS)) {
      return EINVAL;
    }

    auto count = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    const auto *descriptors = CMSG_DATA(header);
    for (size_t index = 0; index < count; ++index) {
      if (passed.size() == kMaxHandles) {
        return ETOOMANYREFS;
      }

      int descriptor;
      memcpy(&descriptor, descriptors + index * sizeof(int), sizeof(int));
      PassedDescriptor travelling;
      if (auto error = passDescriptor(descriptor, travelling)) {
        return error;
      }
      passed.push_back(std::move(travelling));
    }
  }

  size_t handles = 0;
  for (const auto &one : passed) {
    handles += one.handleCount();
  }
  return (handles > kMaxHandles) ? ETOOMANYREFS : 0;
}

// The front of a message carrying `passed`, with room after it for `bytes` more, and its handles.
size_t frame(std::vector<PassedDescriptor> &passed, size_t bytes, std::vector<uint8_t> &into,
             Handle *handles) {
  PassedHeader header{static_cast<uint16_t>(passed.size()), 0};
  auto front = sizeof(header) + passed.size() * sizeof(PassedRecord);
  into.resize(front + bytes);
  memcpy(into.data(), &header, sizeof(header));

  size_t count = 0;
  for (size_t index = 0; index < passed.size(); ++index) {
    auto &one = passed[index];
    PassedRecord record{};
    record.kind = static_cast<uint8_t>(one.kind);
    record.type = one.type;
    record.handles = static_cast<uint8_t>(one.handleCount());
    record.flags = one.flags;
    record.mode = one.mode;
    record.device = one.device;
    record.inode = one.inode;
    record.modified = one.modified;
    memcpy(into.data() + sizeof(header) + index * sizeof(record), &record, sizeof(record));
    if (one.handle.isValid()) {
      handles[count++] = one.handle;
    }
    if (one.position.isValid()) {
      handles[count++] = one.position;
    }
  }
  return count;
}

// Gives up the handles a written message took.
void sent(std::vector<PassedDescriptor> &passed) {
  for (auto &one : passed) {
    (void)one.release();
    (void)one.releasePosition();
  }
}

// Places received descriptors and reports them in one SCM_RIGHTS control message, as many as the
// control buffer has room for. The rest are closed, and MSG_CTRUNC says so.
void deliver(msghdr &message, socklen_t control, std::vector<PassedDescriptor> &received) {
  auto room = static_cast<size_t>(control);
  auto fits = (message.msg_control && (room >= CMSG_LEN(sizeof(int))))
                  ? (room - CMSG_LEN(0)) / sizeof(int)
                  : 0;

  std::vector<int> placed;
  for (auto &one : received) {
    int descriptor = -1;
    if ((placed.size() < fits) && !placePassed(std::move(one), &descriptor)) {
      placed.push_back(descriptor);
    } else {
      message.msg_flags |= MSG_CTRUNC;
    }
  }

  if (placed.empty()) {
    message.msg_controllen = 0;
    return;
  }

  auto *header = reinterpret_cast<cmsghdr *>(message.msg_control);
  header->cmsg_len = CMSG_LEN(placed.size() * sizeof(int));
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  memcpy(CMSG_DATA(header), placed.data(), placed.size() * sizeof(int));
  message.msg_controllen =
      static_cast<socklen_t>(std::min<size_t>(CMSG_SPACE(placed.size() * sizeof(int)), room));
}

// The descriptors a message carrying them describes, with the handles that arrived with it. False
// if the front does not match the handles, in which case every handle is closed.
bool unframe(const std::vector<uint8_t> &bytes, const HandleInfo *handles, size_t count,
             std::vector<PassedDescriptor> &into, size_t &front) {
  PassedHeader header{};
  auto valid = bytes.size() >= sizeof(header);
  if (valid) {
    memcpy(&header, bytes.data(), sizeof(header));
    front = sizeof(header) + size_t{header.count} * sizeof(PassedRecord);
    valid = front <= bytes.size();
  }

  size_t used = 0;
  for (size_t index = 0; valid && (index < header.count); ++index) {
    PassedRecord record;
    memcpy(&record, bytes.data() + sizeof(header) + index * sizeof(record), sizeof(record));

    PassedDescriptor one;
    one.kind = static_cast<PassedDescriptor::Kind>(record.kind);
    one.type = record.type;
    one.flags = record.flags;
    one.mode = record.mode;
    one.device = record.device;
    one.inode = record.inode;
    one.modified = record.modified;
    if ((record.handles > kMaxHandlesPerDescriptor) || (used + record.handles > count)) {
      valid = false;
      break;
    }
    if (record.handles) {
      one.handle = handles[used].handle;
      one.rights = handles[used].rights;
      one.object = handles[used].type;
      ++used;
    }
    if (record.handles > 1) {
      one.position = handles[used].handle;
      one.positionObject = handles[used].type;
      ++used;
    }
    into.push_back(std::move(one));
  }

  if (!valid || (used != count)) {
    into.clear();
    for (size_t index = used; index < count; ++index) {
      (void)base::handleClose(handles[index].handle);
    }
    return false;
  }
  return true;
}
} // namespace

PassedDescriptor::PassedDescriptor(PassedDescriptor &&other) noexcept
    : kind(other.kind), type(other.type), flags(other.flags), device(other.device),
      inode(other.inode), modified(other.modified), mode(other.mode), handle(other.release()),
      rights(other.rights), object(other.object), position(other.releasePosition()),
      positionObject(other.positionObject) {}

PassedDescriptor &PassedDescriptor::operator=(PassedDescriptor &&other) noexcept {
  if (this != &other) {
    if (handle.isValid()) {
      (void)base::handleClose(handle);
    }
    if (position.isValid()) {
      (void)base::handleClose(position);
    }
    kind = other.kind;
    type = other.type;
    flags = other.flags;
    device = other.device;
    inode = other.inode;
    modified = other.modified;
    mode = other.mode;
    rights = other.rights;
    object = other.object;
    positionObject = other.positionObject;
    handle = other.release();
    position = other.releasePosition();
  }
  return *this;
}

PassedDescriptor::~PassedDescriptor() {
  if (handle.isValid()) {
    (void)base::handleClose(handle);
  }
  if (position.isValid()) {
    (void)base::handleClose(position);
  }
}

int writeSpawned(std::vector<PassedDescriptor> &passed, const std::vector<int> &at,
                 Handle *channel) {
  ChannelHandle near;
  ChannelHandle far;
  if (auto error = base::channelCreate(&near, &far); error != SystemCallError::kSuccess) {
    return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
  }
  base::Channel writer(near);
  base::Channel reader(far);

  // As many descriptors to a message as it can carry the handles of.
  for (size_t first = 0, count = 0; first < passed.size(); first += count) {
    std::vector<PassedDescriptor> batch;
    size_t taken = 0;
    for (count = 0; (first + count < passed.size()) &&
                    (taken + passed[first + count].handleCount() <= kMaxHandles);
         ++count) {
      taken += passed[first + count].handleCount();
      batch.push_back(std::move(passed[first + count]));
    }

    std::vector<uint8_t> bytes;
    Handle handles[kMaxHandles];
    auto carried = frame(batch, count * sizeof(int32_t), bytes, handles);
    auto front = bytes.size() - count * sizeof(int32_t);
    for (size_t index = 0; index < count; ++index) {
      auto number = static_cast<int32_t>(at[first + index]);
      memcpy(bytes.data() + front + index * sizeof(number), &number, sizeof(number));
    }

    if (base::channelWrite(writer.handle(), bytes.data(), bytes.size(), handles, carried) !=
        SystemCallError::kSuccess) {
      return ENOMEM;
    }
    sent(batch);
  }

  *channel = reader.release();
  return 0;
}

int readSpawned(Handle channel, std::vector<PassedDescriptor> &passed, std::vector<int> &at) {
  ChannelHandle reader(static_cast<uint64_t>(channel));
  std::vector<uint8_t> bytes(kMaxMessage);
  HandleInfo handles[kMaxHandles];
  for (;;) {
    bytes.resize(kMaxMessage);
    auto size = bytes.size();
    size_t count = kMaxHandles;
    auto error = base::channelRead(reader, bytes.data(), &size, handles, &count);
    if ((error == SystemCallError::kNotReady) || (error == SystemCallError::kPeerClosed)) {
      return 0;
    }
    if (error != SystemCallError::kSuccess) {
      return EIO;
    }
    bytes.resize(size);

    // A message that does not say where each of its descriptors goes places none of them.
    std::vector<PassedDescriptor> batch;
    size_t front = 0;
    if (!unframe(bytes, handles, count, batch, front) ||
        ((size - front) != batch.size() * sizeof(int32_t))) {
      continue;
    }
    for (size_t index = 0; index < batch.size(); ++index) {
      int32_t number = 0;
      memcpy(&number, bytes.data() + front + index * sizeof(number), sizeof(number));
      passed.push_back(std::move(batch[index]));
      at.push_back(number);
    }
  }
}

int LocalSocket::pair(int type, std::shared_ptr<LocalSocket> &first,
                      std::shared_ptr<LocalSocket> &second) {
  ChannelHandle one;
  ChannelHandle other;
  if (auto error = base::channelCreate(&one, &other); error != SystemCallError::kSuccess) {
    return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
  }

  first = std::make_shared<LocalSocket>(type);
  second = std::make_shared<LocalSocket>(type);
  first->paired_ = second->paired_ = true;
  (void)first->attach(base::Channel(one), ChannelRights::kAll, {});
  (void)second->attach(base::Channel(other), ChannelRights::kAll, {});
  return 0;
}

int LocalSocket::attach(base::Channel connection, ChannelRights rights, std::string peer,
                        std::string program) {
  std::lock_guard held(lock_);
  auto state = state_.load(std::memory_order_relaxed);
  if (state == State::kConnected) {
    return EISCONN;
  }
  if ((state != State::kUnconnected) && (state != State::kBound)) {
    return EINVAL;
  }

  channel_ = std::move(connection);
  rights_ = rights;
  peer_ = std::move(peer);
  program_ = std::move(program);

  // A socket passed here may have been shut down by another holder already.
  uint32_t signals = 0;
  if (base::objectSignals(channel_.handle(), &signals) == SystemCallError::kSuccess) {
    readShut_.store(signals & kShutRead, std::memory_order_relaxed);
    writeShut_.store(signals & kShutWrite, std::memory_order_relaxed);
  }
  state_.store(State::kConnected, std::memory_order_release);
  return 0;
}

int LocalSocket::listenOn(base::Channel listener, ChannelRights rights) {
  std::lock_guard held(lock_);
  auto state = state_.load(std::memory_order_relaxed);
  if ((state != State::kUnconnected) && (state != State::kBound)) {
    return EINVAL;
  }

  channel_ = std::move(listener);
  rights_ = rights;
  state_.store(State::kListening, std::memory_order_release);
  return 0;
}

int LocalSocket::bindTo(std::string name, std::string path) {
  std::lock_guard held(lock_);
  if ((state_.load(std::memory_order_relaxed) != State::kUnconnected) || !name_.empty()) {
    return EINVAL;
  }
  name_ = std::move(name);
  path_ = std::move(path);
  state_.store(State::kBound, std::memory_order_release);
  return 0;
}

std::string LocalSocket::boundPath() const {
  std::lock_guard held(lock_);
  return path_;
}

bool LocalSocket::fresh() const {
  return state_.load(std::memory_order_acquire) == State::kUnconnected;
}

bool LocalSocket::listening() const {
  return state_.load(std::memory_order_acquire) == State::kListening;
}

bool LocalSocket::connected() const {
  return state_.load(std::memory_order_acquire) == State::kConnected;
}

base::ChannelRef LocalSocket::channel() const {
  auto state = state_.load(std::memory_order_acquire);
  if ((state != State::kConnected) && (state != State::kListening)) {
    return base::ChannelRef();
  }
  return base::ChannelRef(channel_.handle());
}

bool LocalSocket::blocking(int flags) const {
  return !(flags & MSG_DONTWAIT) && !nonblocking.load(std::memory_order_relaxed);
}

int LocalSocket::wait(uint32_t signals, int64_t started, int64_t timeout) {
  auto deadline = kDeadlineNever;
  if (timeout > 0) {
    deadline = static_cast<uint64_t>(std::max<int64_t>(0, started + timeout)) * 1000;
  }
  auto waited = waitFor(channel().handle(), signals, deadline);
  return (waited == ETIMEDOUT) ? EAGAIN : waited;
}

int LocalSocket::accept(base::Channel &connection, ChannelRights &rights, std::string &program) {
  if (!listening()) {
    return EINVAL;
  }

  auto listener = channel();
  auto started = now();
  // A connection is one handle, with the connecting program's name if the file system knows it.
  std::string name;
  std::vector<HandleInfo> handles(1);
  for (;;) {
    auto size = name.size();
    auto count = handles.size();
    auto error = base::channelRead(listener.handle(), name.data(), &size, handles.data(), &count);
    if (error == SystemCallError::kSuccess) {
      if ((count == 1) && (handles[0].type == ObjectType::kChannel)) {
        connection = base::Channel(ChannelHandle(static_cast<uint64_t>(handles[0].handle)));
        rights = ChannelRights(static_cast<uint64_t>(handles[0].rights));
        name.resize(size);
        program = std::move(name);
        return 0;
      }
      // Nothing the file system sends; dropped rather than given to the program.
      for (size_t index = 0; index < count; ++index) {
        (void)base::handleClose(handles[index].handle);
      }
      continue;
    }

    if (error == SystemCallError::kBufferTooSmall) {
      name.resize(std::max(name.size(), size));
      handles.resize(std::max(handles.size(), count));
      continue;
    }

    // The file system serving the name has gone, so no connection can arrive. Linux's listener
    // would wait for ever; reporting it lets the program stop.
    if (error == SystemCallError::kPeerClosed) {
      return ECONNABORTED;
    }
    if (error != SystemCallError::kNotReady) {
      return EINVAL;
    }

    if (!blocking(0)) {
      return EAGAIN;
    }
    if (auto waited = wait(kSignalReady | kSignalPeerClosed, started,
                           receiveTimeout.load(std::memory_order_relaxed))) {
      return waited;
    }
  }
}

bool LocalSocket::shut(uint32_t which) const {
  auto &flag = (which == kShutRead) ? readShut_ : writeShut_;
  if (flag.load(std::memory_order_acquire)) {
    return true;
  }
  uint32_t signals = 0;
  return (base::objectSignals(channel().handle(), &signals) == SystemCallError::kSuccess) &&
         (signals & which);
}

int LocalSocket::write(const void *bytes, size_t size, const Handle *handles, size_t count,
                       int flags, int64_t started) {
  auto connection = channel();
  for (;;) {
    switch (base::channelWrite(connection.handle(), bytes, size, handles, count)) {
    case SystemCallError::kSuccess:
      return 0;
    case SystemCallError::kPeerClosed:
      return EPIPE;
    case SystemCallError::kNotReady:
      break;
    case SystemCallError::kNoMemory:
      return ENOBUFS;
    default:
      return EINVAL;
    }

    if (!blocking(flags)) {
      return EAGAIN;
    }
    if (auto waited = wait(kSignalWritable | kSignalPeerClosed | kShutWrite, started,
                           sendTimeout.load(std::memory_order_relaxed))) {
      return waited;
    }
    if (shut(kShutWrite)) {
      return EPIPE;
    }
  }
}

int LocalSocket::send(const msghdr &message, int flags, ssize_t *sent) {
  *sent = 0;
  if (flags & MSG_OOB) {
    return EOPNOTSUPP;
  }

  // A connected socket's address is its peer's; naming another is refused as Linux refuses it.
  // Sending a datagram to a name is not supported.
  if (message.msg_name && message.msg_namelen) {
    return connected() ? EISCONN : EOPNOTSUPP;
  }
  if (!connected()) {
    return listening() ? EINVAL : ENOTCONN;
  }
  if (writeShut_.load(std::memory_order_acquire)) {
    return EPIPE;
  }

  auto total = vectorTotal(message);
  if (total < 0) {
    return EINVAL;
  }

  std::vector<PassedDescriptor> passed;
  if (auto error = collect(message, passed)) {
    return error;
  }

  return (type_ == SOCK_STREAM)
             ? sendStream(message, flags, static_cast<size_t>(total), passed, sent)
             : sendRecord(message, flags, static_cast<size_t>(total), passed, sent);
}

// Bytes in messages of up to the kernel's limit, each taken from one iovec where it holds enough
// and gathered from several where it does not. Descriptors go in a message of their own with the
// first byte, which is what they arrive with: a reader takes them with that byte, as Linux attaches
// them to the first byte of the write.
int LocalSocket::sendStream(const msghdr &message, int flags, size_t total,
                            std::vector<PassedDescriptor> &passed, ssize_t *sent) {
  // Descriptors need a byte to travel with, so with none they are dropped, as on Linux.
  if (!total) {
    return 0;
  }

  auto started = now();
  size_t done = 0;
  std::vector<uint8_t> staging;

  if (!passed.empty()) {
    Handle handles[kMaxHandles];
    auto count = frame(passed, 1, staging, handles);
    copyVectors<false>(message, 0, staging.data() + staging.size() - 1, 1);
    if (auto error = write(staging.data(), staging.size(), handles, count, flags, started)) {
      return error;
    }
    ::desktop::files::sent(passed);
    done = 1;
  }

  while (done < total) {
    auto chunk = std::min(total - done, kMaxMessage);
    auto run = runAt(message, done, chunk);
    const void *bytes = run.iov_base;
    if (run.iov_len < chunk) {
      staging.resize(chunk);
      copyVectors<false>(message, done, staging.data(), chunk);
      bytes = staging.data();
    }

    if (auto error = write(bytes, chunk, nullptr, 0, flags, started)) {
      if (done && ((error == EAGAIN) || (error == EPIPE))) {
        break;
      }
      return error;
    }
    done += chunk;
  }

  *sent = static_cast<ssize_t>(done);
  return 0;
}

// One message per record, which must fit in one.
int LocalSocket::sendRecord(const msghdr &message, int flags, size_t total,
                            std::vector<PassedDescriptor> &passed, ssize_t *sent) {
  auto front = passed.empty() ? 0 : sizeof(PassedHeader) + passed.size() * sizeof(PassedRecord);
  if (total > kMaxMessage - front) {
    return EMSGSIZE;
  }

  Handle handles[kMaxHandles];
  size_t count = 0;
  std::vector<uint8_t> staging;
  const void *bytes = nullptr;
  if (!passed.empty()) {
    count = frame(passed, total, staging, handles);
    copyVectors<false>(message, 0, staging.data() + front, total);
    bytes = staging.data();
  } else if (auto run = runAt(message, 0, total); run.iov_len == total) {
    bytes = run.iov_base;
  } else {
    staging.resize(total);
    copyVectors<false>(message, 0, staging.data(), total);
    bytes = staging.data();
  }

  if (auto error = write(bytes, front + total, handles, count, flags, now())) {
    return error;
  }
  ::desktop::files::sent(passed);
  *sent = static_cast<ssize_t>(total);
  return 0;
}

int LocalSocket::receive(msghdr &message, int flags, ssize_t *received) {
  *received = 0;
  message.msg_flags = 0;
  if (flags & MSG_OOB) {
    return EOPNOTSUPP;
  }
  if (!connected()) {
    return listening() ? EINVAL : ENOTCONN;
  }
  if (vectorTotal(message) < 0) {
    return EINVAL;
  }

  // The peer's name, which for every connected socket is fixed: unnamed, or the path connected to.
  if (message.msg_name) {
    socklen_t length = 0;
    (void)name(true, static_cast<sockaddr *>(message.msg_name), message.msg_namelen, &length);
    message.msg_namelen = length;
  }

  // What the control buffer has room for, read once descriptors arrive; until then it reports none.
  auto control = message.msg_controllen;
  message.msg_controllen = 0;
  return (type_ == SOCK_STREAM) ? receiveStream(message, flags, control, received)
                                : receiveRecord(message, flags, control, received);
}

ssize_t LocalSocket::takePassed(msghdr &message, socklen_t control, size_t skip, size_t room,
                                bool peek, size_t size, size_t handles, bool &truncated) {
  std::vector<uint8_t> bytes(size);
  HandleInfo infos[kMaxHandles];
  ChannelReceiveArguments arguments{};
  arguments.bytes = bytes.data();
  arguments.size = bytes.size();
  arguments.handles = infos;
  arguments.handleCount = peek ? 0 : std::min(handles, kMaxHandles);
  arguments.mode = peek ? ChannelReadMode::kPeek : ChannelReadMode::kWhole;

  auto error = base::channelReceive(channel().handle(), &arguments);
  if (error != SystemCallError::kSuccess) {
    // Another reader took it first, which leaves this one to look again.
    return -1;
  }
  bytes.resize(arguments.size);

  std::vector<PassedDescriptor> passed;
  size_t front = 0;
  if (!unframe(bytes, infos, arguments.handleCount, passed, front) && !peek) {
    message.msg_flags |= MSG_CTRUNC;
  }

  auto payload = (front <= bytes.size()) ? bytes.size() - front : 0;
  auto copied = std::min(payload, room);
  truncated = copied < payload;
  copyVectors<true>(message, skip, bytes.data() + front, copied);

  if (!peek) {
    deliver(message, control, passed);
  }
  return static_cast<ssize_t>(copied);
}

int LocalSocket::receiveStream(msghdr &message, int flags, socklen_t control, ssize_t *received) {
  auto total = static_cast<size_t>(vectorTotal(message));
  auto peek = (flags & MSG_PEEK) != 0;
  auto all = (flags & MSG_WAITALL) && !peek;
  auto started = now();
  auto connection = channel();

  std::unique_lock held(receiveLock_);
  size_t done = 0;
  while (done < total) {
    auto run = runAt(message, done, total - done);

    ChannelReceiveArguments arguments{};
    arguments.bytes = run.iov_base;
    arguments.size = run.iov_len;
    arguments.mode = peek ? ChannelReadMode::kPeek : ChannelReadMode::kPartial;
    auto error = base::channelReceive(connection.handle(), &arguments);

    // A peek copies a message carrying descriptors as readily as any other, so it is asked about
    // first, with no room, and copied from its front below.
    if ((error == SystemCallError::kSuccess) && peek && arguments.messageHandles) {
      error = SystemCallError::kBufferTooSmall;
    }

    if (error == SystemCallError::kSuccess) {
      // A mark: the peer shut down writing. The end of the stream, which stays for every read.
      if (!arguments.messageSize) {
        break;
      }
      done += arguments.size;
      if (peek) {
        break;
      }
      continue;
    }

    if (error == SystemCallError::kBufferTooSmall) {
      // Descriptors arrive with the first byte read after them, so a read that already has bytes
      // stops before them.
      if (done) {
        break;
      }

      bool truncated = false;
      auto taken = takePassed(message, control, done, total - done, peek, arguments.messageSize,
                              arguments.messageHandles, truncated);
      if (taken < 0) {
        continue;
      }
      done += static_cast<size_t>(taken);
      if (peek) {
        break;
      }
      continue;
    }

    if (error == SystemCallError::kPeerClosed) {
      break;
    }
    if (error != SystemCallError::kNotReady) {
      return EIO;
    }

    if ((done && !all) || shut(kShutRead)) {
      break;
    }
    if (!blocking(flags)) {
      if (done) {
        break;
      }
      return EAGAIN;
    }

    held.unlock();
    auto waited = wait(kSignalReady | kSignalPeerClosed | kShutRead, started,
                       receiveTimeout.load(std::memory_order_relaxed));
    held.lock();
    if (waited) {
      if (done) {
        break;
      }
      return waited;
    }
  }

  *received = static_cast<ssize_t>(done);
  return 0;
}

int LocalSocket::receiveRecord(msghdr &message, int flags, socklen_t control, ssize_t *received) {
  auto total = static_cast<size_t>(vectorTotal(message));
  auto peek = (flags & MSG_PEEK) != 0;
  auto started = now();
  auto connection = channel();

  std::unique_lock held(receiveLock_);
  for (;;) {
    // Straight into the caller's buffer when it is one run; otherwise through a buffer of the
    // largest message's size and scattered.
    auto run = runAt(message, 0, total);
    std::vector<uint8_t> staging;
    void *into = run.iov_base;
    auto room = total;
    if (run.iov_len < total) {
      staging.resize(std::min(total, kMaxMessage));
      into = staging.data();
      room = staging.size();
    }

    ChannelReceiveArguments arguments{};
    arguments.bytes = into;
    arguments.size = room;
    arguments.mode = peek ? ChannelReadMode::kPeek : ChannelReadMode::kTruncate;
    auto error = base::channelReceive(connection.handle(), &arguments);
    if ((error == SystemCallError::kSuccess) && peek && arguments.messageHandles) {
      error = SystemCallError::kBufferTooSmall;
    }

    if (error == SystemCallError::kSuccess) {
      if (!staging.empty()) {
        copyVectors<true>(message, 0, staging.data(), arguments.size);
      }
      if (arguments.size < arguments.messageSize) {
        message.msg_flags |= MSG_TRUNC;
      }
      *received =
          static_cast<ssize_t>((flags & MSG_TRUNC) ? arguments.messageSize : arguments.size);
      return 0;
    }

    if (error == SystemCallError::kBufferTooSmall) {
      bool truncated = false;
      auto taken = takePassed(message, control, 0, total, peek, arguments.messageSize,
                              arguments.messageHandles, truncated);
      if (taken < 0) {
        continue;
      }
      if (truncated) {
        message.msg_flags |= MSG_TRUNC;
      }
      *received = taken;
      return 0;
    }

    if (error == SystemCallError::kPeerClosed) {
      return 0;
    }
    if (error != SystemCallError::kNotReady) {
      return EIO;
    }
    if (shut(kShutRead)) {
      return 0;
    }
    if (!blocking(flags)) {
      return EAGAIN;
    }

    held.unlock();
    auto waited = wait(kSignalReady | kSignalPeerClosed | kShutRead, started,
                       receiveTimeout.load(std::memory_order_relaxed));
    held.lock();
    if (waited) {
      return waited;
    }
  }
}

int LocalSocket::shutdown(int how) {
  if ((how != SHUT_RD) && (how != SHUT_WR) && (how != SHUT_RDWR)) {
    return EINVAL;
  }
  if (!connected()) {
    return ENOTCONN;
  }

  if (how != SHUT_WR) {
    readShut_.store(true, std::memory_order_release);
  }

  // A stream tells its peer with a mark, which reads as the end of the stream once the bytes before
  // it are read. A record socket has no way to say it apart from an empty record, so its peer is
  // not told. The mark goes before the bit is set, since a write waits no longer once it is.
  if ((how != SHUT_RD) && !writeShut_.exchange(true, std::memory_order_acq_rel) &&
      (type_ == SOCK_STREAM)) {
    auto error = write(nullptr, 0, nullptr, 0, 0, now());
    if (error && (error != EPIPE)) {
      return error;
    }
  }

  // Recorded on the channel end too, where every holder of the socket sees it: a thread of any
  // process waiting to receive or send on it wakes, and poll() and epoll find it ready. Without the
  // right to (a handle passed with fewer rights), only this process knows.
  uint32_t bits = 0;
  if (readShut_.load(std::memory_order_acquire)) {
    bits |= kShutRead;
  }
  if (writeShut_.load(std::memory_order_acquire)) {
    bits |= kShutWrite;
  }
  if (bits == (kShutRead | kShutWrite)) {
    bits |= base::kReadinessHangup;
  }
  (void)base::channelSignal(channel().handle(), 0, bits);
  return 0;
}

int LocalSocket::name(bool peer, sockaddr *address, socklen_t capacity, socklen_t *length) {
  std::string path;
  {
    std::lock_guard held(lock_);
    if (peer && (state_.load(std::memory_order_relaxed) != State::kConnected)) {
      return ENOTCONN;
    }
    path = peer ? peer_ : name_;
  }

  sockaddr_un named{};
  named.sun_family = AF_UNIX;
  auto copied = std::min(path.size(), sizeof(named.sun_path) - 1);
  memcpy(named.sun_path, path.data(), copied);

  // An unnamed socket's address is only its family, as on Linux; a named one's runs to the
  // terminator.
  auto full =
      static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + (path.empty() ? 0 : copied + 1));
  if (address && capacity) {
    memcpy(address, &named, std::min<size_t>(capacity, full));
  }
  *length = full;
  return 0;
}

int LocalSocket::getOption(int level, int name, void *value, socklen_t *length) {
  if (level != SOL_SOCKET) {
    return ENOPROTOOPT;
  }

  auto answer = [&](const void *from, size_t size) {
    if (!value || !length) {
      return EFAULT;
    }
    memcpy(value, from, std::min<size_t>(*length, size));
    *length = static_cast<socklen_t>(std::min<size_t>(*length, size));
    return 0;
  };
  auto integer = [&](int number) { return answer(&number, sizeof(number)); };
  auto duration = [&](int64_t microseconds) {
    timeval time{static_cast<time_t>(microseconds / 1'000'000),
                 static_cast<suseconds_t>(microseconds % 1'000'000)};
    return answer(&time, sizeof(time));
  };

  switch (name) {
  case SO_TYPE:
    return integer(type_);
  case SO_DOMAIN:
    return integer(AF_UNIX);
  case SO_PROTOCOL:
  case SO_ERROR:
  case SO_PASSCRED:
    return integer(0);
  case SO_ACCEPTCONN:
    return integer(listening() ? 1 : 0);
  case SO_RCVBUF:
  case SO_SNDBUF:
    return integer(kQueueBytes);
  case SO_RCVTIMEO:
    return duration(receiveTimeout.load(std::memory_order_relaxed));
  case SO_SNDTIMEO:
    return duration(sendTimeout.load(std::memory_order_relaxed));

  // There is one user, so a peer's user and group are this process's. Its process is known only for
  // a socketpair(), whose peer is this process; zero otherwise, as Linux reports for a peer it
  // cannot name.
  case SO_PEERCRED: {
    if (!connected()) {
      return ENOTCONN;
    }
    struct {
      pid_t pid;
      uid_t uid;
      gid_t gid;
    } credentials{paired_ ? getpid() : 0, getuid(), getgid()};
    return answer(&credentials, sizeof(credentials));
  }

  // The program that connected, as the Loader names it, with its terminator, as Linux gives a
  // security label. Only a socket accepted from a name in /dev has one
  // (services/local-sockets.md#application-sockets).
  case SO_PEERSEC: {
    std::string program;
    {
      std::lock_guard held(lock_);
      program = program_;
    }
    if (program.empty()) {
      return ENOPROTOOPT;
    }
    if (!value || !length) {
      return EFAULT;
    }
    auto size = static_cast<socklen_t>(program.size() + 1);
    auto fits = *length >= size;
    *length = size;
    if (!fits) {
      return ERANGE;
    }
    memcpy(value, program.c_str(), size);
    return 0;
  }
  default:
    return ENOPROTOOPT;
  }
}

int LocalSocket::setOption(int level, int name, const void *value, socklen_t length) {
  if (level != SOL_SOCKET) {
    return ENOPROTOOPT;
  }

  auto duration = [&](std::atomic<int64_t> &into) {
    timeval time{};
    if (!value || (length < static_cast<socklen_t>(sizeof(time)))) {
      return EINVAL;
    }
    memcpy(&time, value, sizeof(time));
    if ((time.tv_sec < 0) || (time.tv_usec < 0) || (time.tv_usec >= 1'000'000)) {
      return EDOM;
    }
    into.store(int64_t{time.tv_sec} * 1'000'000 + time.tv_usec, std::memory_order_relaxed);
    return 0;
  };

  switch (name) {
  case SO_RCVTIMEO:
    return duration(receiveTimeout);
  case SO_SNDTIMEO:
    return duration(sendTimeout);

  // Accepted and changing nothing: the queue's size is the kernel's, credentials are not passed,
  // and a name is never left behind to reuse.
  case SO_RCVBUF:
  case SO_SNDBUF:
  case SO_PASSCRED:
  case SO_REUSEADDR:
    return 0;
  default:
    return ENOPROTOOPT;
  }
}

int LocalSocket::pending(int *bytes) {
  *bytes = 0;
  auto connection = channel();
  if (!connected() || !connection.valid()) {
    return 0;
  }

  if (type_ == SOCK_STREAM) {
    ObjectInfo info{};
    if (base::objectInfo(connection.handle(), &info) == SystemCallError::kSuccess) {
      *bytes = static_cast<int>(std::min<uint64_t>(info.channel.queuedBytes, INT_MAX));
    }
    return 0;
  }

  ChannelReceiveArguments arguments{};
  arguments.mode = ChannelReadMode::kPeek;
  if (base::channelReceive(connection.handle(), &arguments) == SystemCallError::kSuccess) {
    *bytes = static_cast<int>(arguments.messageSize);
  }
  return 0;
}

int LocalSocket::readinessSource(Handle *source) {
  *source = Handle();
  auto connection = channel();
  if (!connection.valid()) {
    return 0;
  }

  auto rights =
      HandleRights(ChannelRights::kDuplicate | ChannelRights::kTransfer | ChannelRights::kObserve);
  if (auto error = base::handleDuplicate(connection.handle(), rights, source);
      error != SystemCallError::kSuccess) {
    return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
  }
  return 0;
}

int LocalSocket::pass(PassedDescriptor &into) {
  into.type = static_cast<uint8_t>(type_);
  auto state = state_.load(std::memory_order_acquire);
  if (state == State::kBound) {
    // Its name is held through a directory this process keeps until listen(), which cannot travel.
    return EOPNOTSUPP;
  }

  into.kind = (state == State::kListening) ? PassedDescriptor::Kind::kListener
                                           : PassedDescriptor::Kind::kSocket;
  auto connection = channel();
  if (!connection.valid()) {
    return 0;
  }

  Handle duplicate;
  if (auto error = base::handleDuplicate(connection.handle(), HandleRights(rights_), &duplicate);
      error != SystemCallError::kSuccess) {
    return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
  }
  into.handle = duplicate;
  into.rights = HandleRights(rights_);
  return 0;
}
} // namespace desktop::files
