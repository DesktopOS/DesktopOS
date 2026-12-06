/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Local sockets
 *   Desktop Test Suite
 **********************************************************/
#include "children.h"

#include <algorithm>
#include <atomic>
#include <base/files.h>
#include <base/log.h>
#include <base/system/event.h>
#include <base/system/pageset.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <stdint.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

// AF_UNIX sockets through the C library: socketpair() of each type, streams read in pieces of any
// size, records kept whole and truncated, the end of a stream, readiness through poll() and epoll,
// descriptors passed with SCM_RIGHTS, and named sockets in /tmp, including one a child process
// connects to. See services/local-sockets.md.
namespace desktop {
int testLocalSockets();
int localSocketChild();
int socketStreamsChild();

namespace {
// Where the named tests listen, and where the child connects.
constexpr const char *kNamed = "/tmp/localsockets-test";
constexpr const char *kForChild = "/tmp/localsockets-child";
} // namespace

namespace {

int failed(const char *what) {
  base::logError("Local sockets: %s (errno %d).", what, errno);
  return 1;
}

struct Pair {
  int ends[2] = {-1, -1};

  explicit Pair(int type) {
    if (socketpair(AF_UNIX, type, 0, ends)) {
      ends[0] = ends[1] = -1;
    }
  }
  ~Pair() {
    for (auto end : ends) {
      if (end >= 0) {
        ::close(end);
      }
    }
  }

  bool valid() const { return ends[0] >= 0; }
  int operator[](int index) const { return ends[index]; }

  void close(int index) {
    ::close(ends[index]);
    ends[index] = -1;
  }
};

short polled(int descriptor, short events) {
  pollfd entry{descriptor, events, 0};
  return (poll(&entry, 1, 0) == 1) ? entry.revents : 0;
}

// Sends `descriptors` with one byte, or `bytes` when given.
ssize_t sendDescriptors(int socket, const int *descriptors, size_t count, const char *bytes = "x",
                        size_t length = 1) {
  iovec vector{const_cast<char *>(bytes), length};
  alignas(cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))] = {};
  msghdr message{};
  message.msg_iov = &vector;
  message.msg_iovlen = 1;
  message.msg_control = control;
  message.msg_controllen = CMSG_SPACE(count * sizeof(int));
  auto *header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(count * sizeof(int));
  memcpy(CMSG_DATA(header), descriptors, count * sizeof(int));
  return sendmsg(socket, &message, 0);
}

// Receives into `bytes` and up to four descriptors, which `count` reports. `room` limits the
// control buffer, in descriptors.
ssize_t receiveDescriptors(int socket, char *bytes, size_t length, int *descriptors, size_t &count,
                           int &flags, size_t room = 4) {
  iovec vector{bytes, length};
  alignas(cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))] = {};
  msghdr message{};
  message.msg_iov = &vector;
  message.msg_iovlen = 1;
  message.msg_control = room ? control : nullptr;
  message.msg_controllen = room ? CMSG_SPACE(room * sizeof(int)) : 0;
  auto received = recvmsg(socket, &message, 0);
  flags = message.msg_flags;
  count = 0;
  for (auto *header = CMSG_FIRSTHDR(&message); header; header = CMSG_NXTHDR(&message, header)) {
    if ((header->cmsg_level == SOL_SOCKET) && (header->cmsg_type == SCM_RIGHTS)) {
      auto found = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      memcpy(descriptors + count, CMSG_DATA(header), found * sizeof(int));
      count += found;
    }
  }
  return received;
}

