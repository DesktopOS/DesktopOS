/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupt support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

namespace desktop::kernel {

// Boost's empty intrusive list allocates nothing, but its constructor is not declared noexcept.
static boost::intrusive::slist<Isr> IsrList[16]; // NOLINT(bugprone-throwing-static-initialization)
Spinlock IsrListLock[16];
static_assert(countof(IsrList) == countof(IsrListLock));

IdtEntry::IdtEntry(enum Type type, InterruptHandler handler, int dpl, int ist) noexcept {
  memset(this, 0, sizeof(*this));

  if (type == IdtEntry::Type::kInterrupt) {
    this->type_ = 0xe;
  } else {
    this->type_ = 0xf;
  }

  auto address = reinterpret_cast<uintptr_t>(handler);
  offset_ = address;
  segment_ = 8;
  this->dpl_ = dpl;
  this->ist_ = ist;
  p_ = 1;
  offset2_ = address >> 16;
  offset3_ = address >> 32;
}

void installInterruptHandler(int irq, IsrFunction isr, void *context) {
  if ((irq >= countof(IsrList)) || !isr) {
    throw InvalidParameterException();
  }

  auto entry = new Isr();
  entry->context = context;
  entry->isr = isr;

  Lock::Region lock(IsrListLock[irq]);
  IsrList[irq].push_front(*entry);
}

// The trigger mode and polarity, into the redirection entry the MADT already programmed once at
// boot. The level is not a parameter here: a device vector is 0x30 through 0x3f and the task
// priority register's upper nibble is the protection level, so a device interrupt raises to
// kDevice whatever the caller would prefer.
void configureInterrupt(int irq, bool level, bool activeLow, Irql) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  writeIoApicIrq(irq, !activeLow, level ? IrqTriggerMode::kLevel : IrqTriggerMode::kEdge);
}

void maskInterrupt(int irq) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  maskIoApicIrq(irq, true);
}

void unmaskInterrupt(int irq) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  maskIoApicIrq(irq, false);
}

// Sixteen, which is what the hand written stubs in kernel.S cover. Growing past the legacy lines is
// what the phase that enumerates PCI has to do, and it is a vector allocator and more stubs rather
// than a larger number here.
unsigned interruptLineCount() { return countof(IsrList); }

void removeInterruptHandler(int irq, IsrFunction isr, void *context) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  Isr *removed = nullptr;
  {
    Lock::Region lock(IsrListLock[irq]);
    for (auto itr = IsrList[irq].begin(); itr != IsrList[irq].end(); ++itr) {
      if ((itr->isr == isr) && (itr->context == context)) {
        removed = &*itr;
        IsrList[irq].erase(itr);
        break;
      }
    }
  }

  // Outside the lock, which is held at the level the handler runs at: freeing memory there would
  // put the heap's lock underneath a device interrupt's.
  delete removed;
}

void isrDispatch(TrapFrame *frame, int vector) {
  auto irq = vector - kIrq0Vector;

  Lock::Region lock(IsrListLock[irq], Lock::Access::kShared);
  for (auto itr = IsrList[irq].cbegin(); itr != IsrList[irq].cend(); ++itr) {
    if (itr->isr(itr->context)) {
      DbgPrintf("IRQ %d handled", irq);
      return;
    }
  }

  DbgPrintf("IRQ %d unhandled", irq);
}
} // namespace desktop::kernel
