/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Object signals
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/timer.h>
#include <stdint.h>
#include <thread>

// What objectWaitAsync's masks and options mean across object types: a channel's readable,
// writable and peer-closed signals, level, edge and one-shot bindings, and what is refused. Event
// pairs have their own suite in events.cpp. See common-include/base/system/object.h.
namespace desktop {
int testSignals();

namespace {

int report(const char *what) {
  base::logError("Signals: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Signals: %s returned %d, not %d.", what, static_cast<int>(error),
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

// How many packets are queued now, taking each.
int drain(PortHandle port) {
  int found = 0;
  PortPacket packet{};
  while ((take(port, packet, 0) == SystemCallError::kSuccess) && (found < 64)) {
    ++found;
  }
  return found;
}

SystemCallError writeByte(ChannelHandle channel, char value) {
  return base::channelWrite(channel, &value, sizeof(value), nullptr, 0);
}

SystemCallError readByte(ChannelHandle channel) {
  char value = 0;
  size_t size = sizeof(value);
  size_t handles = 0;
  return base::channelRead(channel, &value, &size, nullptr, &handles);
}

uint32_t signalsOf(Handle object) {
  uint32_t value = ~0u;
  if (base::objectSignals(object, &value) != SystemCallError::kSuccess) {
    return ~0u;
  }
  return value;
}

// A channel end's kSignalReady follows its queue, and a level binding's packets count the queue.
int checkChannelLevel(ChannelHandle reading, ChannelHandle writing, PortHandle port) {
  int failures = 0;

  if (signalsOf(reading) & (kSignalReady | kSignalPeerClosed)) {
    failures += report("a new channel end was ready or closed");
  }

  failures += expect(writeByte(writing, 'a'), SystemCallError::kSuccess, "writing a message");
  failures += expect(writeByte(writing, 'b'), SystemCallError::kSuccess, "writing another");
  if (!(signalsOf(reading) & kSignalReady)) {
    failures += report("a channel with messages was not ready");
  }

  failures += expect(base::objectWaitAsync(reading, port, 1, kSignalReady, 0),
                     SystemCallError::kSuccess, "binding a channel's readable signal");
  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("a level binding on a ready channel did not report at once");
  } else if ((packet.signal.trigger != kSignalReady) || !(packet.signal.observed & kSignalReady) ||
             (packet.signal.count != 2)) {
    failures += report("a channel's packet did not name readable with two messages");
  }

  failures += expect(readByte(reading), SystemCallError::kSuccess, "reading a message");
  failures += expect(readByte(reading), SystemCallError::kSuccess, "reading the other");
  if (signalsOf(reading) & kSignalReady) {
    failures += report("an emptied channel stayed ready");
  }

  // At most the packet offered as the last one was taken, from before the reads.
  if (drain(port) > 1) {
    failures += report("an emptied channel kept reporting");
  }

  failures += expect(base::objectWaitCancel(reading, port, 1), SystemCallError::kSuccess,
                     "canceling the level binding");
  return failures;
}

// An edge binding reports a rise, not a level: not when bound to a ready channel, not again while
// the channel stays ready, and again once it has been drained and refilled.
int checkChannelEdge(ChannelHandle reading, ChannelHandle writing, PortHandle port) {
  int failures = 0;

  failures += expect(writeByte(writing, 'c'), SystemCallError::kSuccess, "writing before binding");
  failures += expect(base::objectWaitAsync(reading, port, 2, kSignalReady, kWaitEdge),
                     SystemCallError::kSuccess, "binding an edge");
  if (drain(port)) {
    failures += report("an edge binding reported a channel already ready");
  }

  // Still ready, so another message is no rise.
  failures += expect(writeByte(writing, 'd'), SystemCallError::kSuccess, "writing while ready");
  if (drain(port)) {
    failures += report("an edge binding reported while the channel stayed ready");
  }

  while (readByte(reading) == SystemCallError::kSuccess) {
  }

  failures += expect(writeByte(writing, 'e'), SystemCallError::kSuccess, "writing after draining");
  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("an edge binding missed a rise");
  } else if ((packet.key != 2) || (packet.signal.trigger != kSignalReady) ||
             (packet.signal.count != 1)) {
    failures += report("an edge packet named the wrong key, trigger or count");
  }

  // Taking the packet offers nothing more while the message is still queued.
  if (drain(port)) {
    failures += report("an edge binding reported again without a rise");
  }

  (void)readByte(reading);
  failures += expect(base::objectWaitCancel(reading, port, 2), SystemCallError::kSuccess,
                     "canceling the edge binding");
  return failures;
}

// A closed peer is a signal of its own, raised beside readable while messages remain, and messages
// can still be read before the end reports the closure.
int checkPeerClosed(PortHandle port) {
  int failures = 0;

  ChannelHandle reading;
  ChannelHandle writing;
  if (base::channelCreate(&reading, &writing) != SystemCallError::kSuccess) {
    return report("a channel for the peer-closed check could not be made");
  }

  failures += expect(base::objectWaitAsync(reading, port, 3, kSignalPeerClosed, kWaitOnce),
                     SystemCallError::kSuccess, "binding for the peer closing");
  failures += expect(writeByte(writing, 'f'), SystemCallError::kSuccess, "writing before closing");
  if (drain(port)) {
    failures += report("a message was reported to a peer-closed binding");
  }

  base::handleClose(writing);

  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("the peer closing was not reported");
  } else if ((packet.signal.trigger != kSignalPeerClosed) ||
             (packet.signal.observed != (kSignalReady | kSignalPeerClosed))) {
    failures += report("the peer-closed packet did not show both signals");
  }