// Both directions, reads smaller and larger than the writes, vectors on both sides, peeking,
// MSG_WAITALL across writes, FIONREAD and what the socket says about itself.
int checkStream() {
  int failures = 0;
  Pair pair(SOCK_STREAM);
  if (!pair.valid()) {
    return failed("socketpair(SOCK_STREAM) failed");
  }

  if ((write(pair[0], "hello", 5) != 5) || (write(pair[1], "back", 4) != 4)) {
    return failed("a stream write failed");
  }
  char bytes[64] = {};
  if ((read(pair[1], bytes, sizeof(bytes)) != 5) || memcmp(bytes, "hello", 5) ||
      (read(pair[0], bytes, sizeof(bytes)) != 4) || memcmp(bytes, "back", 4)) {
    failures += failed("a stream did not carry a write each way");
  }

  // One write read in pieces, and two writes read as one.
  (void)write(pair[0], "abcdefgh", 8);
  (void)write(pair[0], "ij", 2);
  int queued = 0;
  if (ioctl(pair[1], FIONREAD, &queued) || (queued != 10)) {
    failures += failed("FIONREAD did not count ten bytes");
  }
  if ((recv(pair[1], bytes, 3, MSG_PEEK) != 3) || memcmp(bytes, "abc", 3)) {
    failures += failed("a peek did not see the front");
  }
  if ((read(pair[1], bytes, 3) != 3) || memcmp(bytes, "abc", 3)) {
    failures += failed("a short read did not take the front");
  }
  if ((recv(pair[1], bytes, 7, MSG_WAITALL) != 7) || memcmp(bytes, "defghij", 7)) {
    failures += failed("a read did not continue across writes");
  }

  // Gathered and scattered.
  char first[] = "one ";
  char second[] = "two";
  iovec out[] = {{first, 4}, {second, 3}};
  char left[3] = {};
  char right[8] = {};
  iovec in[] = {{left, 3}, {right, 8}};
  if ((writev(pair[0], out, 2) != 7) || (readv(pair[1], in, 2) != 7) || memcmp(left, "one", 3) ||
      memcmp(right, " two", 4)) {
    failures += failed("vectors were not gathered and scattered");
  }

  int type = 0;
  int domain = 0;
  socklen_t length = sizeof(type);
  socklen_t domainLength = sizeof(domain);
  struct stat status{};
  sockaddr_un name{};
  socklen_t nameLength = sizeof(name);
  if (getsockopt(pair[0], SOL_SOCKET, SO_TYPE, &type, &length) || (type != SOCK_STREAM) ||
      getsockopt(pair[0], SOL_SOCKET, SO_DOMAIN, &domain, &domainLength) || (domain != AF_UNIX) ||
      fstat(pair[0], &status) || !S_ISSOCK(status.st_mode) ||
      getpeername(pair[0], reinterpret_cast<sockaddr *>(&name), &nameLength) ||
      (name.sun_family != AF_UNIX) || (nameLength != sizeof(sa_family_t))) {
    failures += failed("a stream socket did not describe itself");
  }
  if (lseek(pair[0], 0, SEEK_SET) != -1) {
    failures += failed("a socket could be seeked");
  }

  int network[2];
  if ((socketpair(AF_INET, SOCK_STREAM, 0, network) != -1) || (errno != EOPNOTSUPP)) {
    failures += failed("socketpair(AF_INET) was not refused");
  }
  return failures;
}

// A megabyte one way while the reader takes it in odd-sized pieces: the writer fills the queue and
// waits for room, and every byte arrives once, in order.
int checkTransfer() {
  Pair pair(SOCK_STREAM);
  if (!pair.valid()) {
    return failed("socketpair for a transfer failed");
  }

  constexpr size_t kTotal = 1024 * 1024;
  std::thread writer([&] {
    std::vector<uint8_t> chunk(48 * 1024);
    size_t sent = 0;
    while (sent < kTotal) {
      auto count = std::min(chunk.size(), kTotal - sent);
      for (size_t index = 0; index < count; ++index) {
        chunk[index] = static_cast<uint8_t>((sent + index) * 7);
      }
      auto moved = write(pair[0], chunk.data(), count);
      if (moved <= 0) {
        break;
      }
      sent += static_cast<size_t>(moved);
    }
  });

  int failures = 0;
  std::vector<uint8_t> into(5000);
  size_t received = 0;
  while (received < kTotal) {
    auto moved = read(pair[1], into.data(), into.size());
    if (moved <= 0) {
      failures += failed("a transfer ended early");
      break;
    }
    for (ssize_t index = 0; index < moved; ++index) {
      if (into[static_cast<size_t>(index)] !=
          static_cast<uint8_t>((received + static_cast<size_t>(index)) * 7)) {
        failures += failed("a transfer delivered a wrong byte");
        received = kTotal;
        break;
      }
    }
    received += static_cast<size_t>(moved);
  }
  writer.join();
  return failures;
}

