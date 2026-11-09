/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <kernel/object.h>
#include <kernel/pageset.h>
#include <kernel/spinlock.h>
#include <vector>

namespace desktop::kernel {

class Port;
typedef boost::intrusive_ptr<Port> PortRef;

// FIFO packet queue. Handles need kSend to enqueue and kWait to dequeue.
// Object's synchronous signal count tracks available packets and wakes one waiter
// per signal. Packet keys are opaque to the kernel.
class Port : public Object {
public:
  // Rights a handle to a port can carry. HandleTable::lookup reads the type from here.
  using Rights = PortRights;

  ObjectType type() const override { return ObjectType::kPort; }

  ~Port();

  static PortRef create();

  // Queues a packet, or returns false if the port is full. The limit keeps a sender from spending
  // kernel memory on a waiter that has fallen behind; a full port is a normal state the sender can
  // act on, so it is not an exception.
  //
  // Used by kernel senders. portSend restricts user senders to one packet type; nothing is checked
  // here.
  bool send(const PortPacket &packet);

  // Queues a fired watcher's packet. Cannot fail or allocate: the packet lives in the watcher,
  // allocated with the binding, so kernel packets are bounded by the number of bindings rather than
  // the ring below, which is only for senders.
  //
  // The resulting signal is added to the caller's list rather than delivered here, since delivering
  // it can fire this port's own watchers, and that chain can be arbitrarily long.
  void post(Observer &observer, Object::Notifications &pending);

  // Queues a pager request. Its storage belongs to the request, so it is not limited by the sender
  // ring and cannot fail after the fault has committed to waiting.
  void post(PagerRequest &request);

  // The most packets one call returns. Bounds an array of Delivery on a four-page kernel stack that
  // must also fit an unwinder's frames.
  static constexpr size_t kMaxBatch = 16;

  // An outgoing packet, and the binding it came from, if any. The binding is kept so it can be
  // rearmed once the packet has been delivered.
  struct Delivery {
    PortPacket packet;
    ObserverRef observer;
    PagerRequestRef pager;
  };

  // Claims up to max packets, waiting for the first. The timeout is in microseconds: -1 waits
  // indefinitely, 0 only claims what is already queued. Returns zero on timeout.
  //
  // Nothing is dequeued here. A claim reserves packets for this caller, so a caller that cannot
  // accept them can return the claim instead of having to requeue packets it already took.
  size_t claimPackets(size_t max, int64_t timeout);

  // Dequeues packets already claimed. Cannot fail or wait, since the claims guarantee they are
  // there.
  void take(Delivery *deliveries, size_t number);

  // Returns unused claims. Nothing was dequeued, so nothing needs putting back; this is why
  // claiming and taking are separate.
  void giveBack(size_t number);

  // Called once packets have actually reached the caller, so each binding among them can be
  // rearmed. No lock may be held, since this takes the sources' locks.
  void rearm(Delivery *deliveries, size_t number);

  // Counts the handles to the port. Once the last is gone nothing can read it again, so it drops
  // what is queued and queues no more watcher packets. A queued watcher holds its port, so an
  // unread packet would otherwise keep both alive, with the port's packet ring, after a program
  // stops reading, as a process does when it exits.
  void handleOpened(HandleRights rights) override;
  void handleClosed(HandleRights rights) override;

  // How many packets senders may leave queued. The ring is allocated at creation, so this is memory
  // every port costs rather than a limit it grows to, and what portCreate charges for.
  //
  // Binding packets are not in the ring (each lives in its binding), so this only limits one
  // process flooding another.
  static constexpr size_t kMaxPackets = 64;

private:
  explicit Port(std::vector<PortPacket> packets);

  // Wakes one waiter for a newly available packet. The lock must not be held.
  void announce();

  // A fixed ring rather than a growing queue, so sending never allocates: kernel senders call send
  // from places that cannot allocate or handle an exception.
  std::vector<PortPacket> packets_;
  size_t head_;
  size_t count_;

  // Fired watchers, in firing order. The hook belongs to the watcher, so queueing allocates nothing
  // and cannot fail.
  boost::intrusive::slist<Observer, boost::intrusive::base_hook<QueueHook>,
                          boost::intrusive::cache_last<true>>
      ready_;

  boost::intrusive::slist<PagerRequest, boost::intrusive::base_hook<QueueHook>,
                          boost::intrusive::cache_last<true>>
      pagerReady_;

  // Which of the three queues supplies the next packet. Rotating, so a port kept busy by one
  // producer does not starve the others.
  unsigned nextQueue_;

  // The handles to the port, and whether the last of them has gone. Under packetsLock_. A port made
  // without a handle, as the kernel's tests make them, is never unreadable.
  size_t handles_ = 0;
  bool unreadable_ = false;

  // Separate from Object::lock_, as in AddressSpace and HandleTable: Object::waitMultiple takes
  // that lock on arbitrary objects, and nesting this queue inside it would order ports against
  // every object.
  //
  // Never held across a signal, so the two never nest: send fills a slot, releases this, then
  // signals.
  Spinlock packetsLock_{"port packets"};
};
} // namespace desktop::kernel
