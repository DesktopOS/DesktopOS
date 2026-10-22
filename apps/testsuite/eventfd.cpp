/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   eventfd
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <thread>
#include <time.h>
#include <unistd.h>

// Event counters through the C library's eventfd: reads taking the count or one of it, writes
// adding to it, the limits Linux keeps, nonblocking calls, readiness through poll() and epoll, and
// a blocked read woken by another thread. See services/files.md#event-counters.
namespace desktop {
int testEventfd();

namespace {

int failed(const char *what) {
  base::logError("eventfd: %s (errno %d).", what, errno);
  return 1;
}

bool add(int counter, uint64_t value) {
  return write(counter, &value, sizeof(value)) == sizeof(value);
}

bool take(int counter, uint64_t expected) {
  uint64_t value = 0;
  return (read(counter, &value, sizeof(value)) == sizeof(value)) && (value == expected);
}

short polled(int counter) {
  pollfd entry{counter, POLLIN | POLLOUT, 0};
  return (poll(&entry, 1, 0) == 1) ? entry.revents : 0;
}

int checkCounting() {
  int failures = 0;
  int counter = eventfd(5, EFD_NONBLOCK);
  if (counter < 0) {
    return failed("eventfd failed");
  }

  if (!take(counter, 5)) {
    failures += failed("the initial count was not read");
  }
  uint64_t value = 0;
  if ((read(counter, &value, sizeof(value)) != -1) || (errno != EAGAIN)) {
    failures += failed("a nonblocking read of zero did not fail with EAGAIN");
  }
  if (!add(counter, 2) || !add(counter, 3) || !take(counter, 5)) {
    failures += failed("two writes were not read as their sum");
  }

  // Linux's limits: an 8-byte buffer, never UINT64_MAX, and no more than UINT64_MAX - 1 in all.
  uint32_t small = 1;
  if ((write(counter, &small, sizeof(small)) != -1) || (errno != EINVAL)) {
    failures += failed("a 4-byte write was not refused with EINVAL");
  }
  if (add(counter, UINT64_MAX) || (errno != EINVAL)) {
    failures += failed("a write of UINT64_MAX was not refused with EINVAL");
  }
  if (!add(counter, UINT64_MAX - 1) || add(counter, 1) || (errno != EAGAIN)) {
    failures += failed("a write past the maximum did not fail with EAGAIN");
  }
  if (polled(counter) != POLLIN) {
    failures += failed("a full counter was not readable only");
  }
  if (!take(counter, UINT64_MAX - 1) || (polled(counter) != POLLOUT)) {
    failures += failed("an emptied counter was not writable only");
  }
  close(counter);

  counter = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
  if ((counter < 0) || !take(counter, 1) || !take(counter, 1) ||
      (read(counter, &value, sizeof(value)) != -1)) {
    failures += failed("a semaphore did not give one per read");
  }
  close(counter);

  if ((eventfd(0, 0x40000000) != -1) || (errno != EINVAL)) {
    failures += failed("an unknown flag was not refused");
  }
  return failures;
}

int checkWaiting() {
  int failures = 0;
  int counter = eventfd(0, EFD_CLOEXEC);
  int set = epoll_create1(EPOLL_CLOEXEC);
  epoll_event interest{};
  interest.events = EPOLLIN;
  interest.data.u64 = 4;
  if ((counter < 0) || (set < 0) || epoll_ctl(set, EPOLL_CTL_ADD, counter, &interest)) {
    close(counter);
    close(set);
    return failed("a counter could not be watched");
  }

  epoll_event ready[2]{};
  if (epoll_wait(set, ready, 2, 0) != 0) {
    failures += failed("an empty counter was reported");
  }

  // A blocking read waits for another thread's write; then epoll reports nothing again.
  std::thread writer([counter] {
    timespec pause = {0, 20 * 1000000};
    nanosleep(&pause, nullptr);
    (void)add(counter, 7);
  });
  if (!take(counter, 7)) {
    failures += failed("a blocking read was not woken by a write");
  }
  writer.join();
  if (epoll_wait(set, ready, 2, 0) != 0) {
    failures += failed("a drained counter was still reported");
  }

  std::thread second([counter] {
    timespec pause = {0, 20 * 1000000};
    nanosleep(&pause, nullptr);
    (void)add(counter, 1);
  });
  auto count = epoll_wait(set, ready, 2, 1000);
  second.join();
  if ((count != 1) || (ready[0].data.u64 != 4) || (ready[0].events != EPOLLIN)) {
    failures += failed("a write did not wake an epoll wait on the counter");
  }
  if (!take(counter, 1)) {
    failures += failed("the count epoll reported was not read");
  }

  // O_NONBLOCK set afterward applies.
  uint64_t value = 0;
  if (fcntl(counter, F_SETFL, O_NONBLOCK) || !(fcntl(counter, F_GETFL) & O_NONBLOCK) ||
      (read(counter, &value, sizeof(value)) != -1) || (errno != EAGAIN)) {
    failures += failed("O_NONBLOCK from fcntl did not make a read fail with EAGAIN");
  }
  close(set);
  close(counter);
  return failures;
}
} // namespace

int testEventfd() { return checkCounting() + checkWaiting(); }
} // namespace desktop