// Nonblocking reads and writes, readiness through poll() and epoll, shutting down writing, and the
// end when the peer closes.
int checkReadiness() {
  int failures = 0;
  Pair pair(SOCK_STREAM | SOCK_NONBLOCK);
  if (!pair.valid()) {
    return failed("a nonblocking socketpair failed");
  }

  char bytes[16];
  if ((read(pair[1], bytes, sizeof(bytes)) != -1) || (errno != EAGAIN)) {
    failures += failed("an empty nonblocking socket did not refuse a read");
  }
  if (polled(pair[1], POLLIN | POLLOUT) != POLLOUT) {
    failures += failed("an empty socket was not only writable");
  }

  int set = epoll_create1(0);
  epoll_event interest{};
  interest.events = EPOLLIN | EPOLLET;
  interest.data.u64 = 5;
  if ((set < 0) || epoll_ctl(set, EPOLL_CTL_ADD, pair[1], &interest)) {
    failures += failed("a socket could not be watched");
  }
  epoll_event ready[2]{};
  if (epoll_wait(set, ready, 2, 0) != 0) {
    failures += failed("an empty socket was reported");
  }
  (void)write(pair[0], "ab", 2);
  if ((epoll_wait(set, ready, 2, 1000) != 1) || (ready[0].data.u64 != 5) ||
      !(ready[0].events & EPOLLIN)) {
    failures += failed("a written socket was not reported");
  }
  if (polled(pair[1], POLLIN) != POLLIN) {
    failures += failed("a written socket was not readable");
  }
  (void)read(pair[1], bytes, sizeof(bytes));
  close(set);

  // Fill the queue: a nonblocking write takes what fits and is then refused, and the writer is no
  // longer writable.
  std::vector<uint8_t> chunk(64 * 1024);
  size_t filled = 0;
  for (int tries = 0; tries < 64; ++tries) {
    auto moved = write(pair[0], chunk.data(), chunk.size());
    if (moved < 0) {
      break;
    }
    filled += static_cast<size_t>(moved);
  }
  if ((errno != EAGAIN) || !filled || (polled(pair[0], POLLOUT) & POLLOUT)) {
    failures += failed("a full socket did not refuse a nonblocking write");
  }
  while (read(pair[1], chunk.data(), chunk.size()) > 0) {
  }
  if (!(polled(pair[0], POLLOUT) & POLLOUT)) {
    failures += failed("a drained socket was not writable again");
  }

  // Shutting down writing ends the peer's stream after what was sent, and the end stays.
  (void)write(pair[0], "end", 3);
  if (shutdown(pair[0], SHUT_WR) || (write(pair[0], "x", 1) != -1) || (errno != EPIPE)) {
    failures += failed("a socket shut down for writing still wrote");
  }
  if ((read(pair[1], bytes, sizeof(bytes)) != 3) || (read(pair[1], bytes, sizeof(bytes)) != 0) ||
      (read(pair[1], bytes, sizeof(bytes)) != 0) || !(polled(pair[1], POLLIN) & POLLIN)) {
    failures += failed("a shut down stream did not end and stay ended");
  }
  if ((write(pair[1], "still", 5) != 5) || (read(pair[0], bytes, sizeof(bytes)) != 5)) {
    failures += failed("the other direction stopped with the shut down one");
  }

  // Closing ends it for good: the peer reads the end, is hung up, and cannot write.
  pair.close(0);
  if ((read(pair[1], bytes, sizeof(bytes)) != 0) || !(polled(pair[1], POLLIN) & POLLHUP) ||
      (write(pair[1], "x", 1) != -1) || (errno != EPIPE)) {
    failures += failed("a closed peer did not end the stream");
  }
  return failures;
}

// Whether `done` is set within five seconds.
bool settles(const std::atomic<bool> &done) {
  for (int tries = 0; (tries < 500) && !done.load(); ++tries) {
    timespec pause{0, 10 * 1000 * 1000};
    nanosleep(&pause, nullptr);
  }
  return done.load();
}

// Shutting a socket down wakes what already waits on it on another thread: a receive returns the
// end of the stream, and poll() reports it readable, then hung up once both directions are shut.
// A waiter shutdown did not wake is let go by a byte from the peer, so a failure does not hang.
int checkShutdownWakes() {
  int failures = 0;
  Pair pair(SOCK_STREAM);
  if (!pair.valid()) {
    return failed("socketpair(SOCK_STREAM) failed");
  }

  std::atomic<bool> received{false};
  ssize_t got = -2;
  std::thread receiver([&] {
    char byte;
    got = recv(pair[0], &byte, 1, 0);
    received = true;
  });
  std::atomic<bool> polledDone{false};
  short events = 0;
  std::thread poller([&] {
    pollfd entry{pair[0], POLLIN, 0};
    if (poll(&entry, 1, -1) == 1) {
      events = entry.revents;
    }
    polledDone = true;
  });

  // Give both time to wait; a shutdown that comes first must leave them as ready.
  timespec pause{0, 50 * 1000 * 1000};
  nanosleep(&pause, nullptr);
  if (shutdown(pair[0], SHUT_RD)) {
    failures += failed("shutdown(SHUT_RD) failed");
  }
  if (!settles(received) || (got != 0)) {
    failures += failed("shutting down reading did not end a waiting receive");
  }
  if (!settles(polledDone) || !(events & POLLIN)) {
    failures += failed("shutting down reading did not wake a waiting poll()");
  }
  if (!received || !polledDone) {
    (void)write(pair[1], "xx", 2);
  }
  receiver.join();
  poller.join();

  char bytes[8];
  if ((recv(pair[0], bytes, sizeof(bytes), MSG_DONTWAIT) != 0) ||
      (polled(pair[0], POLLIN | POLLOUT) & POLLHUP)) {
    failures += failed("a socket shut down for reading was not at its end, or was hung up");
  }
  if (shutdown(pair[0], SHUT_WR) || !(polled(pair[0], POLLIN) & POLLHUP) ||
      !(polled(pair[0], POLLOUT) & POLLOUT)) {
    failures += failed("a socket shut down both ways was not hung up and writable");
  }
  return failures;
}

