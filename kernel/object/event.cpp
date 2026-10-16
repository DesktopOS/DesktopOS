/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event pair object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"
#include <base/system/event.h>
#include <kernel/event.h>
#include <utility>

namespace desktop::kernel {

Event::Event(EventCoreRef core, unsigned index)
    : Object(Wait::kNone, kSignalPeerClosed | kSignalUser), core_(std::move(core)), index_(index) {
  Spinlock::Region lock(core_->lock);
  core_->ends[index_] = this;
}

Event::~Event() {
  // Signals under the core lock and delivers outside it, as ~Channel does.
  Object::Notifications pending;

  {
    Spinlock::Region lock(core_->lock);

    // Cleared first, so a peer changing this end's bits no longer finds it.
    core_->ends[index_] = nullptr;

    // Tell the peer, which may be waiting on nothing but this. Set rather than counted: the peer is
    // gone for good, and the bit stays set so a binding made later reports it too.
    if (auto *peer = core_->ends[index_ ^ 1]) {
      peer->changeSignals(0, kSignalPeerClosed, pending);
    }
  }

  pending.flush();
}

void Event::create(EventRef &end0, EventRef &end1) {
  // Created before either end, since neither constructor may fail once the other exists. This is
  // the only allocation here that can throw, so running out of memory creates nothing.
  auto core = std::make_shared<EventCore>();

  end0 = (new Event(core, 0))->makeShared<Event>();

  // If this allocation fails, unwinding releases the only reference to the first end, which clears
  // its slot and finds no peer to tell.
  end1 = (new Event(std::move(core), 1))->makeShared<Event>();
}

bool Event::changePeer(uint32_t clear, uint32_t set) {
  Object::Notifications pending;
  bool found = false;

  {
    Spinlock::Region lock(core_->lock);
    if (auto *peer = core_->ends[index_ ^ 1]) {
      peer->changeSignals(clear, set, pending);
      found = true;
    }
  }

  pending.flush();
  return found;
}
} // namespace desktop::kernel
