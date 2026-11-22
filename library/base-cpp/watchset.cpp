/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Watch sets in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "watchset.h"

#include <abi-bits/errno.h>
#include <base/handle.h>
#include <base/readiness.h>
#include <base/signal.h>
#include <base/system/object.h>
#include <base/system/port.h>

namespace desktop::files {
namespace {

// Packets taken per portWait. A wait asks for no more than it has room to report, so every packet
// it takes can become an event.
constexpr size_t kBatch = 32;

// What a set's own source is handed out with: enough to watch it and pass it on, not to take its
// packets or send it any.
constexpr PortRights kSourceRights =
    PortRights::kDuplicate | PortRights::kTransfer | PortRights::kObserve;

// The readiness bits a registration's events ask for.
uint32_t wantedBits(uint32_t events) {
  uint32_t bits = 0;
  if (events & (EPOLLIN | EPOLLRDNORM)) {
    bits |= base::kReadinessReadable;
  }
  if (events & (EPOLLOUT | EPOLLWRNORM)) {
    bits |= base::kReadinessWritable;
  }
  return bits;
}

// The events to report for readiness `bits` to a registration asking for `events`. EPOLLHUP is
// reported whether or not it was asked for, as Linux does. EPOLLRDHUP is the same hang-up, since a
// source does not report a half-closed stream apart from a closed one.
uint32_t eventsOf(uint32_t events, uint32_t bits) {
  uint32_t reported = 0;
  if (bits & base::kReadinessReadable) {
    reported |= events & (EPOLLIN | EPOLLRDNORM);
  }
  if (bits & base::kReadinessWritable) {
    reported |= events & (EPOLLOUT | EPOLLWRNORM);
  }
  if (bits & base::kReadinessHangup) {
    reported |= EPOLLHUP | (events & EPOLLRDHUP);
  }
  return reported;
}
} // namespace

int WatchSet::start() { return static_cast<int>(base::portCreate(&port_)); }

WatchSet::~WatchSet() {
  // The waiting threads' attention bindings, which would otherwise keep the port alive.
  attention_.release();

  // Closing a source ends its binding with a kCanceled packet, unless one is already queued.
  for (auto &[registration, entry] : entries_) {
    (void)base::handleClose(entry.source);
  }

  // A port closed with packets queued keeps itself and their bindings alive, so take them first.
  if (port_.isValid()) {
    PortPacket packets[kBatch];
    size_t taken = kBatch;
    while ((base::portWait(port_, packets, &taken, 0) == SystemCallError::kSuccess) && taken) {
      taken = kBatch;
    }
    (void)base::handleClose(port_);
  }
}

int WatchSet::source(Handle *into) {
  PortHandle duplicate;
  if (auto error = base::handleDuplicate(port_, kSourceRights, &duplicate);
      error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }

  *into = duplicate;
  return 0;
}

int WatchSet::add(int descriptor, const void *description, Handle source,
                  const epoll_event &event) {
  std::lock_guard held(lock_);
  auto [at, inserted] = entries_.try_emplace(Registration(descriptor, description));
  if (!inserted) {
    (void)base::handleClose(source);
    return EEXIST;
  }

  auto &entry = at->second;
  entry.source = source;
  entry.events = event.events;
  entry.data = event.data;
  if (auto error = arm(entry)) {
    (void)base::handleClose(source);
    entries_.erase(at);
    return error;
  }
  return 0;
}

int WatchSet::modify(int descriptor, const void *description, const epoll_event &event) {
  // Linux refuses EPOLLEXCLUSIVE here, since it only means something to a registration's first
  // waiter.
  if (event.events & EPOLLEXCLUSIVE) {
    return EINVAL;
  }

  std::lock_guard held(lock_);
  auto found = entries_.find(Registration(descriptor, description));
  if (found == entries_.end()) {
    return ENOENT;
  }

  // Bound afresh, so a source ready now reports whatever it reported before, as Linux checks a
  // modified registration's readiness again. This is what rearms an EPOLLONESHOT registration.
  auto &entry = found->second;
  unbind(entry);
  entry.events = event.events;
  entry.data = event.data;
  return arm(entry);
}

int WatchSet::remove(int descriptor, const void *description) {
  std::lock_guard held(lock_);
  auto found = entries_.find(Registration(descriptor, description));
  if (found == entries_.end()) {
    return ENOENT;
  }

  release(found->second);
  entries_.erase(found);
  return 0;
}

void WatchSet::forget(const void *description) {
  std::lock_guard held(lock_);
  for (auto at = entries_.begin(); at != entries_.end();) {
    if (at->first.second == description) {
      release(at->second);
      at = entries_.erase(at);
    } else {
      ++at;
    }
  }
}

int WatchSet::arm(Entry &entry) {
  if (entry.events & EPOLLONESHOT) {
    return bind(entry, Phase::kOneShot, kWaitOnce);
  }
  if (entry.events & EPOLLET) {
    return bind(entry, Phase::kPriming, kWaitOnce);
  }
  return bind(entry, Phase::kLevel, 0);
}

int WatchSet::bind(Entry &entry, Phase phase, uint32_t options) {
  auto key = nextKey_++;
  auto signals = base::readinessSignals(wantedBits(entry.events));
  entry.phase = phase;

  auto error = base::objectWaitAsync(entry.source, port_, key, signals, options);

  // Nothing the source can raise was asked for, such as EPOLLOUT on another set, whose only signal
  // is readable. Linux accepts that and never reports it, which is what no binding does.
  if (error == SystemCallError::kInvalid) {
    return 0;
  }
  if (error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }

  entry.key = key;
  bound_[key] = &entry;
  return 0;
}

void WatchSet::unbind(Entry &entry) {
  if (!entry.key) {
    return;
  }

  // kAlready means a packet is on its way, which then finds no registration under its key. A
  // one-shot binding that has reported is still on its source, and this removes it.
  (void)base::objectWaitCancel(entry.source, port_, entry.key);
  bound_.erase(entry.key);
  entry.key = 0;
}

void WatchSet::release(Entry &entry) {
  unbind(entry);
  (void)base::handleClose(entry.source);
  entry.source = Handle();
}

void WatchSet::deliver(uintptr_t key, uint64_t wait, epoll_event *events, int *count,
                       bool *repeated) {
  auto found = bound_.find(key);
  if (found == bound_.end()) {
    return;
  }
  auto &entry = *found->second;

  // The source was ready, or became ready, when the packet was queued. It may not be now: a level
  // binding is offered again as its packet is taken, and the program may have read since. Linux
  // reports only what is ready when it looks, so this looks too.
  if (entry.phase == Phase::kPriming) {
    // Ready since registration. Edges from here on, bound before looking so a rise between the two
    // is reported by one or the other.
    unbind(entry);
    (void)bind(entry, Phase::kEdge, kWaitEdge);
  }

  uint32_t signals = 0;
  if (base::objectSignals(entry.source, &signals) != SystemCallError::kSuccess) {
    return;
  }
  auto reported = eventsOf(entry.events, base::readinessOf(signals));

  if (entry.phase == Phase::kOneShot) {
    unbind(entry);
    if (!reported) {
      // Gone again before it could be reported, so wait for it again.
      (void)arm(entry);
      return;
    }
    entry.phase = Phase::kDisabled;
  }

  if (!reported) {
    return;
  }

  if (entry.reportedIn == wait) {
    events[entry.reportedAt].events |= reported;
    *repeated = true;
    return;
  }

  entry.reportedIn = wait;
  entry.reportedAt = *count;
  events[*count].events = reported;
  events[*count].data = entry.data;
  ++*count;
}

int WatchSet::wait(epoll_event *events, int capacity, uint64_t deadline, int *count) {
  if (capacity <= 0) {
    return EINVAL;
  }

  uint64_t serial = 0;
  {
    std::lock_guard held(lock_);
    serial = nextWait_++;
  }

  *count = 0;
  auto until = deadline;
  PortPacket packets[kBatch];

  // Bound on the set's own port, beside its registrations, so a caught attention event ends the
  // wait with EINTR as it ends any other blocking call. Threads waiting on one set share the port,
  // so a thread may take another's report, which wakes it just the same. The binding stays between
  // waits, which epoll_wait makes many of, rather than costing two system calls each.
  attention_.watch(port_);
  while (true) {
    auto room = static_cast<size_t>(capacity - *count);
    size_t taken = (room < kBatch) ? room : kBatch;
    auto error = base::portWait(port_, packets, &taken, until);
    if (error == SystemCallError::kTimedOut) {
      return 0;
    }
    if (error != SystemCallError::kSuccess) {
      return *count ? 0 : static_cast<int>(error);
    }

    bool repeated = false;
    bool interrupted = false;
    {
      std::lock_guard held(lock_);
      for (size_t index = 0; index < taken; ++index) {
        auto &packet = packets[index];
        if (packet.type != PortPacket::Type::kSignal) {
          continue;
        }
        if (base::AttentionWatch::reports(packet)) {
          attention_.reported(packet);
          interrupted = true;
          continue;
        }

        // A binding ended by something other than this set, which nothing does: the sources are
        // its own handles. Forget the key rather than look at a source that may be gone.
        if (packet.status != static_cast<int32_t>(SystemCallError::kSuccess)) {
          if (auto found = bound_.find(packet.key); found != bound_.end()) {
            found->second->key = 0;
            bound_.erase(found);
          }
          continue;
        }

        deliver(packet.key, serial, events, count, &repeated);
      }
    }

    // What was found is reported, and the attention event waits for the next blocking call.
    if (interrupted) {
      return *count ? 0 : EINTR;
    }

    // Full, or around to a registration already reported: a level binding goes back on the queue as
    // its packet is taken, so taking more would only find the same ones again.
    if ((*count == capacity) || repeated) {
      return 0;
    }

    // Once something is to be reported, take what else is queued without waiting for more. Until
    // then every packet was stale, and the wait goes on to the same deadline.
    if (*count) {
      until = 0;
    }
  }
}
} // namespace desktop::files