// A regular file passed over a socket: the receiver's descriptor shares the sender's position,
// reaches the same bytes as the sender's, keeps O_APPEND, and is no more writable than the sender's
// was. A device arrives as a device.
int checkPassingFiles() {
  constexpr const char *kPath = "/tmp/localsockets-file";
  int failures = 0;
  Pair pair(SOCK_STREAM);
  int file = open(kPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
  int appending = open(kPath, O_WRONLY | O_APPEND);
  int reading = open(kPath, O_RDONLY);
  if (!pair.valid() || (file < 0) || (appending < 0) || (reading < 0) ||
      (write(file, "0123456789", 10) != 10) || (lseek(file, 4, SEEK_SET) != 4)) {
    failures += failed("a file to pass could not be made");
  }

  int sending[] = {file, appending, reading};
  char byte = 0;
  int received[4] = {-1, -1, -1, -1};
  size_t count = 0;
  int flags = 0;
  if (!failures &&
      ((sendDescriptors(pair[0], sending, 3) != 1) ||
       (receiveDescriptors(pair[1], &byte, 1, received, count, flags) != 1) || (count != 3))) {
    failures += failed("files were not passed");
  }

  if (count == 3) {
    char bytes[8] = {};
    struct stat sent{};
    struct stat arrived{};
    if ((lseek(received[0], 0, SEEK_CUR) != 4) || (read(received[0], bytes, 3) != 3) ||
        memcmp(bytes, "456", 3) || (lseek(file, 0, SEEK_CUR) != 7) ||
        (lseek(file, 1, SEEK_SET) != 1) || (lseek(received[0], 0, SEEK_CUR) != 1)) {
      failures += failed("a passed file did not share the sender's position");
    }
    if ((pwrite(received[0], "ab", 2, 10) != 2) || (pread(file, bytes, 2, 10) != 2) ||
        memcmp(bytes, "ab", 2) || fstat(file, &sent) || fstat(received[0], &arrived) ||
        (sent.st_ino != arrived.st_ino) || (sent.st_dev != arrived.st_dev) ||
        (arrived.st_size != 12)) {
      failures += failed("a passed file did not reach the sender's file");
    }
    if (!(fcntl(received[1], F_GETFL) & O_APPEND) || (write(received[1], "z", 1) != 1) ||
        (pread(file, bytes, 1, 12) != 1) || (bytes[0] != 'z')) {
      failures += failed("a file passed for appending did not append");
    }
    if ((write(received[2], "x", 1) != -1) ||
        ((fcntl(received[2], F_GETFL) & O_ACCMODE) != O_RDONLY)) {
      failures += failed("a file passed for reading could be written");
    }
    for (size_t index = 0; index < count; ++index) {
      close(received[index]);
    }
  }

  int null = open("/dev/null", O_WRONLY);
  int device[] = {null};
  int arrived = -1;
  struct stat status{};
  if ((null < 0) || (sendDescriptors(pair[0], device, 1) != 1) ||
      (receiveDescriptors(pair[1], &byte, 1, &arrived, count, flags) != 1) || (count != 1) ||
      fstat(arrived, &status) || !S_ISCHR(status.st_mode) || (write(arrived, "x", 1) != 1)) {
    failures += failed("/dev/null was not passed as a device");
  }
  if (arrived >= 0) {
    close(arrived);
  }
  if (null >= 0) {
    close(null);
  }

  // A directory still cannot travel.
  int directory = open("/tmp", O_RDONLY | O_DIRECTORY);
  int refused[] = {directory};
  errno = 0;
  if ((directory < 0) || (sendDescriptors(pair[0], refused, 1) != -1) || (errno != EOPNOTSUPP)) {
    failures += failed("a directory was passed");
  }

  close(directory);
  close(file);
  close(appending);
  close(reading);
  (void)unlink(kPath);
  return failures;
}

// Records keep their boundaries; one larger than the buffer is truncated, and says so.
int checkRecords(int type, const char *name) {
  int failures = 0;
  Pair pair(type);
  if (!pair.valid()) {
    return failed(name);
  }

  (void)send(pair[0], "first", 5, 0);
  (void)send(pair[0], "second", 6, 0);
  (void)send(pair[0], "", 0, 0);
  char bytes[64] = {};
  int queued = 0;
  if (ioctl(pair[1], FIONREAD, &queued) || (queued != 5)) {
    failures += failed("FIONREAD did not report the next record");
  }
  if ((recv(pair[1], bytes, sizeof(bytes), 0) != 5) || memcmp(bytes, "first", 5) ||
      (recv(pair[1], bytes, sizeof(bytes), 0) != 6) || memcmp(bytes, "second", 6) ||
      (recv(pair[1], bytes, sizeof(bytes), MSG_DONTWAIT) != 0)) {
    failures += failed("records ran together");
  }

  (void)send(pair[0], "truncated", 9, 0);
  iovec vector{bytes, 4};
  msghdr message{};
  message.msg_iov = &vector;
  message.msg_iovlen = 1;
  if ((recvmsg(pair[1], &message, 0) != 4) || !(message.msg_flags & MSG_TRUNC) ||
      (recv(pair[1], bytes, sizeof(bytes), MSG_DONTWAIT) != -1)) {
    failures += failed("a long record was not truncated and dropped");
  }
  (void)send(pair[0], "truncated", 9, 0);
  if (recv(pair[1], bytes, 4, MSG_TRUNC) != 9) {
    failures += failed("MSG_TRUNC did not report a record's length");
  }

  std::vector<uint8_t> huge(70 * 1024);
  if ((send(pair[0], huge.data(), huge.size(), 0) != -1) || (errno != EMSGSIZE)) {
    failures += failed("a record larger than a message was not refused");
  }

  pair.close(0);
  if (recv(pair[1], bytes, sizeof(bytes), 0) != 0) {
    failures += failed("a closed peer did not end the records");
  }
  return failures;
}

// Descriptors passed with SCM_RIGHTS: a socket that works once it arrives, a handle descriptor, the
// bytes sent with them arriving with them, and a control buffer too small for them.
int checkPassing() {
  int failures = 0;
  Pair carrier(SOCK_STREAM);
  Pair passed(SOCK_STREAM);
  if (!carrier.valid() || !passed.valid()) {
    return failed("socketpairs for passing failed");
  }

  int sending[] = {passed[1]};
  if (sendDescriptors(carrier[0], sending, 1, "payload", 7) != 7) {
    return failed("a descriptor could not be sent");
  }
  // The sender's own descriptor is its own: closing it leaves the passed one working.
  passed.close(1);

  char bytes[16] = {};
  int received[4] = {-1, -1, -1, -1};
  size_t count = 0;
  int flags = 0;
  if ((receiveDescriptors(carrier[1], bytes, sizeof(bytes), received, count, flags) != 7) ||
      (count != 1) || memcmp(bytes, "payload", 7) || (flags & MSG_CTRUNC)) {
    failures += failed("a descriptor did not arrive with its bytes");
  }
  if (count == 1) {
    struct stat status{};
    if (fstat(received[0], &status) || !S_ISSOCK(status.st_mode) ||
        (write(passed[0], "over", 4) != 4) || (read(received[0], bytes, sizeof(bytes)) != 4) ||
        memcmp(bytes, "over", 4)) {
      failures += failed("a passed socket did not carry bytes");
    }
    close(received[0]);
  }

  // Descriptors arrive with the first byte after them, so a read already holding bytes stops before
  // them.
  int stream[] = {passed[0]};
  (void)write(carrier[0], "ab", 2);
  (void)sendDescriptors(carrier[0], stream, 1, "cd", 2);
  if ((receiveDescriptors(carrier[1], bytes, sizeof(bytes), received, count, flags) != 2) ||
      count || memcmp(bytes, "ab", 2)) {
    failures += failed("a read ran into a message carrying descriptors");
  }
  if ((receiveDescriptors(carrier[1], bytes, sizeof(bytes), received, count, flags, 0) != 2) ||
      count || !(flags & MSG_CTRUNC) || memcmp(bytes, "cd", 2)) {
    failures += failed("descriptors with no room for them were not reported dropped");
  }

  // A handle descriptor travels as its handle.
  const auto *files = base::fileOperations();
  EventHandle mine;
  EventHandle theirs;
  int wrapped = -1;
  if (files && files->wrapHandle && files->readHandle &&
      (base::eventCreate(&mine, &theirs) == SystemCallError::kSuccess) &&
      !files->wrapHandle(theirs, HandleRights(EventRights::kAll), &wrapped)) {
    int handles[] = {wrapped};
    (void)sendDescriptors(carrier[0], handles, 1);
    close(wrapped);
    if ((receiveDescriptors(carrier[1], bytes, sizeof(bytes), received, count, flags) != 1) ||
        (count != 1)) {
      failures += failed("a handle descriptor did not arrive");
    } else {
      Handle held;
      HandleRights rights;
      ObjectInfo info{};
      if (files->readHandle(received[0], &held, &rights) ||
          (base::objectInfo(held, &info) != SystemCallError::kSuccess) ||
          (info.type != ObjectType::kEvent)) {
        failures += failed("a passed handle descriptor did not hold the event");
      } else {
        (void)base::handleClose(held);
      }
      close(received[0]);
    }
    (void)base::handleClose(mine);
  }

  // A descriptor that cannot travel is refused, and nothing is sent.
  int pipeEnds[2];
  if (!pipe(pipeEnds)) {
    if ((sendDescriptors(carrier[0], pipeEnds, 1) != -1) || (errno != EOPNOTSUPP) ||
        (recv(carrier[1], bytes, sizeof(bytes), MSG_DONTWAIT) != -1)) {
      failures += failed("a pipe was not refused");
    }
    close(pipeEnds[0]);
    close(pipeEnds[1]);
  }

  // A record carries its descriptors in the same message.
  Pair records(SOCK_SEQPACKET);
  if (records.valid()) {
    int record[] = {passed[0]};
    (void)sendDescriptors(records[0], record, 1, "record", 6);
    if ((receiveDescriptors(records[1], bytes, sizeof(bytes), received, count, flags) != 6) ||
        (count != 1) || memcmp(bytes, "record", 6)) {
      failures += failed("a record did not carry its descriptor");
    }
    if (count) {
      close(received[0]);
    }
  }
  return failures;
}

// A pageset in a handle descriptor, passed, maps on the other side: the pages are shared, a
// read-only handle maps only for reading, and fstat reports the size. How shared memory travels
// as a descriptor (services/files.md#handle-descriptors).
int checkSharedPages() {
  int failures = 0;
  const auto *files = base::fileOperations();
  Pair carrier(SOCK_STREAM);
  PagesetHandle pages;
  if (!files || !files->wrapHandle || !carrier.valid() ||
      (base::pagesetCreate(2 * 4096, 0, &pages) != SystemCallError::kSuccess) ||
      (base::pagesetAlloc(pages, 0, 2 * 4096) != SystemCallError::kSuccess)) {
    return failed("a pageset to share could not be made");
  }
  Handle readable;
  auto readOnly = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead;
  if (base::handleDuplicate(pages, HandleRights(readOnly), &readable) !=
      SystemCallError::kSuccess) {
    (void)base::handleClose(pages);
    return failed("a read-only handle could not be made");
  }

  // What pagesetCreate gives a pageset that is not revocable: every right but kRevoke.
  auto created = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kObserve |
                 PagesetRights::kRead | PagesetRights::kWrite | PagesetRights::kExecute |
                 PagesetRights::kAlloc;
  int writable = -1;
  int reading = -1;
  if (files->wrapHandle(pages, HandleRights(created), &writable) ||
      files->wrapHandle(readable, HandleRights(readOnly), &reading)) {
    return failed("a pageset could not be wrapped");
  }

  struct stat status{};
  if (fstat(writable, &status) || (status.st_size != 2 * 4096)) {
    failures += failed("fstat did not report a pageset's size");
  }

  int sending[] = {writable, reading};
  char byte = 0;
  int received[4] = {-1, -1, -1, -1};
  size_t count = 0;
  int flags = 0;
  if ((sendDescriptors(carrier[0], sending, 2) != 1) ||
      (receiveDescriptors(carrier[1], &byte, 1, received, count, flags) != 1) || (count != 2)) {
    close(writable);
    close(reading);
    return failed("pageset descriptors did not arrive");
  }

  auto *mine =
      static_cast<char *>(mmap(nullptr, 2 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, writable, 0));
  auto *theirs = static_cast<char *>(
      mmap(nullptr, 2 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, received[0], 0));
  auto *viewed =
      static_cast<char *>(mmap(nullptr, 2 * 4096, PROT_READ, MAP_SHARED, received[1], 0));
  if ((mine == MAP_FAILED) || (theirs == MAP_FAILED) || (viewed == MAP_FAILED)) {
    failures += failed("a pageset descriptor did not map");
  } else {
    strcpy(mine + 4096, "shared");
    if (strcmp(theirs + 4096, "shared") || strcmp(viewed + 4096, "shared")) {
      failures += failed("a passed pageset did not share its pages");
    }
  }
  if (mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, received[1], 0) != MAP_FAILED) {
    failures += failed("a read-only pageset descriptor mapped for writing");
  }
  for (auto *mapping : {mine, theirs, viewed}) {
    if (mapping != MAP_FAILED) {
      munmap(mapping, 2 * 4096);
    }
  }
  for (auto descriptor : {writable, reading, received[0], received[1]}) {
    close(descriptor);
  }
  return failures;
}

