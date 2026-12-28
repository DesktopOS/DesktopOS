/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <atomic>
#include <desktop/device_table.h>
#include <kernel/debug.h>
#include <kernel/interrupt.h>
#include <kernel/iommu.h>
#include <kernel/processor.h>
#include <memory>

namespace desktop::kernel {
namespace {

// What the kernel keeps for each line, which outlives every object that holds the line. That lets a
// handler already running when the last handle closed finish safely.
struct Line {
  // The line's holder, or null. A raw pointer because this is for lookup, not ownership; a
  // reference here would never be released, so the object would never be destroyed.
  //
  // Accessed only under OwnersLock, which the destructor also takes: a deferred call either sees
  // the object before the destructor clears this (and the destructor waits on the lock, so the
  // object is alive) or sees null and does nothing.
  Interrupt *owner = nullptr;

  // Arrivals not yet signalled, and the DPC that signals them. The DPC is created on first use and
  // never freed. Lines are bounded, so this costs little and leaves nothing in interrupt context
  // whose lifetime can be gotten wrong.
  std::atomic<unsigned> pending = 0;
  Dpc *deferred = nullptr;

  // When the first arrival since the last acknowledgement was taken, or zero.
  std::atomic<uint64_t> arrived = 0;
};

// One for each of interruptLineCount().
Line *Lines;
Spinlock OwnersLock{"interrupt owners"};
} // namespace

void boot::initializeInterruptObjects() { Lines = new Line[interruptLineCount()]; }

Interrupt::Interrupt(unsigned number) : Object(Wait::kCounting, kSignalReady), number_(number) {}

// Masks the line; nothing else here can wait.
//
// The vector writes end of interrupt on the way out whether or not a handler ran, so a
// level-triggered device that has not been quieted would raise the line again immediately. The mask
// prevents that, and the driver's acknowledgement lifts it.
bool Interrupt::handler(void *context) {
  auto number = static_cast<unsigned>(reinterpret_cast<uintptr_t>(context));

  maskInterrupt(static_cast<int>(number));
  auto &line = Lines[number];
  line.pending.fetch_add(1, std::memory_order_relaxed);

  uint64_t none = 0;
  line.arrived.compare_exchange_strong(none, getMonotonicTicks(), std::memory_order_relaxed);

  line.deferred->queue();
  return true;
}

void Interrupt::deliver(void *context) {
  auto number = static_cast<unsigned>(reinterpret_cast<uintptr_t>(context));

  // Collected under the registry lock and delivered outside it. Delivery signals a port, taking its
  // lock, and no object's lock is held while another's is taken.
  Notifications notifications;
  {
    Spinlock::Region lock(OwnersLock);
    auto owner = Lines[number].owner;
    if (owner) {
      auto count = Lines[number].pending.exchange(0, std::memory_order_relaxed);
      if (count) {
        // Collect the notifications rather than delivering them here: delivery signals a port, and
        // no object's lock is held while another's is taken.
        owner->signal(static_cast<int>(count), INT_MAX, notifications);
      }
    }
  }

  notifications.flush();
}

InterruptRef Interrupt::createMessage(uint32_t requester, iommu::Translation *translation,
                                      unsigned processor, uint64_t &address, uint32_t &data) {
  unsigned number = 0;
  if (!allocateMessageInterrupt(requester, number)) {
    throw NotImplementedException();
  }

  InterruptRef object;
  try {
    object = claim(number, 0);
  } catch (...) {
    releaseMessageInterrupt(requester, number);
    throw;
  }

  // Targeted once claimed, since claiming enables the line, which on a GIC routes a shared
  // interrupt to the processor doing it. Dropping the object on failure releases the line.
  auto created = static_cast<Interrupt *>(object.get());
  created->message_ = true;
  created->messageRequester_ = requester;
  if (!messageInterruptTarget(requester, number, processor, address, data)) {
    throw NotImplementedException();
  }

  // The device is programmed with the entry, never the vector, so it raises nothing its table does
  // not hold.
  if (translation && translation->remapsInterrupts()) {
    created->remapEntry_ = translation->enterInterrupt(address, data);
    created->remapping_ = translation;
  }

  return object;
}

InterruptRef Interrupt::create(unsigned number, uint32_t flags) {
  // Wired lines only. Numbers beyond them are message vectors, which have no redirection entry or
  // mask, and allocateMessageInterrupt may give them to devices; claiming one by number could
  // silently give two holders the same line.
  if (number >= wiredInterruptLineCount()) {
    throw InvalidParameterException();
  }

  return claim(number, flags);
}

InterruptRef Interrupt::claim(unsigned number, uint32_t flags) {
  if (number >= interruptLineCount()) {
    throw InvalidParameterException();
  }

  // Allocate both before taking the lock, since heap allocation is not allowed under a spinlock. If
  // another holder installed the DPC first, this one is discarded; there is at most one per line
  // and it is never freed.
  auto object = (new Interrupt(number))->makeShared<Interrupt>();
  auto deferred = std::make_unique<Dpc>(deliver, reinterpret_cast<void *>(uintptr_t{number}));

  // Register, then install the handler, then enable the line. Nothing can arrive until the last
  // step, and by then the DPC can find the owner and the dispatcher has a handler to call.
  {
    Spinlock::Region lock(OwnersLock);
    auto &line = Lines[number];
    if (line.owner) {
      throw AlreadyExistsException();
    }

    if (!line.deferred) {
      line.deferred = deferred.release();
    }

    // Clear any arrival the previous holder never collected.
    line.pending.store(0, std::memory_order_relaxed);
    line.owner = object.get();
  }

  auto context = reinterpret_cast<void *>(uintptr_t{number});
  auto installed = false;

  try {
    installInterruptHandler(static_cast<int>(number), handler, context);
    installed = true;

    configureInterrupt(static_cast<int>(number), (flags & kInterruptLevel) != 0,
                       (flags & kInterruptActiveLow) != 0, Irql::kDevice);
  } catch (...) {
    // Undone here rather than in the destructor, which does nothing for an object that never
    // finished taking the line: it cannot distinguish this from an object that lost the race for a
    // line someone else holds, and must not remove that holder's handler.
    if (installed) {
      maskInterrupt(static_cast<int>(number));
      removeInterruptHandler(static_cast<int>(number), handler, context);
    }

    Spinlock::Region lock(OwnersLock);
    Lines[number].owner = nullptr;
    throw;
  }

  return object;
}

Interrupt::~Interrupt() {
  // An object that never took the line has nothing to release. create builds one before knowing
  // whether the line is free, so the loser of that race is destroyed here, and tearing down would
  // take the line from its actual holder.
  {
    Spinlock::Region lock(OwnersLock);
    if (Lines[number_].owner != this) {
      return;
    }
  }

  // Mask first so nothing new is delivered, then remove the handler. Removal takes the lock the
  // dispatcher holds while calling handlers, so it waits for any handler already running;
  // afterwards no handler for this line is running or can start.
  //
  // On the PC masking does nothing to a message line. A remapped message's entry is what stops its
  // device, and it goes, with the unit confirming, before the line can be given to another device.
  maskInterrupt(static_cast<int>(number_));
  if (remapping_) {
    remapping_->removeInterrupt(remapEntry_);
  }

  removeInterruptHandler(static_cast<int>(number_), handler,
                         reinterpret_cast<void *>(uintptr_t{number_}));

  if (message_) {
    releaseMessageInterrupt(messageRequester_, number_);
  }

  // A DPC queued by one of those handlers may still be pending. It reads the registry under this
  // lock, so clearing the slot tells it there is no one to signal.
  //
  // Nothing can have taken the line meanwhile: a create sees this object still in the slot and is
  // refused.
  Spinlock::Region lock(OwnersLock);
  Lines[number_].owner = nullptr;
}

uint64_t Interrupt::acknowledge() {
  // Taken before unmasking, so an arrival after it starts the next acknowledgement's time.
  auto arrived = Lines[number_].arrived.exchange(0, std::memory_order_relaxed);

  // An asynchronous observer does not consume the count, so leaving it would report the same
  // interrupt again as soon as the observer is rearmed, keeping the driver awake forever. Claiming
  // it discards arrivals the driver may not have seen yet, which is why a driver reads its device's
  // work only after acknowledging; see drivers/README.md.
  claimSignals(INT_MAX);
  unmaskInterrupt(static_cast<int>(number_));
  return arrived;
}
} // namespace desktop::kernel
