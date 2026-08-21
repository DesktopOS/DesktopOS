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
static boost::intrusive::slist<Interrupt>
    IsrList[16]; // NOLINT(bugprone-throwing-static-initialization)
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

  auto interrupt = new Interrupt();
  interrupt->context = context;
  interrupt->isr = isr;

  Lock::Region lock(IsrListLock[irq]);
  IsrList[irq].push_front(*interrupt);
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
