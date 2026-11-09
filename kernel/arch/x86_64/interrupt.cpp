/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Where wired lines end and message lines begin; the counts are in <arch/apic.h>, next to the
// vectors.
//
// Message lines are not wired: nothing routes or shares them, and there is no redirection entry to
// mask, which is why the two kinds behave differently below.
constexpr int kMessageLineBase = kWiredLineCount;

// Boost's empty intrusive list allocates nothing, but its constructor is not declared noexcept.
static boost::intrusive::slist<Isr>
    IsrList[kInterruptLineCount]; // NOLINT(bugprone-throwing-static-initialization)
InterruptLineLock IsrListLock[kInterruptLineCount];
static_assert(countof(IsrList) == countof(IsrListLock));

// Which message lines are allocated. A legacy line is claimed by number, but a message line has no
// number until one is allocated (the vector is its identity), so this allocates them.
constexpr int kMessageLineCount = countof(IsrList) - kMessageLineBase;

Spinlock MessageLineLock{"interrupt message lines"};
bool MessageLineTaken[kMessageLineCount];

bool isMessageLine(int irq) { return irq >= kMessageLineBase; }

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

  Spinlock::Region lock(IsrListLock[irq]);
  IsrList[irq].push_front(*entry);
}

// Programs trigger mode and polarity in the IOAPIC entry created at boot.
// The vector's upper nibble determines IRQL: 3 for wired lines, 4 or 5 for messages.
// The dispatcher takes this lock at the handler's IRQL, so the lock must match it.
void configureInterrupt(int irq, bool level, bool activeLow, Irql) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  // Safe to rebuild: nothing can hold it, since the interrupt has never been delivered.
  new (&IsrListLock[irq]) InterruptLineLock(irqlForVector(kIrq0Vector + irq));

  // Message lines have no redirection entry: the device writes the address and data directly to the
  // local APIC.
  if (isMessageLine(irq)) {
    return;
  }

  writeIoApicIrq(irq, !activeLow, level ? IrqTriggerMode::kLevel : IrqTriggerMode::kEdge);
}

// Message lines are unaffected by both of these, harmlessly. Masking exists because a
// level-triggered device keeps its line asserted until quieted, so an unmasked line would fire
// again as soon as end-of-interrupt is written. A message is a single write, and the device sends
// another only when it has something new; the interrupt object's count ensures a second message is
// not lost while the driver handles the first.
void maskInterrupt(int irq) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  if (!isMessageLine(irq)) {
    maskIoApicIrq(irq, true);
  }
}

void unmaskInterrupt(int irq) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  if (!isMessageLine(irq)) {
    maskIoApicIrq(irq, false);
  }
}

// Allocates an unwired line for a device that signals by writing a message.
bool allocateMessageInterrupt(uint32_t, unsigned &line) {
  Spinlock::Region lock(MessageLineLock);

  for (int i = 0; i < kMessageLineCount; ++i) {
    if (!MessageLineTaken[i]) {
      MessageLineTaken[i] = true;
      line = static_cast<unsigned>(kMessageLineBase + i);
      return true;
    }
  }

  return false;
}

void releaseMessageInterrupt(uint32_t, unsigned line) {
  if (!isMessageLine(static_cast<int>(line))) {
    return;
  }

  Spinlock::Region lock(MessageLineLock);
  MessageLineTaken[line - kMessageLineBase] = false;
}

// The address and data a device writes to raise this line.
//
// The address selects a processor and the data a vector; on this architecture that is all an MSI
// is, with no controller to program, no routing table, and nothing shared with other devices.
bool messageInterruptTarget(uint32_t, unsigned line, unsigned processor, uint64_t &address,
                            uint32_t &data) {
  if (!isMessageLine(static_cast<int>(line)) || (line >= countof(IsrList)) ||
      (processor >= processorCount())) {
    return false;
  }

  // Bits 19:12 are the destination, the processor's local APIC ID. Fixed delivery, edge-triggered,
  // physical destination mode: every other field is zero because the defaults are what is wanted.
  address = kLocalInterruptBase | (uint64_t{pcb(static_cast<int>(processor))->apicId} << 12);
  data = kIrq0Vector + line;
  return true;
}

// Number of wired and message interrupt slots supported by the vector table.
unsigned interruptLineCount() { return countof(IsrList); }

unsigned wiredInterruptLineCount() { return kMessageLineBase; }

void removeInterruptHandler(int irq, IsrFunction isr, void *context) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  Isr *removed = nullptr;
  {
    Spinlock::Region lock(IsrListLock[irq]);
    for (auto itr = IsrList[irq].begin(); itr != IsrList[irq].end(); ++itr) {
      if ((itr->isr == isr) && (itr->context == context)) {
        removed = &*itr;
        IsrList[irq].erase(itr);
        break;
      }
    }
  }

  // Outside the lock, which is held at the handler's level; freeing memory there would nest the
  // heap lock inside a device interrupt's.
  delete removed;
}

void isrDispatch(TrapFrame *frame, int vector) {
  auto irq = vector - kIrq0Vector;

  Spinlock::Region lock(IsrListLock[irq], Spinlock::Access::kShared);
  auto outer = currentPcb()->servicing;
  auto handled = false;
  for (auto itr = IsrList[irq].cbegin(); itr != IsrList[irq].cend() && !handled; ++itr) {
    currentPcb()->servicing = reinterpret_cast<const void *>(itr->isr);
    handled = itr->isr(itr->context);
  }
  currentPcb()->servicing = outer;

  if (!handled) {
    DbgPrintf("IRQ %d unhandled", irq);
  }
}
} // namespace desktop::kernel
