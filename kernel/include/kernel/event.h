/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event pair object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <kernel/object.h>
#include <kernel/spinlock.h>
#include <memory>

namespace desktop::kernel {

class Event;
typedef boost::intrusive_ptr<Event> EventRef;

// State shared by a pair's two ends. The ends cannot reference each other, since reference counting
// cannot collect the cycle, so both reference this and it points back at them, as ChannelCore does.
struct EventCore {
  // Taken to reach an end through `ends`. The end's object lock nests inside it, since changing a
  // peer's bits takes that end's lock while holding this one. Nothing takes this while holding an
  // object lock.
  Spinlock lock{"event pair"};

  // Not references, which would recreate the cycle. Null once that end is destroyed. Only safe to
  // use under the lock and without taking a reference: an end whose last reference is gone is in
  // ~Event, blocked on this lock before touching anything, so its Object members stay intact while
  // the lock is held.
  class Event *ends[2] = {nullptr, nullptr};
};

typedef std::shared_ptr<EventCore> EventCoreRef;

// One end of an event pair: the user signal bits and kSignalPeerClosed, watched through ports. See
// common-include/base/system/event.h for the contract.
class Event : public Object {
public:
  using Rights = EventRights;

  ObjectType type() const override { return ObjectType::kEvent; }

  // Creates both ends, since neither is useful alone.
  static void create(EventRef &end0, EventRef &end1);

  ~Event();

  // Clears then sets user bits on this end.
  void change(uint32_t clear, uint32_t set) { changeSignals(clear, set); }

  // Changes the peer's bits. False if the peer is gone.
  bool changePeer(uint32_t clear, uint32_t set);

private:
  Event(EventCoreRef core, unsigned index);

  EventCoreRef core_;
  unsigned index_;
};
} // namespace desktop::kernel
