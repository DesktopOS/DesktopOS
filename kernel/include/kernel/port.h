/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Port object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/port.h>
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <kernel/lock.h>
#include <kernel/object.h>
#include <vector>

namespace desktop::kernel {

class Port;
typedef boost::intrusive_ptr<Port> PortRef;

// A queue of packets with a waiter on the end of it.
//
// Anyone holding a handle that carries kSend may put a packet in, and a thread holding one that
// carries kWait takes them out in the order they arrived, blocking while there are none. That is
// the whole of it: what a packet means is between the sender and the waiter, and the kernel carries
// the key without reading it.
//
// A handle is the only way to reach one, and it belongs to whoever holds a handle rather than to a
// process.
//
// The waiting is the object's own. A port is created kWaitableSync, so the signal count Object
// keeps is the count of packets waiting to be taken: send signals once per packet and Object wakes
// one waiter per signal, decrementing as it goes. The queue below is what those signals refer to.
class Port : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a port can only check a port's rights.
  using Rights = PortRights;

  static PortRef create();

  // Queues a packet, or returns false if the port is full. The bound is what stops a sender from
  // spending the kernel's memory on a waiter that has stopped keeping up, and false is an ordinary
  // answer rather than an exception because a full port is a state the sender can act on.
  //
  // This is where a kernel sender goes. What may be sent is decided by portSend, which accepts one
  // type of packet; nothing about a type is checked here.
  bool send(const PortPacket &packet);

  // Queues a watcher's packet, having been told it fired. It cannot fail and cannot allocate: the
  // packet is the watcher's own storage, made when the binding was, so what bounds the packets the
  // kernel produces is how many bindings there are rather than how big the ring below is. That ring
  // belongs to senders alone.
  //
  // The signal it raises goes into the caller's list rather than being delivered here, because
  // delivering it can fire this port's own watchers, and a chain of those is as long as user space
  // made it.
  void post(Observer &observer, Object::Notifications &pending);

  // Takes the packet at the head of the queue, waiting for one if there is none. The timeout is in
  // microseconds, with -1 waiting for as long as it takes and 0 taking a packet only if one is
  // already there. False when the timeout was reached, in which case nothing was taken.
  bool receive(PortPacket &packet, int64_t timeout = -1);

  // Puts a packet taken by receive back where the next waiter will find it, for a caller that could
  // not deliver what it took. It cannot fail: the queue keeps a slot back from senders for exactly
  // this, so a packet the kernel produced is never lost to a caller that could not accept it.
  void returnPacket(const PortPacket &packet);

private:
  // How many packets a sender may leave queued. Every port pays for all of them at creation, since
  // the ring below is sized once, so this is memory a port costs rather than a limit it reaches.
  static constexpr size_t kMaxPackets = 256;

  // One slot more than a sender may fill, kept back for returnPacket. Without it a packet handed
  // back would arrive at a queue that senders had filled in the meantime, with nowhere to go.
  static constexpr size_t kRingSize = kMaxPackets + 1;

  explicit Port(std::vector<PortPacket> packets);

  // The lock must not be held. Wakes one waiter, having been told a packet is there to be taken.
  void announce();

  // A ring sized at creation rather than a queue that grows, so that sending allocates nothing: a
  // kernel sender reaches send from places where it cannot afford to allocate or to have an
  // exception come back at it.
  std::vector<PortPacket> packets_;
  size_t head_;
  size_t count_;

  // Watchers that have fired, in the order they fired. The hook is the watcher's own, so queueing
  // one allocates nothing and cannot be refused.
  boost::intrusive::slist<Observer, boost::intrusive::base_hook<QueueHook>,
                          boost::intrusive::cache_last<true>>
      ready_;

  // Which of the two queues the next packet comes from. Alternating rather than preferring one,
  // because a port kept busy by its bindings would otherwise never look at what was sent to it, and
  // one kept busy by senders would hold every source it is watching at arm's length.
  bool preferReady_;

  // Its own lock rather than Object::lock_, for the reason AddressSpace and HandleTable each have
  // one: that lock is taken by Object::waitMultiple on arbitrary objects, and putting this queue
  // inside that set would order a port against every object in the system.
  //
  // It is never held across a signal, which is what keeps the two unnested: send fills a slot,
  // releases this, and only then tells the object a packet is there.
  Spinlock packetsLock_;
};
} // namespace desktop::kernel
