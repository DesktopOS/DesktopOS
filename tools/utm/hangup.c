// Loaded into the QEMU launcher's process, where it replaces poll() for the libraries QEMU loads.
//
// virglrenderer learns that a render worker has crashed by polling the worker's socket with no
// events requested, which POSIX answers with POLLHUP once the peer has closed: its fence thread
// waits for that or a fence, and its connection check then finds the socket closed and retires the
// crashed context's fences. macOS reports POLLHUP for a socket only when an event is requested, so
// neither sees the crash, and QEMU holds the guest's fenced commands for that context unanswered
// for the rest of the run.
//
// This asks for POLLIN on each descriptor polled with no events and reports only its hangup and
// error bits, as Linux would. One readable but not hung up, as the socket is while a reply waits
// for virglrenderer's main thread, is left out of the wait for up to RECHECK_MILLISECONDS at a
// time, so its data neither ends the wait nor makes it spin, and a hangup behind that data is
// still seen.
//
// dyld applies an interposer only from a library loaded at launch, not from the executable itself,
// so this is a library the launcher links.

#include <poll.h>
#include <time.h>

// Calls with more descriptors than this are passed on unchanged.
#define MAXIMUM_DESCRIPTORS 64

// How long a readable descriptor is left out of the wait before it is polled again.
#define RECHECK_MILLISECONDS 10

static long long milliseconds(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int hangupPoll(struct pollfd *descriptors, nfds_t count, int timeout) {
  nfds_t watched = 0;
  for (nfds_t index = 0; index < count; ++index) {
    watched += (descriptors[index].fd >= 0) && (descriptors[index].events == 0);
  }
  if (!watched || (count > MAXIMUM_DESCRIPTORS)) {
    return poll(descriptors, count, timeout);
  }

  struct pollfd asked[MAXIMUM_DESCRIPTORS];
  for (nfds_t index = 0; index < count; ++index) {
    asked[index] = descriptors[index];
    if (asked[index].events == 0) {
      asked[index].events = POLLIN;
    }
  }

  long long deadline = (timeout > 0) ? milliseconds() + timeout : 0;
  int remaining = timeout;
  int resting = 0;
  for (;;) {
    int wait = remaining;
    if (resting && ((wait < 0) || (wait > RECHECK_MILLISECONDS))) {
      wait = RECHECK_MILLISECONDS;
    }
    int ready = poll(asked, count, wait);
    if (ready < 0) {
      return ready;
    }

    int reported = 0;
    resting = 0;
    for (nfds_t index = 0; index < count; ++index) {
      if ((asked[index].fd < 0) && (descriptors[index].fd >= 0)) {
        asked[index].fd = descriptors[index].fd;
        descriptors[index].revents = 0;
        continue;
      }
      short events = asked[index].revents;
      if (descriptors[index].events == 0) {
        if ((events & POLLIN) && !(events & (POLLERR | POLLHUP | POLLNVAL))) {
          asked[index].fd = -1;
          resting = 1;
        }
        events &= POLLERR | POLLHUP | POLLNVAL;
      }
      descriptors[index].revents = events;
      reported += events != 0;
    }

    if (reported || (timeout == 0)) {
      return reported;
    }
    if (timeout > 0) {
      long long left = deadline - milliseconds();
      if (left <= 0) {
        return 0;
      }
      remaining = (int)left;
    }
  }
}

__attribute__((used, section("__DATA,__interpose"))) static const struct {
  const void *replacement;
  const void *replaced;
} kInterposers[] = {{(const void *)hangupPoll, (const void *)poll}};
