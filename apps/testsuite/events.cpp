/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Event pairs
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <base/handle.h>
#include <base/log.h>
#include <base/system/event.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/timer.h>
#include <stdint.h>
#include <thread>

// What an event pair reports through a port: masks, the level behavior that keeps a binding
// reporting while its bits are set, coalescing, rights, and the kernel's peer-closed bit. See
// common-include/base/system/event.h.
namespace desktop {
int testEvents();

namespace {

constexpr uint32_t kReadable = 1u << 0;
constexpr uint32_t kWritable = 1u << 1;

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

// One packet, or kNotReady when none arrives within `timeout` microseconds.
SystemCallError take(PortHandle port, PortPacket &packet, int64_t timeout) {
  size_t count = 1;
  return base::portWait(port, &packet, &count, timeout);
}

// Masks, rearming and clearing on one pair with a single binding.
int checkMasks(EventHandle mine, EventHandle theirs, PortHandle port) {
  int failures = 0;

  uint32_t bits = ~0u;
  failures += expect(base::eventRead(mine, &bits), SystemCallError::kSuccess, "reading a new end");
  if (bits) {
    failures += report("a new end has bits set");
  }

  constexpr uintptr_t kKey = 0xe7e7;
  failures += expect(base::objectWaitAsync(mine, port, kKey, kReadable), SystemCallError::kSuccess,
                     "binding for readable");

  // Writable is outside the mask, so the binding stays quiet. This is the reason for the mask: a
  // connected socket is writable almost always, and a reader must not wake for it.
  failures += expect(base::eventSignalPeer(theirs, 0, kWritable), SystemCallError::kSuccess,
                     "setting writable from the peer");
  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kNotReady) {
    failures += report("a bit outside the mask was reported");
  }

  // Readable is inside it. The packet carries every bit, not only the masked ones.
  failures += expect(base::eventSignalPeer(theirs, 0, kReadable), SystemCallError::kSuccess,
                     "setting readable from the peer");
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("a bit inside the mask was not reported");
  } else if ((packet.key != kKey) || (packet.type != PortPacket::Type::kSignal) ||
             (packet.signal.count != (kReadable | kWritable))) {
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

  failures += expect(base::eventRead(mine, &bits), SystemCallError::kSuccess, "reading bits");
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

  failures += expect(base::objectWaitAsync(mine, port, 1, 0), SystemCallError::kInvalid,
                     "binding with an empty mask");
  failures += expect(base::eventSignal(mine, 0, kEventPeerClosed), SystemCallError::kInvalid,
                     "setting the peer-closed bit");
  failures += expect(base::eventSignal(mine, kEventPeerClosed, 0), SystemCallError::kInvalid,
                     "clearing the peer-closed bit");

  // Options belong to events: other sources still refuse them.
  failures += expect(base::objectWaitAsync(port, port, 1, kReadable), SystemCallError::kInvalid,
                     "binding a port with options");

  EventHandle watchOnly;
  failures += expect(base::handleDuplicate(mine, EventRights::kObserve, &watchOnly),
                     SystemCallError::kSuccess, "duplicating with kObserve alone");
  failures += expect(base::eventSignal(watchOnly, 0, kReadable), SystemCallError::kAccess,
                     "signalling without kSignal");
  failures += expect(base::eventSignalPeer(watchOnly, 0, kReadable), SystemCallError::kAccess,
                     "signalling the peer without kSignalPeer");
  uint32_t bits = 0;
  failures +=
      expect(base::eventRead(watchOnly, &bits), SystemCallError::kSuccess, "reading with kObserve");
  base::handleClose(watchOnly);

  return failures;
}

// A thread blocked in portWait wakes when another thread sets a bit. This is the whole of what
// poll() will rely on.
int checkWakeup(EventHandle mine, EventHandle theirs, PortHandle port) {
  int failures = 0;

  failures += expect(base::objectWaitAsync(mine, port, 2, kReadable), SystemCallError::kSuccess,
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
      base::objectWaitAsync(timer, sleeper, 0, 0);
      base::timerSet(timer, kSystemCallTimerRelative, 20000, 0);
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

// Destroying one end sets kEventPeerClosed on the other, which a binding made before or after
// reports, and the survivor can no longer reach the peer.
int checkPeerClosed(EventHandle mine, EventHandle theirs, PortHandle port) {
  int failures = 0;

  failures += expect(base::objectWaitAsync(mine, port, 3, kEventPeerClosed),
                     SystemCallError::kSuccess, "binding for peer-closed");
  base::handleClose(theirs);

  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("closing the peer was not reported");
  } else if (!(packet.signal.count & kEventPeerClosed)) {
    failures += report("the peer-closed packet did not carry the bit");
  }

  failures += expect(base::eventSignalPeer(mine, 0, kReadable), SystemCallError::kNotFound,
                     "signalling a closed peer");

  // A new binding after the fact still hears it.
  failures += expect(base::objectWaitAsync(mine, port, 4, kEventPeerClosed),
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

  // Closes `theirs`.
  failures += checkPeerClosed(mine, theirs, port);

  base::handleClose(mine);
  base::handleClose(port);
  return failures;
}
} // namespace desktop
