/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt dispatch
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/interrupt_controller.h>
#include <cassert>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <kernel/spinlock.h>

// The handlers of each interrupt and their dispatch, over whichever controller the board has. The
// counterpart of kernel/arch/x86_64/interrupt.cpp.

namespace desktop::kernel {
namespace {
struct InterruptLine {
  // Boost's empty intrusive list allocates nothing, but its constructor is not declared noexcept.
  boost::intrusive::slist<Isr> handlers; // NOLINT(bugprone-throwing-static-initialization)
  InterruptLineLock lock;

  // The level `lock` is built for.
  Irql level = Irql::kDispatch;
};

// Written once, before the first interrupt is enabled.
const InterruptController *Controller;
InterruptLine *Lines;
unsigned WiredLineCount;
unsigned LineCount;

// The board's message interrupt controller, set by whichever initialized. Null on a board with
// none, where message interrupts fail and wired interrupts still work.
const MessageInterruptController *MessageController;

InterruptLine &lineOf(int irq) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= LineCount)) {
    throw InvalidParameterException();
  }

  return Lines[irq];
}

// Whether the controller itself raises an interrupt, and so masks and routes it. A message
// interrupt beyond its lines is the message controller's, and has no mask: a message is a single
// write, so the driver's acknowledgement needs no unmask.
bool isControllers(int irq) { return static_cast<unsigned>(irq) < WiredLineCount; }
} // namespace

void installInterruptController(const InterruptController &controller, unsigned lines) {
  assert(!Controller);

  WiredLineCount = lines;
  LineCount = lines + kMessageInterruptCount;
  Lines = new InterruptLine[LineCount];
  Controller = &controller;
}

void installMessageInterruptController(const MessageInterruptController &controller) {
  MessageController = &controller;
}

physaddr_t messageInterruptDoorbell() {
  return MessageController ? MessageController->doorbell() : 0;
}

bool allocateMessageInterrupt(uint32_t requester, unsigned &line) {
  return MessageController && MessageController->allocate(requester, line);
}

void releaseMessageInterrupt(uint32_t requester, unsigned line) {
  if (MessageController) {
    MessageController->release(requester, line);
  }
}

bool messageInterruptTarget(uint32_t requester, unsigned line, unsigned processor,
                            uint64_t &address, uint32_t &data) {
  if (!MessageController || (processor >= processorCount())) {
    return false;
  }

  auto affinity = pcb(static_cast<int>(processor))->apicId;
  if (!MessageController->target(requester, line, affinity, address, data)) {
    return false;
  }

  // A message that arrives as a wired line is routed as one. enableInterrupt routed it to the
  // processor that claimed it.
  if ((line >= kSharedInterruptBase) && isControllers(static_cast<int>(line))) {
    Controller->route(line, affinity);
  }
  return true;
}

void initializeProcessorInterrupts() {
  Controller->initializeProcessor();

  // Unmask IRQs and FIQs, which stay so from here on but for a few instructions at a time: what
  // keeps an interrupt out is Irql, so there is only one switch to get right. The paths that really
  // need everything off (the end of a panic and the idle loop's wait) set it themselves.
  //
  // Processors start with all of DAIF masked, so without this nothing is ever delivered.
  asm volatile("msr daifclr, #3" ::: "memory");
}

void releaseInterrupts(Irql level, uint64_t &daif) { Controller->release(level, daif); }

void enableInterrupt(unsigned interrupt, Irql irql) {
  // The handler list is walked with the handler still on it (dispatchInterrupt calls the handler
  // inside the lock region), so the lock's level is the handler's level. Built here because this is
  // where the level becomes known; x86-64 can do it at startup because its vectors and levels share
  // one numbering.
  //
  // Rebuilt only for a new level, when the interrupt has never been delivered and nothing can hold
  // the lock. Each processor enables its own software and private interrupts, and by then another
  // may be running their handlers.
  auto &line = lineOf(static_cast<int>(interrupt));
  if (line.level != irql) {
    new (&line.lock) InterruptLineLock(irql);
    line.level = irql;
  }

  if (isControllers(static_cast<int>(interrupt))) {
    Controller->enable(interrupt, irql);
  }
}

void sendInterrupt(ProcessorControlBlock &target, unsigned interrupt) {
  Controller->send(target, interrupt);
}

void sendInterruptToOthers(unsigned interrupt) { Controller->sendOthers(interrupt); }

// No controller here has a notion of polarity, so an active-low description is recorded by the
// device table and ignored.
//
// Only wired lines are configured. Software interrupts have no trigger, private ones belong to
// processors rather than to devices a driver could be given, and a message is always an edge.
void configureInterrupt(int irq, bool level, bool, Irql irql) {
  (void)lineOf(irq);

  auto interrupt = static_cast<unsigned>(irq);
  if ((interrupt >= kSharedInterruptBase) && isControllers(irq)) {
    Controller->configure(interrupt, level);
  }

  enableInterrupt(interrupt, irql);
}

