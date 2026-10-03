/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Event pairs
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/event.h>
#include <stdint.h>
#include <utility>

namespace desktop::base {

class EventRef;

// An owned event end.
using Event = Owned<EventRef>;

// One end of an event pair: 32 signal bits, watched through a port with a mask, that the peer end's
// holder sets to say shared state changed. See <base/system/event.h> for the contract, including
// the order that prevents lost wakeups.
class EventRef : public ObjectRef<EventTag, EventRef> {
public:
  using ObjectRef::ObjectRef;

  // Clears then sets bits on this end.
  void signal(uint32_t clear, uint32_t set) const { check(eventSignal(handle_, clear, set)); }

  // Clears then sets bits on the peer end. False rather than throwing if the peer is gone, which is
  // an ordinary outcome for whoever outlives the other side.
  bool signalPeer(uint32_t clear, uint32_t set) const {
    auto error = eventSignalPeer(handle_, clear, set);
    if (error == SystemCallError::kNotFound) {
      return false;
    }

    check(error);
    return true;
  }

  // This end's bits.
  uint32_t read() const {
    uint32_t bits = 0;
    check(eventRead(handle_, &bits));
    return bits;
  }

  // Both ends of a new pair, each with every right.
  static std::pair<Event, Event> create() {
    EventHandle first;
    EventHandle second;
    check(eventCreate(&first, &second));

    return {Event(first), Event(second)};
  }
};
} // namespace desktop::base
