/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Ports
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/port.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

class PortRef;

// A port this holds the last word on. Closing it cancels every binding made onto it.
using Port = Owned<PortRef>;

// A queue of packets, and where a program waits for several things at once. <base/executor.h> is
// one built on top of this; anything wanting to wait without coroutines uses it directly.
class PortRef : public ObjectRef<PortTag, PortRef> {
public:
  using ObjectRef::ObjectRef;

  // Queues a packet, whose type must be kUser -- the rest are the kernel's. A port holds a bounded
  // number, and sending to a full one is NotReadyException rather than a wait.
  void send(const PortPacket &packet) const { check(portSend(handle_, &packet)); }

  // Waits for one packet. The timeout is in microseconds; minus one waits for as long as it takes
  // and zero takes only what is already there. Reaching the timeout with nothing is
  // NotReadyException.
  PortPacket wait(int64_t timeout = -1) const {
    PortPacket packet{};
    size_t count = 1;
    check(portWait(handle_, &packet, &count, timeout));

    return packet;
  }

  // Waits for one packet and then takes whatever else is already there, up to `count`. Returns how
  // many were written, which is the answer to how many there were: paying for one call rather than
  // one call each is what this form is for.
  size_t wait(PortPacket *packets, size_t count, int64_t timeout = -1) const {
    check(portWait(handle_, packets, &count, timeout));

    return count;
  }

  // The same, answering rather than raising when the timeout is reached, which is what a caller
  // polling a port wants. `count` says how many the array holds on the way in and how many were
  // written on the way out; false leaves it zero.
  bool tryWait(PortPacket *packets, size_t *count, int64_t timeout = 0) const {
    auto error = portWait(handle_, packets, count, timeout);
    if (error == SystemCallError::kNotReady) {
      *count = 0;
      return false;
    }

    check(error);
    return true;
  }

  // A port carrying every right a port handle can. handleDuplicate is how a weaker one is made --
  // a server keeps this and hands each client one carrying kSend alone.
  static Port create() {
    PortHandle port;
    check(portCreate(&port));

    return Port(port);
  }
};
} // namespace desktop::base
