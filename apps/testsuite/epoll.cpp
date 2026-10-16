/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   epoll
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <thread>
#include <time.h>
#include <unistd.h>

// Watch sets through the C library's epoll calls, over pipes: level, edge and one-shot reports,
// waits woken by other threads, registrations ending with their file, sets inside sets, and the
// refusals Linux makes. Sockets are checked in sockets.cpp. See services/files.md#watch-sets.
namespace desktop {
int testEpoll();

namespace {

int report(const char *what) {
  base::logError("epoll: %s (errno %d).", what, errno);
  return 1;
}

struct Pipe {
  int ends[2] = {-1, -1};

  Pipe() {
    if (pipe(ends)) {
      ends[0] = ends[1] = -1;
    }
  }
  ~Pipe() {
    for (auto end : ends) {
      if (end >= 0) {
        close(end);
      }
    }
  }

  int reader() const { return ends[0]; }
  int writer() const { return ends[1]; }
  bool valid() const { return ends[0] >= 0; }

  void closeReader() {
    close(ends[0]);
    ends[0] = -1;
  }
  void closeWriter() {
    close(ends[1]);
    ends[1] = -1;
  }
};

struct Set {
  int descriptor = epoll_create1(EPOLL_CLOEXEC);
  ~Set() {
    if (descriptor >= 0) {
      close(descriptor);
    }
  }

  int add(int watched, uint32_t events, uint64_t data) {
    epoll_event interest{};
    interest.events = events;
    interest.data.u64 = data;
    return epoll_ctl(descriptor, EPOLL_CTL_ADD, watched, &interest);
  }

  int modify(int watched, uint32_t events, uint64_t data) {
    epoll_event interest{};
    interest.events = events;
    interest.data.u64 = data;
    return epoll_ctl(descriptor, EPOLL_CTL_MOD, watched, &interest);
  }

  // One wait that reports `data` with exactly `events`, and nothing else.
  bool reports(int timeout, uint64_t data, uint32_t events) {
    epoll_event ready[4]{};
    return (epoll_wait(descriptor, ready, 4, timeout) == 1) && (ready[0].data.u64 == data) &&
           (ready[0].events == events);
  }

