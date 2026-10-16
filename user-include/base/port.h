/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Ports
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/clock.h>
#include <base/object.h>
#include <base/system/port.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

class PortRef;

// An owned port. Closing it cancels every binding targeting it.
using Port = Owned<PortRef>;

// A packet queue, where a program waits for several things at once. <base/executor.h> is built on
// it; code waiting without coroutines uses it directly.
class PortRef : public ObjectRef<PortTag, PortRef> {
public:
  using ObjectRef::ObjectRef;

  // Queues a packet, whose type must be kUser (the others are the kernel's). Ports hold a bounded
  // number; sending to a full one throws NotReadyException rather than waiting.
  void send(const PortPacket &packet) const { check(portSend(handle_, &packet)); }

  // Waits for one packet until `deadline`; one already passed only takes what is queued. Throws
  // TimedOutException when the deadline passes.
  PortPacket wait(Deadline deadline = kForever) const {
    PortPacket packet{};
    size_t count = 1;
    check(portWait(handle_, &packet, &count, systemDeadline(deadline)));

    return packet;
  }

  // Waits for one packet, then takes whatever else is queued, up to `count`, and returns how many
  // were written. Batching saves a call per packet.
  size_t wait(PortPacket *packets, size_t count, Deadline deadline = kForever) const {
    check(portWait(handle_, packets, &count, systemDeadline(deadline)));

    return count;
  }

  // Like wait, but returns false once the deadline passes instead of throwing; the default only
  // takes what is queued. `count` is the array capacity on input and packets written on output;
  // zero on false.
  bool tryWait(PortPacket *packets, size_t *count, Deadline deadline = {}) const {
    auto error = portWait(handle_, packets, count, systemDeadline(deadline));
    if (error == SystemCallError::kTimedOut) {
      *count = 0;
      return false;
    }

    check(error);
    return true;
  }

  // A port with every right. handleDuplicate makes weaker ones: a server keeps this and gives each
  // client one with only kSend.
  static Port create() {
    PortHandle port;
    check(portCreate(&port));

    return Port(port);
  }
};
} // namespace desktop::base