sockaddr_un named(const char *path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  strncpy(address.sun_path, path, sizeof(address.sun_path) - 1);
  return address;
}

int bindTo(int socket, const char *path) {
  auto address = named(path);
  return bind(socket, reinterpret_cast<sockaddr *>(&address), sizeof(address));
}

int connectTo(int socket, const char *path) {
  auto address = named(path);
  return connect(socket, reinterpret_cast<sockaddr *>(&address), sizeof(address));
}

// A name in /tmp: bound, described by stat(), refused before listen() and to the wrong type, then
// connected to and accepted, both ways; and what removing the name leaves.
int checkNamed() {
  int failures = 0;
  (void)unlink(kNamed);

  int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  if ((listener < 0) || bindTo(listener, kNamed)) {
    return failed("a socket could not be bound in /tmp");
  }

  struct stat status{};
  if (stat(kNamed, &status) || !S_ISSOCK(status.st_mode)) {
    failures += failed("a bound name was not a socket to stat()");
  }
  if ((open(kNamed, O_RDONLY) != -1) || (errno != ENXIO)) {
    failures += failed("a socket's name was opened");
  }

  int second = socket(AF_UNIX, SOCK_STREAM, 0);
  if ((bindTo(second, kNamed) != -1) || (errno != EADDRINUSE)) {
    failures += failed("a name was bound twice");
  }
  if ((connectTo(second, kNamed) != -1) || (errno != ECONNREFUSED)) {
    failures += failed("a name nothing listens on was connected to");
  }

  if (listen(listener, 4)) {
    failures += failed("listen() failed");
  }
  int datagram = socket(AF_UNIX, SOCK_SEQPACKET, 0);
  if ((connectTo(datagram, kNamed) != -1) || (errno != EPROTOTYPE)) {
    failures += failed("a socket of another type connected");
  }
  close(datagram);

  // Nonblocking, nothing waits; a connection makes it readable.
  (void)fcntl(listener, F_SETFL, O_NONBLOCK);
  if ((accept(listener, nullptr, nullptr) != -1) || (errno != EAGAIN) ||
      (polled(listener, POLLIN) & POLLIN)) {
    failures += failed("a listener with nothing waiting did not refuse accept()");
  }

  if (connectTo(second, kNamed)) {
    failures += failed("connect() failed");
  }
  if (!(polled(listener, POLLIN) & POLLIN)) {
    failures += failed("a waiting connection did not make the listener readable");
  }

  sockaddr_un peer{};
  socklen_t peerLength = sizeof(peer);
  int accepted = accept4(listener, reinterpret_cast<sockaddr *>(&peer), &peerLength, 0);
  char bytes[32] = {};
  if ((accepted < 0) || (write(second, "to", 2) != 2) || (read(accepted, bytes, 32) != 2) ||
      (write(accepted, "from", 4) != 4) || (read(second, bytes, 32) != 4) ||
      memcmp(bytes, "from", 4)) {
    failures += failed("a connection did not carry bytes both ways");
  }

  sockaddr_un name{};
  socklen_t length = sizeof(name);
  if (getpeername(second, reinterpret_cast<sockaddr *>(&name), &length) ||
      strcmp(name.sun_path, kNamed)) {
    failures += failed("a connected socket did not name its peer");
  }
  length = sizeof(name);
  if (getsockname(listener, reinterpret_cast<sockaddr *>(&name), &length) ||
      strcmp(name.sun_path, kNamed)) {
    failures += failed("a listener did not report its name");
  }
  int accepting = 0;
  socklen_t acceptingLength = sizeof(accepting);
  if (getsockopt(listener, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &acceptingLength) || !accepting) {
    failures += failed("a listener did not say it was listening");
  }

  // Removing the name ends new connections but not the listener or what it accepted.
  if (unlink(kNamed)) {
    failures += failed("a socket's name could not be removed");
  }
  int late = socket(AF_UNIX, SOCK_STREAM, 0);
  if ((connectTo(late, kNamed) != -1) || (errno != ENOENT)) {
    failures += failed("a removed name was connected to");
  }
  if ((write(second, "on", 2) != 2) || (read(accepted, bytes, 32) != 2) ||
      (polled(listener, POLLIN) & (POLLIN | POLLHUP))) {
    failures += failed("removing the name disturbed the connection or the listener");
  }

  // A name that is not a socket refuses, and a datagram socket cannot be named.
  int file = open("/tmp/localsockets-file", O_CREAT | O_WRONLY | O_TRUNC, 0644);
  close(file);
  if ((connectTo(late, "/tmp/localsockets-file") != -1) || (errno != ECONNREFUSED)) {
    failures += failed("a file was connected to");
  }
  (void)unlink("/tmp/localsockets-file");
  int records = socket(AF_UNIX, SOCK_DGRAM, 0);
  if ((bindTo(records, kNamed) != -1) || (errno != EOPNOTSUPP)) {
    failures += failed("a datagram socket was bound");
  }

  for (auto descriptor : {listener, second, accepted, late, records}) {
    close(descriptor);
  }
  return failures;
}