  bool quiet() {
    epoll_event ready[4]{};
    return epoll_wait(descriptor, ready, 4, 0) == 0;
  }
};

void pause(long milliseconds) {
  timespec pause = {0, milliseconds * 1000000};
  nanosleep(&pause, nullptr);
}

int64_t microsecondsSince(const timespec &start) {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (now.tv_sec - start.tv_sec) * 1000000ll + (now.tv_nsec - start.tv_nsec) / 1000;
}

// Level-triggered: reported while readable, on every wait, and not once drained. A timed wait
// elapses, and a wait without limit is woken by another thread's write.
int checkLevel() {
  int failures = 0;
  Pipe pipe;
  Set set;
  if (!pipe.valid() || (set.descriptor < 0) || set.add(pipe.reader(), EPOLLIN, 7)) {
    return report("a pipe could not be watched");
  }

  if (!set.quiet()) {
    failures += report("an empty pipe was reported");
  }

  timespec started{};
  clock_gettime(CLOCK_MONOTONIC, &started);
  epoll_event ready[2]{};
  if (epoll_wait(set.descriptor, ready, 2, 30) != 0) {
    failures += report("a wait on an empty pipe did not time out");
  }
  if (microsecondsSince(started) < 30000) {
    failures += report("a 30 ms wait returned early");
  }

  (void)write(pipe.writer(), "ab", 2);
  if (!set.reports(0, 7, EPOLLIN) || !set.reports(0, 7, EPOLLIN)) {
    failures += report("a readable pipe was not reported on each wait");
  }

  char bytes[2];
  (void)read(pipe.reader(), bytes, 2);
  if (!set.quiet()) {
    failures += report("a drained pipe was still reported");
  }

  std::thread writer([&] {
    pause(20);
    (void)write(pipe.writer(), "c", 1);
  });
  auto woken = set.reports(-1, 7, EPOLLIN);
  writer.join();
  if (!woken) {
    failures += report("a waiting epoll_wait was not woken by a write");
  }
  (void)read(pipe.reader(), bytes, 1);

  // The last writer closing is readable (end of file) and a hang-up, reported unasked.
  pipe.closeWriter();
  if (!set.reports(1000, 7, EPOLLIN | EPOLLHUP)) {
    failures += report("a pipe whose writer closed was not readable and hung up");
  }
  return failures;
}

// Edge-triggered: a source ready when registered reports once, then only when it becomes ready
// again after being drained.
int checkEdge() {
  int failures = 0;
  Pipe pipe;
  Set set;
  (void)write(pipe.writer(), "a", 1);
  if (!pipe.valid() || (set.descriptor < 0) || set.add(pipe.reader(), EPOLLIN | EPOLLET, 8)) {
    return report("a pipe could not be watched edge-triggered");
  }

  if (!set.reports(0, 8, EPOLLIN)) {
    failures += report("a pipe readable when registered was not reported");
  }
  if (!set.quiet()) {
    failures += report("an edge was reported twice");
  }

  char byte = 0;
  (void)read(pipe.reader(), &byte, 1);
  (void)write(pipe.writer(), "b", 1);
  if (!set.reports(1000, 8, EPOLLIN)) {
    failures += report("a pipe readable again after draining was not reported");
  }
  if (!set.quiet()) {
    failures += report("the second edge was reported twice");
  }
  return failures;
}

// One-shot: one report, then nothing until EPOLL_CTL_MOD arms it again.
int checkOneShot() {
  int failures = 0;
  Pipe pipe;
  Set set;
  if (!pipe.valid() || (set.descriptor < 0) || set.add(pipe.reader(), EPOLLIN | EPOLLONESHOT, 9)) {
    return report("a pipe could not be watched one-shot");
  }

  (void)write(pipe.writer(), "a", 1);
  if (!set.reports(1000, 9, EPOLLIN)) {
    failures += report("a one-shot registration did not report");
  }
  if (!set.quiet()) {
    failures += report("a one-shot registration reported twice");
  }

  if (set.modify(pipe.reader(), EPOLLIN | EPOLLONESHOT, 10) || !set.reports(0, 10, EPOLLIN)) {
    failures += report("modifying a one-shot registration did not arm it again");
  }
  return failures;
}

// More ready registrations than a wait has room for: each wait reports as many as fit, and the next
// reports the rest before repeating any, since a reported registration goes to the back.
int checkMany() {
  constexpr int kPipes = 40;
  Pipe pipes[kPipes];
  Set set;
  for (int index = 0; index < kPipes; ++index) {
    if (!pipes[index].valid() || set.add(pipes[index].reader(), EPOLLIN, index)) {
      return report("pipes for the many-descriptor set could not be watched");
    }
  }

  int written[] = {3, 21, 39};
  for (auto index : written) {
    (void)write(pipes[index].writer(), "x", 1);
  }

  uint64_t seen = 0;
  for (int round = 0; round < 2; ++round) {
    epoll_event ready[2]{};
    auto count = epoll_wait(set.descriptor, ready, 2, 1000);
    if (count != 2) {
      return report("a wait with room for two did not report two of three");
    }
    for (int index = 0; index < count; ++index) {
      seen |= 1ull << ready[index].data.u64;
    }
  }

  if (seen != ((1ull << 3) | (1ull << 21) | (1ull << 39))) {
    return report("two waits did not report every ready registration between them");
  }
  return 0;
}

// Registrations belong to the file, not the number, as on Linux: a duplicate keeps one alive after
// the registered number closes, and closing the last descriptor ends it.
int checkClosing() {
  int failures = 0;
  Set set;

  // Kept by a duplicate.
  {
    Pipe pipe;
    auto copy = dup(pipe.reader());
    if ((copy < 0) || set.add(pipe.reader(), EPOLLIN, 11)) {
      return report("a duplicated pipe could not be watched");
    }
    pipe.closeReader();
    (void)write(pipe.writer(), "a", 1);
    if (!set.reports(1000, 11, EPOLLIN)) {
      failures += report("a registration ended while a duplicate was open");
    }
    close(copy);
    if (!set.quiet()) {
      failures += report("a registration outlived its last descriptor");
    }
  }

  // Ended by the last close, so the source's owner going reports nothing afterward.
  {
    Pipe pipe;
    if (set.add(pipe.reader(), EPOLLIN, 12)) {
      return report("a pipe could not be watched for closing");
    }
    pipe.closeReader();
    pipe.closeWriter();
    if (!set.quiet()) {
      failures += report("a closed descriptor's registration reported");
    }
  }
  return failures;
}

// A set added to another, and polled: readable while what it watches is ready.
int checkNested() {
  int failures = 0;
  Pipe pipe;
  Set inner;
  Set outer;
  if (!pipe.valid() || inner.add(pipe.reader(), EPOLLIN, 13) ||
      outer.add(inner.descriptor, EPOLLIN, 14)) {
    return report("a set could not be watched by another");
  }

  pollfd polled{inner.descriptor, POLLIN, 0};
  if (!outer.quiet() || (poll(&polled, 1, 0) != 0)) {
    failures += report("a set with nothing ready was readable");
  }

  std::thread writer([&] {
    pause(20);
    (void)write(pipe.writer(), "a", 1);
  });
  auto woken = outer.reports(-1, 14, EPOLLIN);
  writer.join();
  if (!woken) {
    failures += report("an outer set was not woken by its inner set");
  }
  if ((poll(&polled, 1, 0) != 1) || (polled.revents != POLLIN)) {
    failures += report("poll did not report a set with something ready");
  }
  if (!inner.reports(0, 13, EPOLLIN)) {
    failures += report("the inner set did not report what woke the outer");
  }

  // Readable until a wait finds the pipe drained.
  char byte = 0;
  (void)read(pipe.reader(), &byte, 1);
  polled.revents = 0;
  if (!inner.quiet() || (poll(&polled, 1, 0) != 0)) {
    failures += report("a set stayed readable once drained");
  }

  // Asking a set for writability is accepted and never reported, as on Linux.
  pollfd writable{inner.descriptor, POLLOUT, 0};
  if (poll(&writable, 1, 0) != 0) {
    failures += report("a set was reported writable");
  }
  return failures;
}

// A registration added while another thread waits wakes it, without the wait starting again.
int checkAddWhileWaiting() {
  Pipe pipe;
  Set set;
  (void)write(pipe.writer(), "a", 1);

  std::thread adder([&] {
    pause(20);
    (void)set.add(pipe.reader(), EPOLLIN, 15);
  });
  auto woken = set.reports(5000, 15, EPOLLIN);
  adder.join();
  return woken ? 0 : report("adding a ready descriptor did not wake a waiting thread");
}

int checkRefusals() {
  int failures = 0;
  Pipe pipe;
  Set set;
  if (set.add(pipe.reader(), EPOLLIN, 0)) {
    return report("a pipe could not be watched for the refusals");
  }

  auto refused = [&](int result, int wanted, const char *what) {
    if ((result != -1) || (errno != wanted)) {
      failures += report(what);
    }
  };

  refused(set.add(pipe.reader(), EPOLLIN, 0), EEXIST, "adding a registration twice");
  refused(set.modify(pipe.writer(), EPOLLOUT, 0), ENOENT, "modifying what is not registered");
  refused(epoll_ctl(set.descriptor, EPOLL_CTL_DEL, pipe.writer(), nullptr), ENOENT,
          "removing what is not registered");
  refused(set.add(set.descriptor, EPOLLIN, 0), EINVAL, "a set watching itself");
  refused(set.add(-1, EPOLLIN, 0), EBADF, "watching a closed descriptor");

  epoll_event interest{};
  interest.events = EPOLLIN;
  refused(epoll_ctl(pipe.writer(), EPOLL_CTL_ADD, pipe.reader(), &interest), EINVAL,
          "a pipe used as a set");

  auto file = open("/", O_RDONLY | O_DIRECTORY);
  if (file >= 0) {
    refused(set.add(file, EPOLLIN, 0), EPERM, "watching a directory, which is always ready");
    close(file);
  }

  epoll_event ready[1];
  refused(epoll_wait(set.descriptor, ready, 0, 0), EINVAL, "a wait with no room");
  refused(epoll_create1(1), EINVAL, "an unknown creation flag");

  char byte = 0;
  refused(static_cast<int>(read(set.descriptor, &byte, 1)), EINVAL, "reading a set");

  if (epoll_ctl(set.descriptor, EPOLL_CTL_DEL, pipe.reader(), nullptr)) {
    failures += report("removing a registration");
  }
  (void)write(pipe.writer(), "a", 1);
  if (!set.quiet()) {
    failures += report("a removed registration reported");
  }
  return failures;
}
} // namespace

int testEpoll() {
  int failures = checkLevel();
  failures += checkEdge();
  failures += checkOneShot();
  failures += checkMany();
  failures += checkClosing();
  failures += checkNested();
  failures += checkAddWhileWaiting();
  failures += checkRefusals();
  return failures;
}
} // namespace desktop
