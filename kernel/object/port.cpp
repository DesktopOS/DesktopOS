/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Port object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <kernel/port.h>
#include <utility>

namespace desktop::kernel {

Port::Port(std::vector<PortPacket> packets)
    : Object(Kind::kCounting), packets_(std::move(packets)), head_(0), count_(0), nextQueue_(0) {}

Port::~Port() {
  // Nothing is done for ready_, and it is never non-empty here: a watcher that fired holds this
  // port, so a packet nobody reads keeps the two alive in a cycle rather than reaching this. That
  // cycle is what a process torn down with its loop stopped leaves behind -- a watcher and a port
  // apiece -- and it is a leak of two small objects and nothing else, because cancelling a binding
  // is what lets go of the object it watched.
  //
  // Pager requests do not hold the port after they have been queued, so the last port handle can
  // disappear with unread requests still here. Give back the queue's references before the
  // intrusive list checks that it is empty.
  while (!pagerReady_.empty()) {
    auto &request = pagerReady_.front();
    pagerReady_.pop_front();
    request.close();
  }
}

// No cap on the count. What bounds the ring is the check send makes against kMaxPackets while it
// holds the queue lock, and the packets bindings produce are not in the ring at all -- so a cap of
// the ring's size here is one the watchers of a busy port would run a signal straight past.
void Port::announce() { signal(1); }

PortRef Port::create() {
  // Built before the object is, because the constructor must not be able to throw. It is also the
  // only thing here that can, so a request that runs the kernel out of memory has created nothing
  // by the time it says so.
  std::vector<PortPacket> packets(kMaxPackets);

  return (new Port(std::move(packets)))->makeShared<Port>();
}

void Port::post(Observer &observer, Object::Notifications &pending) {
  {
    Spinlock::Region lock(packetsLock_);
    observer.reference();
    ready_.push_back(observer);
  }

  // Outside the lock, and after the watcher is in the queue, for the reason send announces outside
  // its own: a waiter woken by this claims one signal and takes one packet, so the claim can never
  // run ahead of what is there.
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

  // One claim came from the wait itself, and the rest are whatever else is already there. Asking
  // for them together is the whole of what a batch saves: the signal is one lock, not one per
  // packet, and a waiter with a queue in front of it pays for a single call.
  return 1 + static_cast<size_t>(claimSignals(static_cast<int>(max - 1)));
}

void Port::take(Delivery *deliveries, size_t number) {
  {
    Spinlock::Region lock(packetsLock_);

    for (size_t i = 0; i < number; ++i) {
      // Every claim stands for a packet queued before it was made, so there is one here for each.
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

        // The reference the queue held, taken without adding one.
        delivery.observer.reset(&observer, false);

        delivery.packet.key = observer.key;
        delivery.packet.type = PortPacket::Type::kSignal;
        delivery.packet.status = static_cast<int32_t>(observer.status);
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

void Port::rearm(Delivery *deliveries, size_t number) {
  for (size_t i = 0; i < number; ++i) {
    auto observer = std::move(deliveries[i].observer);
    if (!observer) {
      continue;
    }

    // Giving the claim back has to follow the unlink take did, so that whoever claims next finds a
    // hook nobody is holding. Offering the source again takes that source's lock, which is why
    // neither happens where the packets came off.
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

  // Outside the lock, and after the packet is in the queue. A waiter woken by this claims one
  // signal and takes one packet, so the claim can never run ahead of what was queued.
  announce();
  return true;
}
} // namespace desktop::kernel