// A child connects to a name this process listens on; this process sends it one end of a
// socketpair and reads what it writes through it.
int checkChild() {
  (void)unlink(kForChild);
  int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  Pair given(SOCK_STREAM);
  if ((listener < 0) || bindTo(listener, kForChild) || listen(listener, 1) || !given.valid()) {
    close(listener);
    return failed("a socket for the child could not listen");
  }

  int failures = runTestSuiteChild("--local-socket-child", 0, {}, [&](LaunchedChild &) {
    int connection = accept(listener, nullptr, nullptr);
    if (connection < 0) {
      return failed("the child's connection was not accepted");
    }

    int sending[] = {given[1]};
    int problems = 0;
    char bytes[16] = {};
    if ((sendDescriptors(connection, sending, 1) != 1) || (read(given[0], bytes, 16) != 5) ||
        memcmp(bytes, "child", 5)) {
      problems += failed("the child did not write through the socket passed to it");
    }
    close(connection);
    return problems;
  });

  close(listener);
  (void)unlink(kForChild);
  return failures;
}

// One end of a non-blocking socketpair as a child's standard input and output, which the child is
// given as a blocking socket of its own (library/base-cpp/spawn.cpp), as openrsync starts its
// server: toybox cat finds nothing at first, then echoes what is written, and ends when this end
// shuts down for writing.
int checkAsStreams() {
  Pair pair(SOCK_STREAM | SOCK_NONBLOCK);
  if (!pair.valid()) {
    return failed("a nonblocking socketpair for a child failed");
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pair[1], 0);
  posix_spawn_file_actions_adddup2(&actions, pair[1], 1);
  const char *cat[] = {"toybox", "cat", nullptr};
  char *environment[] = {nullptr};
  pid_t child = -1;
  auto error = posix_spawn(&child, "/Desktop/Tools/toybox", &actions, nullptr,
                           const_cast<char *const *>(cat), environment);
  posix_spawn_file_actions_destroy(&actions);
  if (error) {
    errno = error;
    return failed("toybox cat could not be started on a socket");
  }
  pair.close(1);

  // Long enough for the child's first read to reach the socket while it is empty.
  timespec pause{0, 200 * 1000 * 1000};
  nanosleep(&pause, nullptr);

  int failures = 0;
  char echoed[16] = {};
  size_t got = 0;
  if ((write(pair[0], "streamed", 8) != 8) || shutdown(pair[0], SHUT_WR)) {
    failures += failed("writing to a child's socket stream failed");
  }
  while (got < sizeof(echoed)) {
    pollfd entry{pair[0], POLLIN, 0};
    if (poll(&entry, 1, 5000) != 1) {
      break;
    }
    auto moved = read(pair[0], echoed + got, sizeof(echoed) - got);
    if (moved <= 0) {
      break;
    }
    got += static_cast<size_t>(moved);
  }
  if ((got != 8) || memcmp(echoed, "streamed", 8)) {
    failures += failed("a child did not echo through a nonblocking socket as its streams");
  }

  int status = 0;
  if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status) || WEXITSTATUS(status)) {
    failures += failed("a child on a nonblocking socket did not exit cleanly");
  }
  return failures;
}

