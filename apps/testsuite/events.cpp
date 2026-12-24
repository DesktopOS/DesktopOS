/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event pairs
 *   Desktop Test Suite
 **********************************************************/
// For ppoll().
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <atomic>
#include <base/clock.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/system/channel.h>
#include <base/system/event.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/timer.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <sys/select.h>
#include <thread>
#include <time.h>
#include <unistd.h>

// What an event pair reports through a port: masks, the level behavior that keeps a binding
// reporting while its bits are set, coalescing, rights, and the kernel's peer-closed bit. See
// common-include/base/system/event.h.
namespace desktop {
int testEvents();
int testPoll();

namespace {

constexpr uint32_t kReadable = userSignal(0);
constexpr uint32_t kWritable = userSignal(1);

int report(const char *what) {
  base::logError("Events: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Events: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

// The deadline for a wait of `timeout` microseconds: none for -1, and one already passed for zero.
uint64_t deadlineIn(int64_t timeout) {
  if (timeout < 0) {
    return kDeadlineNever;
  }
  if (!timeout) {
    return 0;
  }
  return base::systemDeadline(base::deadlineAfter(std::chrono::microseconds(timeout)));
}

// One packet, or kTimedOut when none arrives within `timeout` microseconds.
SystemCallError take(PortHandle port, PortPacket &packet, int64_t timeout) {
  size_t count = 1;
  return base::portWait(port, &packet, &count, deadlineIn(timeout));
}

// Masks, rearming and clearing on one pair with a single binding.
int checkMasks(EventHandle mine, EventHandle theirs, PortHandle port) {
  int failures = 0;

  uint32_t bits = ~0u;
  failures +=
      expect(base::objectSignals(mine, &bits), SystemCallError::kSuccess, "reading a new end");
  if (bits) {
    failures += report("a new end has bits set");
  }

  constexpr uintptr_t kKey = 0xe7e7;
  failures += expect(base::objectWaitAsync(mine, port, kKey, kReadable, 0),
                     SystemCallError::kSuccess, "binding for readable");

  // Writable is outside the mask, so the binding stays quiet. This is the reason for the mask: a
  // connected socket is writable almost always, and a reader must not wake for it.
  failures += expect(base::eventSignalPeer(theirs, 0, kWritable), SystemCallError::kSuccess,
                     "setting writable from the peer");
  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kTimedOut) {
    failures += report("a bit outside the mask was reported");
  }

  // Readable is inside it. The packet names the masked bit that fired it, and carries every bit.
  failures += expect(base::eventSignalPeer(theirs, 0, kReadable), SystemCallError::kSuccess,
                     "setting readable from the peer");
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("a bit inside the mask was not reported");
  } else if ((packet.key != kKey) || (packet.type != PortPacket::Type::kSignal) ||
             (packet.signal.trigger != kReadable) ||
             (packet.signal.observed != (kReadable | kWritable))) {
    failures += report("the packet named the wrong key, type or bits");
  }

  // Still set, so taking the packet queues another: nothing clears a bit by reporting it.
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("a bit still set was not reported again");
  }

  // Setting it again and again while a packet waits queues one packet, not many.
  for (int i = 0; i < 100; ++i) {
    base::eventSignalPeer(theirs, kReadable, kReadable);
  }

  // The consumer clears its own bit. One packet may already be queued; after that, nothing.
  failures += expect(base::eventSignal(mine, kReadable, 0), SystemCallError::kSuccess,
                     "clearing readable on the watched end");
  int stale = 0;
  while (take(port, packet, 0) == SystemCallError::kSuccess) {
    ++stale;
  }
  if (stale > 1) {
    failures += report("repeated setting queued more than one packet");
  }

  failures += expect(base::objectSignals(mine, &bits), SystemCallError::kSuccess, "reading bits");
  if (bits != kWritable) {
    failures += report("clearing one bit changed another");
  }

