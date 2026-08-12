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
    : Object(InternalFlags::kWaitableSync), packets_(std::move(packets)), head_(0), count_(0),
      preferReady_(false) {}

// No cap on the count. What bounds the ring is the check send makes against kMaxPackets while it
// holds the queue lock, and the packets bindings produce are not in the ring at all -- so a cap of
// the ring's size here is one the watchers of a busy port would run a signal straight past.
void Port::announce() { signal(1); }

PortRef Port::create() {
  // Built before the object is, because the constructor must not be able to throw. It is also the
  // only thing here that can, so a request that runs the kernel out of memory has created nothing
  // by the time it says so.
  std::vector<PortPacket> packets(kRingSize);

  return (new Port(std::move(packets)))->makeShared<Port>();
}

void Port::post(Observer &observer, Object::Notifications &pending) {
  {
    Lock::Region lock(packetsLock_);
    observer.reference();
    ready_.push_back(observer);
  }

  // Outside the lock, and after the watcher is in the queue, for the reason send announces outside
  // its own: a waiter woken by this claims one signal and takes one packet, so the claim can never
  // run ahead of what is there.
  signal(1, INT_MAX, pending);
}

bool Port::receive(PortPacket &packet, int64_t timeout) {
  if (!wait(timeout)) {
    return false;
  }

  ObserverRef delivered;

  {
    // A wait that was satisfied claimed a signal, and every signal stands for one packet that was
    // queued before it, so there is one here to take from one queue or the other.
    Lock::Region lock(packetsLock_);
    assert(count_ || !ready_.empty());

    bool takeReady = !ready_.empty() && (!count_ || preferReady_);
    preferReady_ = !takeReady;

    if (takeReady) {
      auto &observer = ready_.front();
      ready_.pop_front();

      // The reference the queue held, taken without adding one.
      delivered.reset(&observer, false);

      packet = {};
      packet.key = observer.key;
      packet.type = PortPacket::Type::kSignal;
    } else {
      packet = packets_[head_];
      head_ = (head_ + 1) % kRingSize;
      --count_;
    }
  }

  if (delivered) {
    // Both outside the lock: giving the claim back has to follow the unlink above, so that whoever
    // claims next finds a hook nobody is holding, and offering the source again takes that source's
    // own lock.
    delivered->release();
    delivered->rearm();
  }

  return true;
}

void Port::returnPacket(const PortPacket &packet) {
  {
    Lock::Region lock(packetsLock_);

    // The slot senders are kept out of. Whoever is handing a packet back took one, so the queue was
    // not full when they did, and the reserved slot covers everything sent since.
    assert(count_ < kRingSize);

    head_ = (head_ + kRingSize - 1) % kRingSize;
    packets_[head_] = packet;
    ++count_;
  }

  announce();
}

bool Port::send(const PortPacket &packet) {
  {
    Lock::Region lock(packetsLock_);
    if (count_ >= kMaxPackets) {
      return false;
    }

    packets_[(head_ + count_) % kRingSize] = packet;
    ++count_;
  }

  // Outside the lock, and after the packet is in the queue. A waiter woken by this claims one
  // signal and takes one packet, so the claim can never run ahead of what was queued.
  announce();
  return true;
}
} // namespace desktop::kernel