// A socket given as a child's standard input and output is the socket in the child, which polls it
// as this process would: empty until this process writes, readable after (socketStreamsChild).
int checkStreamReadiness() {
  Pair pair(SOCK_STREAM);
  if (!pair.valid()) {
    return failed("a socketpair for a child's streams failed");
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pair[1], 0);
  posix_spawn_file_actions_adddup2(&actions, pair[1], 1);
  const char *arguments[] = {"TestSuite", "--socket-streams-child", nullptr};
  char *environment[] = {nullptr};
  pid_t child = -1;
  auto error = posix_spawn(&child, "/Desktop/Apps/TestSuite", &actions, nullptr,
                           const_cast<char *const *>(arguments), environment);
  posix_spawn_file_actions_destroy(&actions);
  if (error) {
    errno = error;
    return failed("a child could not be started with a socket as its streams");
  }
  pair.close(1);

  // The child writes once it has found its input empty, and reads once this has written.
  int failures = 0;
  char report[8] = {};
  if ((read(pair[0], report, sizeof(report)) != 5) || memcmp(report, "empty", 5) ||
      (write(pair[0], "x", 1) != 1)) {
    failures += failed("a child did not find its socket input empty before it was written");
  }

  int status = 0;
  if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status) || WEXITSTATUS(status)) {
    errno = WIFEXITED(status) ? WEXITSTATUS(status) : 0;
    failures += failed("a child polling its socket input failed (errno is its exit code)");
  }
  return failures;
}
} // namespace