  failures += expect(base::objectWaitCancel(mine, port, kKey), SystemCallError::kSuccess,
                     "cancelling the binding");
  return failures;
}

// What may not be asked of an event, and what a weaker handle cannot do.
int checkRefusals(EventHandle mine, PortHandle port) {
  int failures = 0;

  failures += expect(base::objectWaitAsync(mine, port, 1, 0, 0), SystemCallError::kInvalid,
                     "binding with an empty mask");
  failures += expect(base::objectWaitAsync(mine, port, 1, kReadable, 1u << 7),
                     SystemCallError::kInvalid, "binding with an unknown option");
  failures += expect(base::eventSignal(mine, 0, kSignalPeerClosed), SystemCallError::kInvalid,
                     "setting the peer-closed bit");
  failures += expect(base::eventSignal(mine, kSignalPeerClosed, 0), SystemCallError::kInvalid,
                     "clearing the peer-closed bit");
  failures += expect(base::eventSignal(mine, 0, kSignalReady), SystemCallError::kInvalid,
                     "setting a kernel bit");

  // User bits belong to events: a port never raises one, so a binding for nothing else is refused.
  failures += expect(base::objectWaitAsync(port, port, 1, kReadable, 0), SystemCallError::kInvalid,
                     "binding a port to a user bit");

  EventHandle watchOnly;
  failures += expect(base::handleDuplicate(mine, EventRights::kObserve, &watchOnly),
                     SystemCallError::kSuccess, "duplicating with kObserve alone");
  failures += expect(base::eventSignal(watchOnly, 0, kReadable), SystemCallError::kAccessDenied,
                     "signalling without kSignal");
  failures += expect(base::eventSignalPeer(watchOnly, 0, kReadable), SystemCallError::kAccessDenied,
                     "signalling the peer without kSignalPeer");
  uint32_t bits = 0;
  failures += expect(base::objectSignals(watchOnly, &bits), SystemCallError::kSuccess,
                     "reading with kObserve");
  base::handleClose(watchOnly);

  return failures;
}

// A thread blocked in portWait wakes when another thread sets a bit. This is the whole of what
// poll() will rely on.
int checkWakeup(EventHandle mine, EventHandle theirs, PortHandle port) {
  int failures = 0;

  failures += expect(base::objectWaitAsync(mine, port, 2, kReadable, 0), SystemCallError::kSuccess,
                     "binding for the wakeup");

  std::atomic<bool> woke = false;
  std::thread waiter([&] {
    PortPacket packet{};
    woke = take(port, packet, 5000000) == SystemCallError::kSuccess;
  });

  // Give the waiter time to block, so the wake is a real one rather than a packet already queued.
  // Not required for correctness either way.
  TimerHandle timer;
  if (base::timerCreate(&timer) == SystemCallError::kSuccess) {
    PortHandle sleeper;
    if (base::portCreate(&sleeper) == SystemCallError::kSuccess) {
      base::objectWaitAsync(timer, sleeper, 0, kSignalReady, kWaitOnce);
      base::timerSet(timer,
                     desktop::base::systemDeadline(
                         desktop::base::deadlineAfter(std::chrono::microseconds(20000))),
                     0);
      PortPacket fired{};
      take(sleeper, fired, -1);
      base::handleClose(sleeper);
    }
    base::handleClose(timer);
  }

  base::eventSignalPeer(theirs, 0, kReadable);
  waiter.join();
  if (!woke) {
    failures += report("a blocked waiter did not wake when the peer set a bit");
  }

  base::eventSignal(mine, kReadable, 0);
  base::objectWaitCancel(mine, port, 2);
  PortPacket stale{};
  while (take(port, stale, 0) == SystemCallError::kSuccess) {
  }

  return failures;
}

// Destroying one end sets kSignalPeerClosed on the other, which a binding made before or after
// reports, and the survivor can no longer reach the peer.
int checkPeerClosed(EventHandle mine, EventHandle theirs, PortHandle port) {
  int failures = 0;

  failures += expect(base::objectWaitAsync(mine, port, 3, kSignalPeerClosed, kWaitOnce),
                     SystemCallError::kSuccess, "binding for peer-closed");
  base::handleClose(theirs);

  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("closing the peer was not reported");
  } else if (packet.signal.trigger != kSignalPeerClosed) {
    failures += report("the peer-closed packet did not carry the bit");
  }

  failures += expect(base::eventSignalPeer(mine, 0, kReadable), SystemCallError::kPeerClosed,
                     "signalling a closed peer");