void maskInterrupt(int irq) {
  (void)lineOf(irq);
  if (isControllers(irq)) {
    Controller->mask(static_cast<unsigned>(irq));
  }
}

void unmaskInterrupt(int irq) {
  (void)lineOf(irq);
  if (isControllers(irq)) {
    Controller->unmask(static_cast<unsigned>(irq));
  }
}

unsigned interruptLineCount() { return LineCount; }

unsigned wiredInterruptLineCount() { return WiredLineCount; }

void setInterruptPending(unsigned interrupt) { Controller->setPending(interrupt); }

void removeInterruptHandler(int irq, IsrFunction isr, void *context) {
  auto &line = lineOf(irq);

  Isr *removed = nullptr;
  {
    Spinlock::Region lock(line.lock);
    for (auto itr = line.handlers.begin(); itr != line.handlers.end(); ++itr) {
      if ((itr->isr == isr) && (itr->context == context)) {
        removed = &*itr;
        line.handlers.erase(itr);
        break;
      }
    }
  }

  // Outside the lock, which is held at the handler's level; freeing memory there would nest the
  // heap lock inside a device interrupt's.
  delete removed;
}

void installInterruptHandler(int irq, IsrFunction isr, void *context) {
  auto &line = lineOf(irq);
  if (!isr) {
    throw InvalidParameterException();
  }

  auto entry = new Isr();
  entry->context = context;
  entry->isr = isr;

  Spinlock::Region lock(line.lock);
  line.handlers.push_front(*entry);
}

// Acknowledging an interrupt keeps equal and lower priorities out until it is ended. The hardware
// has already raised the level, so this only needs to tell the rest of the kernel.
uint64_t dispatchInterrupt(TrapFrame *frame, bool fast) {
  uint64_t reschedule = 0;

  // The controller learns of a level only now that something has arrived at it
  // (kernel/interrupt-levels.md).
  auto level = getIrql();
  if ((level >= Irql::kDevice) && !Controller->hold(*frame, level, fast)) {
    return 0;
  }

  // For the timer's sampling, the one handler that looks at what was interrupted. Restored on the
  // way out in case this interrupted another dispatch.
  auto &interrupted = currentPcb()->interruptedFrame;
  auto *outer = interrupted;
  interrupted = frame;

  for (;;) {
    uint64_t token;
    auto interrupt = Controller->acknowledge(fast, token);
    if (interrupt == kNoInterrupt) {
      interrupted = outer;
      return reschedule;
    }

    // The dispatch-level interrupts, which the mask does not hold: one arriving while this
    // processor is at kDispatch or above waits in the control block until the level drops below it
    // (kernel/interrupt-levels.md). The level here is still the interrupted code's, since IRQs do
    // not nest and the lock below has not been taken.
    if (((interrupt == kSchedulerInterrupt) || (interrupt == kDpcInterrupt)) &&
        (getIrql() >= Irql::kDispatch)) {
      deferDispatch((interrupt == kSchedulerInterrupt) ? kDeferredScheduler : kDeferredDpc);
      Controller->end(token);
      continue;
    }

    // The scheduler interrupt has no handler: it requests a stack switch, which happens on the way
    // out of the vector rather than inside a function.
    if (interrupt == kSchedulerInterrupt) {
      // Raised for the switch itself: Thread::selectThread takes the scheduler's dispatch-level
      // lock, and the scheduler must not be requested again until it is done, which the level
      // ensures by holding a second one. exceptionReturn restores the level from whichever
      // thread's frame it returns to.
      reschedule = 1;
      swapIrql(Irql::kDispatch);
      Controller->end(token);
      continue;
    }

    if (interrupt < LineCount) {
      auto &line = Lines[interrupt];

      // The lock raises to this interrupt's level and the handler runs inside it, so a handler
      // cannot take a lock the interrupted code already holds at a lower level.
      Spinlock::Region lock(line.lock, Spinlock::Access::kShared);

      bool handled = false;
      auto servicing = currentPcb()->servicing;
      for (auto itr = line.handlers.cbegin(); itr != line.handlers.cend(); ++itr) {
        currentPcb()->servicing = reinterpret_cast<const void *>(itr->isr);
        if (itr->isr(itr->context)) {
          handled = true;
          break;
        }
      }
      currentPcb()->servicing = servicing;

      if (!handled) {
        DbgPrintf("IRQ %u unhandled", interrupt);
      }
    } else {
      DbgPrintf("IRQ %u out of range", interrupt);
    }

    // Done even with no handler, since an interrupt left active masks everything at or below its
    // priority forever.
    Controller->end(token);
  }
}
} // namespace desktop::kernel