// The child's half of checkStreamReadiness.
int socketStreamsChild() {
  struct stat status{};
  if (fstat(0, &status) || !S_ISSOCK(status.st_mode)) {
    return 1;
  }

  pollfd entry{0, POLLIN, 0};
  if (poll(&entry, 1, 0) != 0) {
    return 2;
  }
  if (write(1, "empty", 5) != 5) {
    return 3;
  }

  entry = {0, POLLIN, 0};
  char byte = 0;
  if ((poll(&entry, 1, 5000) != 1) || !(entry.revents & POLLIN)) {
    return 4;
  }
  return ((read(0, &byte, 1) == 1) && (byte == 'x')) ? 0 : 5;
}

// The child's half of checkChild: connect, take the descriptor, and write through it.
int localSocketChild() {
  int connection = socket(AF_UNIX, SOCK_STREAM, 0);
  if ((connection < 0) || connectTo(connection, kForChild)) {
    return 1;
  }

  char byte = 0;
  int received[4] = {-1, -1, -1, -1};
  size_t count = 0;
  int flags = 0;
  if ((receiveDescriptors(connection, &byte, 1, received, count, flags) != 1) || (count != 1)) {
    return 2;
  }
  return (write(received[0], "child", 5) == 5) ? 0 : 3;
}

int testLocalSockets() {
  return checkStream() + checkTransfer() + checkReadiness() + checkShutdownWakes() +
         checkRecords(SOCK_SEQPACKET, "socketpair(SOCK_SEQPACKET) failed") +
         checkRecords(SOCK_DGRAM, "socketpair(SOCK_DGRAM) failed") + checkPassing() +
         checkSharedPages() + checkPassingFiles() + checkNamed() + checkChild() + checkAsStreams() +
         checkStreamReadiness();
}
} // namespace desktop
