/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Port object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/object.h>

#include <internal/port.h>
#include <utility>

namespace desktop::kernel {

Port::Port(std::vector<PortPacket> packets)
    : Object("", InternalFlags::kWaitableSync), packets_(std::move(packets)), head_(0), count_(0) {
  initializationComplete();
}

void Port::announce() { signal(1, static_cast<int>(kRingSize)); }

PortRef Port::create() {
  // Built before the object is, because the constructor must not be able to throw. It is also the
  // only thing here that can, so a request that runs the kernel out of memory has created nothing
  // by the time it says so.
  std::vector<PortPacket> packets(kRingSize);

  return (new Port(std::move(packets)))->makeShared<Port>();
}

bool Port::receive(PortPacket &packet, int64_t timeout) {
  if (!wait(timeout)) {
    return false;
  }

  // A wait that was satisfied claimed a signal, and every signal stands for a packet that was
  // queued before it, so there is one here to take.
  Lock::Region lock(packetsLock_);
  assert(count_);

  packet = packets_[head_];
  head_ = (head_ + 1) % kRingSize;
  --count_;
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
