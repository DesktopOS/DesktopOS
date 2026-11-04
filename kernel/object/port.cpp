/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Port object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <iterator>
#include <kernel/port.h>
#include <utility>

namespace desktop::kernel {

Port::Port(std::vector<PortPacket> packets)
    : Object(Wait::kCounting, kSignalReady), packets_(std::move(packets)), head_(0), count_(0),
      nextQueue_(0) {}

Port::~Port() {
  // ready_ needs no cleanup and is always empty here: a queued watcher holds this port, and the
  // queue is emptied when the last handle closes (see handleClosed).
  //
  // Pager requests do not hold the port once queued, so the last port handle can go with unread
  // requests still here. Drop the queue's references before the intrusive list checks that it is
  // empty.
  while (!pagerReady_.empty()) {
    auto &request = pagerReady_.front();
    pagerReady_.pop_front();
    request.close();
  }
}

// No cap on the count. The ring is bounded by send's check against kMaxPackets under the queue
// lock, and binding packets are not in the ring, so a cap at the ring's size would be exceeded by a
// busy port's watchers.
void Port::announce() { signal(1); }

PortRef Port::create() {
  // Built before the object because the constructor must not throw. This is the only allocation
  // that can, so running out of memory creates nothing.
  std::vector<PortPacket> packets(kMaxPackets);

  return (new Port(std::move(packets)))->makeShared<Port>();
}

void Port::post(Observer &observer, Object::Notifications &pending) {
  {
    Spinlock::Region lock(packetsLock_);

    // Nothing can read it, and queued it would keep the watcher and this port alive. The claim is
    // given back as a delivery would.
    if (unreadable_) {
      observer.release();
      return;
    }

    observer.reference();
    ready_.push_back(observer);
  }

  // Signal after the watcher is queued, as send does: a woken waiter claims one signal and takes
  // one packet, so claims never run ahead of packets.
  signal(1, INT_MAX, pending);
}

void Port::post(PagerRequest &request) {
  {
    Spinlock::Region lock(packetsLock_);
    request.reference();
    pagerReady_.push_back(request);
  }

  announce();
}

size_t Port::claimPackets(size_t max, int64_t timeout) {
  assert(max);

  if (!wait(timeout)) {
    return 0;
  }

  // One claim came from the wait; claim the rest of what is queued in one lock acquisition, which
  // is the point of batching.
  return 1 + static_cast<size_t>(claimSignals(static_cast<int>(max - 1)));
}

void Port::take(Delivery *deliveries, size_t number) {
  {
    Spinlock::Region lock(packetsLock_);

    for (size_t i = 0; i < number; ++i) {
      // Every claim corresponds to a packet queued before it, so there is one for each.
      assert(count_ || !ready_.empty() || !pagerReady_.empty());

      auto &delivery = deliveries[i];
      delivery.packet = {};
      delivery.observer.reset();
      delivery.pager.reset();

      unsigned selected = nextQueue_;
      for (unsigned checked = 0; checked < 3; ++checked) {
        selected = (nextQueue_ + checked) % 3;
        if (((selected == 0) && count_) || ((selected == 1) && !ready_.empty()) ||
            ((selected == 2) && !pagerReady_.empty())) {
          break;
        }
      }
      nextQueue_ = (selected + 1) % 3;

      if (selected == 1) {
        auto &observer = ready_.front();
        ready_.pop_front();

        // Adopt the queue's reference.
        delivery.observer.reset(&observer, false);

        delivery.packet.key = observer.key;
        delivery.packet.type = PortPacket::Type::kSignal;
        delivery.packet.status = static_cast<int32_t>(observer.status);
        delivery.packet.signal.trigger = observer.trigger;
        delivery.packet.signal.observed = observer.observed;
        delivery.packet.signal.count = observer.count;
      } else if (selected == 2) {
        auto &request = pagerReady_.front();
        pagerReady_.pop_front();
        delivery.pager.reset(&request, false);
        delivery.packet = request.packet();
      } else {
        delivery.packet = packets_[head_];
        head_ = (head_ + 1) % kMaxPackets;
        --count_;
      }
    }
  }
}

void Port::giveBack(size_t number) { signal(static_cast<int>(number)); }

void Port::handleOpened(HandleRights) {
  Spinlock::Region lock(packetsLock_);
  ++handles_;
}

void Port::handleClosed(HandleRights) {
  {
    Spinlock::Region lock(packetsLock_);
    if (--handles_) {
      return;
    }
    unreadable_ = true;
  }

  // Dropped through claims, as a reader takes them, since a thread that was already waiting on the
  // port when its last handle closed may claim some of them first. Small batches: this runs on
  // whatever stack closed the handle, such as a process's teardown.
  Delivery deliveries[4];
  while (auto claimed = claimPackets(std::size(deliveries), 0)) {
    take(deliveries, claimed);
    for (size_t i = 0; i < claimed; ++i) {
      if (deliveries[i].observer) {
        deliveries[i].observer->release();
      }
      deliveries[i] = {};
    }
  }
}

void Port::rearm(Delivery *deliveries, size_t number) {
  for (size_t i = 0; i < number; ++i) {
    auto observer = std::move(deliveries[i].observer);
    if (!observer) {
      continue;
    }

    // Releasing the claim must follow take's unlink, so the next claimer finds a free hook.
    // Rearming takes the source's lock, which is why neither happens where the packets were
    // dequeued.
    observer->release();
    observer->rearm();
  }
}

bool Port::send(const PortPacket &packet) {
  {
    Spinlock::Region lock(packetsLock_);
    if (count_ >= kMaxPackets) {
      return false;
    }

    packets_[(head_ + count_) % kMaxPackets] = packet;
    ++count_;
  }

  // After the packet is queued: a woken waiter claims one signal and takes one packet, so claims
  // never run ahead of packets.
  announce();
  return true;
}
} // namespace desktop::kernel