  // A new binding after the fact still hears it.
  failures += expect(base::objectWaitAsync(mine, port, 4, kSignalPeerClosed, kWaitOnce),
                     SystemCallError::kSuccess, "binding after the peer closed");
  bool fresh = false;
  for (int i = 0; i < 4; ++i) {
    if ((take(port, packet, 0) == SystemCallError::kSuccess) && (packet.key == 4)) {
      fresh = true;
    }
  }
  if (!fresh) {
    failures += report("a binding made after the peer closed was not told");
  }

  base::objectWaitCancel(mine, port, 3);
  base::objectWaitCancel(mine, port, 4);
  return failures;
}
} // namespace

// A channel end's user bits, which its holders set with channelSignal: they report through a
// binding like an event's, stay on the end they were set on, and the kernel's bits and a handle
// without kSignal are refused. A port of its own, since closing the end sends the spent binding's
// kCanceled packet there.
int checkChannelBits() {
  ChannelHandle near;
  ChannelHandle far;
  PortHandle port;
  if ((base::channelCreate(&near, &far) != SystemCallError::kSuccess) ||
      (base::portCreate(&port) != SystemCallError::kSuccess)) {
    return report("a channel and a port could not be created");
  }

  int failures = 0;
  failures += expect(base::objectWaitAsync(near, port, 3, kReadable, kWaitOnce),
                     SystemCallError::kSuccess, "binding a channel end to a user bit");
  failures += expect(base::channelSignal(near, 0, kReadable), SystemCallError::kSuccess,
                     "setting a channel end's user bit");
  PortPacket packet{};
  size_t count = 1;
  if ((base::portWait(port, &packet, &count, deadlineIn(0)) != SystemCallError::kSuccess) ||
      (packet.key != 3) || !(packet.signal.observed & kReadable)) {
    failures += report("a channel end's user bit did not report");
  }

  uint32_t nearBits = 0;
  uint32_t farBits = 0;
  (void)base::objectSignals(near, &nearBits);
  (void)base::objectSignals(far, &farBits);
  if (!(nearBits & kReadable) || (farBits & kSignalUser)) {
    failures += report("a channel's user bit was not on the end it was set on alone");
  }

  failures += expect(base::channelSignal(near, 0, kSignalReady), SystemCallError::kInvalid,
                     "setting a channel's kernel bit");
  ChannelHandle watchOnly;
  failures += expect(base::handleDuplicate(near, ChannelRights::kObserve, &watchOnly),
                     SystemCallError::kSuccess, "duplicating a channel end with kObserve alone");
  failures += expect(base::channelSignal(watchOnly, kReadable, 0), SystemCallError::kAccessDenied,
                     "signalling a channel end without kSignal");

  base::handleClose(watchOnly);
  base::handleClose(near);
  base::handleClose(far);
  base::handleClose(port);
  return failures;
}

int testEvents() {
  EventHandle mine;
  EventHandle theirs;
  PortHandle port;
  if (base::eventCreate(&mine, &theirs) != SystemCallError::kSuccess) {
    return report("an event pair could not be created");
  }
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return report("a port could not be created");
  }

  int failures = checkMasks(mine, theirs, port);
  failures += checkRefusals(mine, port);
  failures += checkWakeup(mine, theirs, port);
  failures += checkChannelBits();

  // Closes `theirs`.
  failures += checkPeerClosed(mine, theirs, port);

  base::handleClose(mine);
  base::handleClose(port);
  return failures;
}