  // One-shot: the closure stays set, but the binding has finished.
  if (drain(port)) {
    failures += report("a one-shot binding reported twice");
  }

  failures += expect(readByte(reading), SystemCallError::kSuccess, "reading what was left");
  if (signalsOf(reading) != kSignalPeerClosed) {
    failures += report("a drained end of a closed channel did not show only the closure");
  }
  failures +=
      expect(readByte(reading), SystemCallError::kPeerClosed, "reading a drained, closed end");

  base::handleClose(reading);
  drain(port);
  return failures;
}

// Another thread closing a handle while objectWaitAsync binds through it. The call either fails
// with kBadFile or succeeds and is canceled by the close, and a failed call delivers nothing for
// its key, since callers such as the executor free what the key names when told the call failed.
// The channel end is ready throughout, so a level binding reports the moment its object registers
// it.
int checkCloseWhileBinding() {
  // Enough for closes to land at every point in the call many times over.
  constexpr uintptr_t kAttempts = 4000;

  PortHandle port;
  ChannelHandle reading;
  ChannelHandle writing;
  if ((base::portCreate(&port) != SystemCallError::kSuccess) ||
      (base::channelCreate(&reading, &writing) != SystemCallError::kSuccess)) {
    return report("a port and channel for the closing race could not be made");
  }

  int failures =
      expect(writeByte(writing, 'h'), SystemCallError::kSuccess, "writing before the closing race");

  // The duplicate being bound, until the closer has closed it.
  std::atomic<uint64_t> published{0};
  std::atomic<bool> finished{false};
  std::thread closer([&] {
    // Waits a different time before each close, so closes land before, inside and after the call.
    // Closing at once lands inside it almost every time, before the handle records the binding.
    uint32_t round = 0;
    while (!finished.load(std::memory_order_acquire)) {
      if (auto value = published.load(std::memory_order_acquire)) {
        for (uint32_t spin = (round++ % 64) * 32; spin && !finished.load(std::memory_order_relaxed);
             --spin) {
        }
        base::handleClose(Handle(value));
        published.store(0, std::memory_order_release);
      }
    }
  });

  int strays = 0;
  int uncanceled = 0;
  for (uintptr_t key = 1; key <= kAttempts; ++key) {
    ChannelHandle duplicate;
    if (base::handleDuplicate(reading, kSameRights, &duplicate) != SystemCallError::kSuccess) {
      failures += report("the end for the closing race could not be duplicated");
      break;
    }

    published.store(static_cast<uint64_t>(duplicate), std::memory_order_release);
    auto bound = base::objectWaitAsync(duplicate, port, key, kSignalReady, 0);
    while (published.load(std::memory_order_acquire)) {
    }

    // Both calls have returned, and each queues what it sends before returning.
    int packets = 0;
    bool canceled = false;
    PortPacket packet{};
    while (take(port, packet, 0) == SystemCallError::kSuccess) {
      if (packet.key != key) {
        failures += report("a packet arrived for an earlier attempt in the closing race");
      }
      ++packets;
      canceled = packet.status == static_cast<int32_t>(SystemCallError::kCanceled);
    }

    if (bound == SystemCallError::kBadFile) {
      strays += packets ? 1 : 0;
    } else if (bound == SystemCallError::kSuccess) {
      uncanceled += canceled ? 0 : 1;
    } else {
      failures += expect(bound, SystemCallError::kSuccess, "binding during the closing race");
      break;
    }
  }

  finished.store(true, std::memory_order_release);
  closer.join();

  if (strays) {
    base::logError("Signals: %d of %zu bindings failed against a close and still delivered.",
                   strays, static_cast<size_t>(kAttempts));
    ++failures;
  }
  if (uncanceled) {
    base::logError("Signals: %d of %zu bindings succeeded against a close and were not canceled.",
                   uncanceled, static_cast<size_t>(kAttempts));
    ++failures;
  }

  base::handleClose(reading);
  base::handleClose(writing);
  drain(port);
  base::handleClose(port);
  return failures;
}

// A writer of a full channel waits for kSignalWritable, which comes back when the reader makes room
// and goes for good when the reader closes.
int checkWritable(PortHandle port) {
  int failures = 0;

  ChannelHandle reading;
  ChannelHandle writing;
  if (base::channelCreate(&reading, &writing) != SystemCallError::kSuccess) {
    return report("a channel for the writable check could not be made");
  }

  if (!(signalsOf(writing) & kSignalWritable)) {
    failures += report("a new channel end was not writable");
  }

  // Fill it with empty messages until the message limit refuses one.
  int written = 0;
  SystemCallError status;
  while ((status = base::channelWrite(writing, nullptr, 0, nullptr, 0)) ==
         SystemCallError::kSuccess) {
    if (++written > 100000) {
      break;
    }
  }
  failures += expect(status, SystemCallError::kNotReady, "writing to a full channel");
  if (signalsOf(writing) & kSignalWritable) {
    failures += report("a full channel stayed writable");
  }

  failures += expect(base::objectWaitAsync(writing, port, 9, kSignalWritable, 0),
                     SystemCallError::kSuccess, "binding for room");
  if (drain(port)) {
    failures += report("a full channel reported room");
  }

  // One read makes room for one message, and the writer hears of it.
  char unused = 0;
  size_t size = 0;
  size_t handles = 0;
  failures += expect(base::channelRead(reading, &unused, &size, nullptr, &handles),
                     SystemCallError::kSuccess, "reading from the full channel");
  PortPacket packet{};
  if (take(port, packet, 0) != SystemCallError::kSuccess) {
    failures += report("making room was not reported to the writer");
  } else if ((packet.key != 9) || (packet.signal.trigger != kSignalWritable)) {
    failures += report("the room packet named the wrong key or signal");
  }
  failures += expect(base::channelWrite(writing, nullptr, 0, nullptr, 0), SystemCallError::kSuccess,
                     "writing into the room made");
  if (signalsOf(writing) & kSignalWritable) {
    failures += report("filling the room left the channel writable");
  }

  // The level binding was offered again as its packet was taken, while the room was still there,
  // so one more packet may be queued.
  (void)base::objectWaitCancel(writing, port, 9);
  drain(port);

  // The reader going away ends writing for good.
  base::handleClose(reading);
  if (signalsOf(writing) != kSignalPeerClosed) {
    failures += report("a channel whose reader closed was writable or not closed");
  }
  failures += expect(base::channelWrite(writing, nullptr, 0, nullptr, 0),
                     SystemCallError::kPeerClosed, "writing to a closed peer");

  base::handleClose(writing);
  return failures;
}

// A timer's kSignalReady under each kind of binding. One-shot reports one deadline. Edge reports
// every deadline through one binding, since arming clears the signal and expiry raises it. Level
// reports for as long as the timer stays signalled.
int checkTimerModes() {
  int failures = 0;

  TimerHandle timer;
  PortHandle once;
  PortHandle edge;
  PortHandle level;
  if ((base::timerCreate(&timer) != SystemCallError::kSuccess) ||
      (base::portCreate(&once) != SystemCallError::kSuccess) ||
      (base::portCreate(&edge) != SystemCallError::kSuccess) ||
      (base::portCreate(&level) != SystemCallError::kSuccess)) {
    return report("a timer and ports for the mode check could not be made");
  }

  failures += expect(base::objectWaitAsync(timer, once, 4, kSignalReady, kWaitOnce),
                     SystemCallError::kSuccess, "binding a timer once");
  failures += expect(base::objectWaitAsync(timer, edge, 5, kSignalReady, kWaitEdge),
                     SystemCallError::kSuccess, "binding a timer's edge");

  int edges = 0;
  for (int round = 0; round < 2; ++round) {
    failures += expect(base::timerSet(timer,
                                      desktop::base::systemDeadline(desktop::base::deadlineAfter(
                                          std::chrono::microseconds(2000))),
                                      0),
                       SystemCallError::kSuccess, "arming the timer");
    PortPacket packet{};
    if (take(edge, packet, 2000000) == SystemCallError::kSuccess) {
      ++edges;
      if (packet.signal.trigger != kSignalReady) {
        failures += report("a timer's edge packet did not name its signal");
      }
    }
  }

  if (edges != 2) {
    base::logError("Signals: an edge binding saw %d of 2 deadlines.", edges);
    ++failures;
  }

  auto onceCount = drain(once);
  if (onceCount != 1) {
    base::logError("Signals: a one-shot binding reported %d times for 2 deadlines.", onceCount);
    ++failures;
  }

  if (!(signalsOf(timer) & kSignalReady)) {
    failures += report("an expired timer was not signalled");
  }

  // Signalled and staying so, so a level binding reports as each packet is taken.
  failures += expect(base::objectWaitAsync(timer, level, 6, kSignalReady, 0),
                     SystemCallError::kSuccess, "binding a timer's level");
  if (drain(level) < 2) {
    failures += report("a level binding on a signalled timer did not keep reporting");
  }
  failures += expect(base::objectWaitCancel(timer, level, 6), SystemCallError::kAlready,
                     "canceling a level binding with a packet queued");
  drain(level);

  base::handleClose(timer);
  drain(edge);
  base::handleClose(once);
  base::handleClose(edge);
  base::handleClose(level);
  return failures;
}

// Masks that name nothing the object can raise, and options that do not exist.
int checkRefusals(ChannelHandle reading, PortHandle port) {
  int failures = 0;

  failures += expect(base::objectWaitAsync(reading, port, 7, 0, 0), SystemCallError::kInvalid,
                     "binding a channel to nothing");
  failures += expect(base::objectWaitAsync(reading, port, 7, kSignalPressureWarning, 0),
                     SystemCallError::kInvalid, "binding a channel to a pressure level");
  failures += expect(base::objectWaitAsync(port, port, 7, kSignalPeerClosed, 0),
                     SystemCallError::kInvalid, "binding a port to a closed peer");
  failures += expect(base::objectWaitAsync(reading, port, 7, kSignalReady, 1u << 9),
                     SystemCallError::kInvalid, "binding with an unknown option");

  // Bits the object cannot raise are ignored beside one it can. The channel is empty, so the
  // binding has not reported when it is canceled.
  failures +=
      expect(base::objectWaitAsync(reading, port, 8, kSignalReady | kSignalPressureWarning, 0),
             SystemCallError::kSuccess, "binding a channel with a wider mask");
  failures += expect(base::objectWaitCancel(reading, port, 8), SystemCallError::kSuccess,
                     "canceling the wider binding");

  uint32_t value = 0;
  failures += expect(base::objectSignals(kCurrentThread, &value), SystemCallError::kInvalid,
                     "reading the signals of a reserved handle");
  return failures;
}
} // namespace

int testSignals() {
  PortHandle port;
  ChannelHandle reading;
  ChannelHandle writing;
  if ((base::portCreate(&port) != SystemCallError::kSuccess) ||
      (base::channelCreate(&reading, &writing) != SystemCallError::kSuccess)) {
    return report("a port and channel could not be made");
  }

  int failures = checkChannelLevel(reading, writing, port);
  failures += checkChannelEdge(reading, writing, port);
  failures += checkPeerClosed(port);
  failures += checkCloseWhileBinding();
  failures += checkWritable(port);
  failures += checkTimerModes();
  failures += checkRefusals(reading, port);

  base::handleClose(reading);
  base::handleClose(writing);
  drain(port);
  base::handleClose(port);
  return failures;
}
} // namespace desktop
