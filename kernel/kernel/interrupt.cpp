/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupt object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <atomic>
#include <desktop/device_table.h>
#include <kernel/debug.h>
#include <kernel/interrupt.h>
#include <kernel/processor.h>
#include <memory>

namespace desktop::kernel {
namespace {

// More lines than either controller has: sixteen on the PC and ninety-six on the virt board. A
// bound rather than the real count because everything below is a static table, and the real count
// is not known until the controller has been found.
constexpr unsigned kMaxLines = 384;

// Who holds each line, or null. Raw pointers rather than references, because the registry is what
// an object is found through and not what keeps it alive -- a reference here would be one nothing
// ever gives up, and the object would never be destroyed at all.
//
// Read and written only under the lock, which the destructor takes as well: a deferred call either
// sees the object before the destructor clears the slot, in which case the destructor is waiting on
// the lock and the object is alive, or it sees null and has nothing to do.
Interrupt *Owners[kMaxLines];
Spinlock OwnersLock;

// What an arrival is counted in, and what queues the work. Both are per line and static, so both
// outlive every object that ever holds that line. That is what makes it safe for a handler that was
// already running when the last handle closed to go on and finish.
//
// The deferred calls are made on first use and never freed. A line is a bounded resource and there
// are at most as many of these as the machine has lines, which is a cost worth paying to have
// nothing in interrupt context whose lifetime is anybody's to get wrong.
std::atomic<unsigned> Pending[kMaxLines];
Dpc *Deferred[kMaxLines];
} // namespace

Interrupt::Interrupt(unsigned number) : Object(Kind::kCounting, 0), number_(number) {}

// Masks the line and nothing else that could wait.
//
// End of interrupt is written by the vector on the way out whether a handler ran or not, so a level
// triggered device that nobody has quieted yet would raise the line again the instant this returns.
// The mask is what stops that, and the driver's acknowledgement is what lifts it.
bool Interrupt::handler(void *context) {
  auto number = static_cast<unsigned>(reinterpret_cast<uintptr_t>(context));

  maskInterrupt(static_cast<int>(number));
  Pending[number].fetch_add(1, std::memory_order_relaxed);
  Deferred[number]->queue();
  return true;
}

void Interrupt::deliver(void *context) {
  auto number = static_cast<unsigned>(reinterpret_cast<uintptr_t>(context));

  // Collected inside the registry lock and delivered outside it. A delivery signals a port, which
  // takes that port's lock, and no object's lock is ever held while another object's is taken.
  Notifications notifications;
  {
    Spinlock::Region lock(OwnersLock);
    auto owner = Owners[number];
    if (owner) {
      auto count = Pending[number].exchange(0, std::memory_order_relaxed);
      if (count) {
        // The form that takes the object's own lock and hands back what the signal produced,
        // rather than delivering it here: a delivery signals a port, and no object's lock is ever
        // held while another object's is taken.
        owner->signal(static_cast<int>(count), INT_MAX, notifications);
      }
    }
  }

  notifications.flush();
}

InterruptRef Interrupt::createMessage(uint32_t requester, uint64_t &address, uint32_t &data) {
  unsigned number = 0;
  if (!allocateMessageInterrupt(requester, number)) {
    throw NotImplementedException();
  }

  if (!messageInterruptTarget(requester, number, address, data)) {
    releaseMessageInterrupt(requester, number);
    throw NotImplementedException();
  }

  try {
    auto object = claim(number, 0);
    static_cast<Interrupt *>(object.get())->message_ = true;
    static_cast<Interrupt *>(object.get())->messageRequester_ = requester;
    return object;
  } catch (...) {
    releaseMessageInterrupt(requester, number);
    throw;
  }
}

InterruptRef Interrupt::create(unsigned number, uint32_t flags) {
  // The wired half only. A number past it names a message vector, which has no redirection entry to
  // configure and no mask to lift, and which allocateMessageInterrupt is free to hand to a device
  // that asks for one -- so claiming it by number would take a line two holders both believe is
  // theirs, silently, with the firmware description saying the first of them was right.
  if (number >= wiredInterruptLineCount()) {
    throw InvalidParameterException();
  }

  return claim(number, flags);
}

InterruptRef Interrupt::claim(unsigned number, uint32_t flags) {
  if ((number >= interruptLineCount()) || (number >= kMaxLines)) {
    throw InvalidParameterException();
  }

  // Both allocations before the lock is taken, because the lock is a spinlock and a spinlock is not
  // somewhere to be asking the heap for memory. The deferred call may turn out to be one somebody
  // else installed first, in which case this one is thrown away rather than raced over -- there is
  // at most one per line and it is never freed once installed.
  auto object = (new Interrupt(number))->makeShared<Interrupt>();
  auto deferred = std::make_unique<Dpc>(deliver, reinterpret_cast<void *>(uintptr_t{number}));

  // The registry before the handler, and the handler before the line is enabled. Nothing can arrive
  // until the last of those, and by then both of the things an arrival needs are in place: the
  // deferred call has somewhere to look, and the dispatcher has something to call.
  {
    Spinlock::Region lock(OwnersLock);
    if (Owners[number]) {
      throw AlreadyExistsException();
    }

    if (!Deferred[number]) {
      Deferred[number] = deferred.release();
    }

    // Whatever the last holder left behind. An arrival it never collected is not this holder's.
    Pending[number].store(0, std::memory_order_relaxed);
    Owners[number] = object.get();
  }

  auto context = reinterpret_cast<void *>(uintptr_t{number});
  auto installed = false;

  try {
    installInterruptHandler(static_cast<int>(number), handler, context);
    installed = true;

    configureInterrupt(static_cast<int>(number), (flags & kInterruptLevel) != 0,
                       (flags & kInterruptActiveLow) != 0, Irql::kDevice);
  } catch (...) {
    // Undone here rather than left to the destructor, which does nothing for an object that never
    // finished taking the line -- it cannot tell this apart from the object that lost a race for a
    // line somebody else holds, and must not tear down what that somebody else installed.
    if (installed) {
      maskInterrupt(static_cast<int>(number));
      removeInterruptHandler(static_cast<int>(number), handler, context);
    }

    Spinlock::Region lock(OwnersLock);
    Owners[number] = nullptr;
    throw;
  }

  return object;
}

Interrupt::~Interrupt() {
  // An object that never took the line has nothing to give back. create builds one before it can
  // know whether the line is free, so the one that loses that race is destroyed here having
  // installed nothing -- and tearing down on its way out would take the line away from whoever
  // actually holds it.
  {
    Spinlock::Region lock(OwnersLock);
    if (Owners[number_] != this) {
      return;
    }
  }

  // Masked first, so nothing new is delivered, and then the handler is taken off -- which waits for
  // any handler already running on this line, because removing one takes the same lock the
  // dispatcher holds while it calls them. After this returns, no handler for this line is running
  // or can start.
  maskInterrupt(static_cast<int>(number_));
  removeInterruptHandler(static_cast<int>(number_), handler,
                         reinterpret_cast<void *>(uintptr_t{number_}));

  if (message_) {
    releaseMessageInterrupt(messageRequester_, number_);
  }

  // A deferred call queued by one of those handlers may still be on its way. It reads the registry
  // under this lock, so clearing the slot here is what tells it there is nobody left to signal.
  //
  // Nothing can have taken the line in the meantime: a create for it sees this object still in the
  // slot and is refused, which is the answer it would have got a moment earlier anyway.
  Spinlock::Region lock(OwnersLock);
  Owners[number_] = nullptr;
}

void Interrupt::acknowledge() {
  // A driver handles everything its device has ready before it acknowledges, so every arrival
  // accumulated behind the notification it received is settled now. Leaving the count in place
  // would make an asynchronous observer re-report the same interrupt as soon as it was rearmed,
  // keeping the driver's executor awake forever without another arrival from the device.
  claimSignals(INT_MAX);
  unmaskInterrupt(static_cast<int>(number_));
}
} // namespace desktop::kernel