namespace {

int64_t microsecondsSince(const timespec &start) {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (now.tv_sec - start.tv_sec) * 1000000ll + (now.tv_nsec - start.tv_nsec) / 1000;
}

// A pipe's ends from poll()'s side: write end ready at once, read end not until written, the wait
// woken by another thread rather than found by checking again, and a timeout that elapses.
int checkPipeWaits() {
  int failures = 0;

  int ends[2] = {-1, -1};
  if (pipe(ends)) {
    return report("a pipe could not be made");
  }

  pollfd both[2] = {{.fd = ends[0], .events = POLLIN, .revents = 0},
                    {.fd = ends[1], .events = POLLOUT, .revents = 0}};
  if ((poll(both, 2, 0) != 1) || both[0].revents || (both[1].revents != POLLOUT)) {
    failures += report("an empty pipe was not writable only");
  }

  // The timeout elapses with nothing written: the wait ends on time, not early.
  timespec started{};
  clock_gettime(CLOCK_MONOTONIC, &started);
  pollfd reading = {.fd = ends[0], .events = POLLIN, .revents = 0};
  if (poll(&reading, 1, 30) != 0) {
    failures += report("a poll of an empty pipe did not time out");
  }
  if (microsecondsSince(started) < 30000) {
    failures += report("a 30 ms poll returned early");
  }

  // Waits under a millisecond, which ppoll() and pselect() can ask for, wait that long.
  timespec brief = {0, 400000};
  clock_gettime(CLOCK_MONOTONIC, &started);
  if ((ppoll(&reading, 1, &brief, nullptr) != 0) || (microsecondsSince(started) < 400)) {
    failures += report("a 400 us ppoll did not wait and time out");
  }
  fd_set briefly;
  FD_ZERO(&briefly);
  FD_SET(ends[0], &briefly);
  clock_gettime(CLOCK_MONOTONIC, &started);
  if ((pselect(ends[0] + 1, &briefly, nullptr, nullptr, &brief, nullptr) != 0) ||
      (microsecondsSince(started) < 400)) {
    failures += report("a 400 us pselect did not wait and time out");
  }
  brief.tv_nsec = 1000000000;
  if ((ppoll(&reading, 1, &brief, nullptr) != -1) || (errno != EINVAL)) {
    failures += report("ppoll took a timeout with too many nanoseconds");
  }

  // Woken by a write from another thread while waiting with no limit.
  std::thread writer([&] {
    timespec pause = {0, 20000000};
    nanosleep(&pause, nullptr);
    (void)write(ends[1], "x", 1);
  });
  reading.revents = 0;
  auto woken = poll(&reading, 1, -1);
  writer.join();
  if ((woken != 1) || (reading.revents != POLLIN)) {
    failures += report("a waiting poll was not woken by a write");
  }

  // Draining clears it again before read() returns.
  char byte = 0;
  (void)read(ends[0], &byte, 1);
  reading.revents = 0;
  if (poll(&reading, 1, 0) != 0) {
    failures += report("a drained pipe stayed readable");
  }

  // The last writer closing is readable (end of file) and a hangup, reported unasked.
  close(ends[1]);
  reading.revents = 0;
  if ((poll(&reading, 1, 1000) != 1) || (reading.revents != (POLLIN | POLLHUP))) {
    failures += report("a pipe whose writer closed was not readable and hung up");
  }

  // select() over the same machinery.
  fd_set readable;
  FD_ZERO(&readable);
  FD_SET(ends[0], &readable);
  timeval none = {0, 0};
  if ((select(ends[0] + 1, &readable, nullptr, nullptr, &none) != 1) ||
      !FD_ISSET(ends[0], &readable)) {
    failures += report("select did not report a hung-up pipe readable");
  }

  close(ends[0]);
  return failures;
}

// Many descriptors, past the count poll() handles without allocating, one of which becomes ready.
int checkManyDescriptors() {
  int failures = 0;
  constexpr int kPipes = 24;
  int ends[kPipes][2];
  pollfd entries[kPipes];
  for (int index = 0; index < kPipes; ++index) {
    if (pipe(ends[index])) {
      for (int made = 0; made < index; ++made) {
        close(ends[made][0]);
        close(ends[made][1]);
      }
      return report("pipes for the many-descriptor poll could not be made");
    }
    entries[index] = {.fd = ends[index][0], .events = POLLIN, .revents = 0};
  }

  std::thread writer([&] {
    timespec pause = {0, 10000000};
    nanosleep(&pause, nullptr);
    (void)write(ends[kPipes - 1][1], "y", 1);
  });
  auto ready = poll(entries, kPipes, 2000);
  writer.join();
  if ((ready != 1) || (entries[kPipes - 1].revents != POLLIN)) {
    failures += report("the last of many descriptors was not reported");
  }

  for (auto &pair : ends) {
    close(pair[0]);
    close(pair[1]);
  }
  return failures;
}
} // namespace

int testPoll() {
  int failures = checkPipeWaits();
  failures += checkManyDescriptors();

  // Nothing to watch but time.
  timespec started{};
  clock_gettime(CLOCK_MONOTONIC, &started);
  if (poll(nullptr, 0, 20) != 0) {
    failures += report("an empty poll did not reach its deadline");
  }
  if (microsecondsSince(started) < 20000) {
    failures += report("an empty 20 ms poll returned early");
  }

  return failures;
}
} // namespace desktop
