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

// How many lines this port has, which is how many stubs kernel.S carries: sixteen legacy lines at
// vectors 0x30 through 0x3f, and thirty-two more at 0x40 through 0x5f for the messages a PCI
// function sends. Growing it is adding stubs there, declarations in <arch/exception.h> and gates in
// init.cpp, in step.
//
// A message line is not wired to anything. Nothing routes it, nothing shares it, and there is no
// redirection entry to mask -- which is why the two halves of this file's line space behave
// differently below.
constexpr int kMessageLineBase = 16;

// Boost's empty intrusive list allocates nothing, but its constructor is not declared noexcept.
static boost::intrusive::slist<Isr> IsrList[48]; // NOLINT(bugprone-throwing-static-initialization)
Spinlock IsrListLock[48];
static_assert(countof(IsrList) == countof(IsrListLock));

// Which message lines are taken. A legacy line is claimed by whoever asks for that number, but a
// message line has no number of its own until one is handed out -- the vector *is* the identity, so
// this is what hands them out.
Spinlock MessageLineLock;
bool MessageLineTaken[countof(IsrList) -
                      kMessageLineBase]; // NOLINT(bugprone-throwing-static-initialization)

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

  Lock::Region lock(IsrListLock[irq]);
  IsrList[irq].push_front(*entry);
}

// The trigger mode and polarity, into the redirection entry the MADT already programmed once at
// boot. The level is not a parameter here: a device vector is 0x30 through 0x3f and the task
// priority register's upper nibble is the protection level, so a device interrupt raises to
// kDevice whatever the caller would prefer.
// The trigger mode and polarity, into the redirection entry the MADT already programmed once at
// boot, and the level this line's handler runs at.
//
// The level is not the caller's to choose. A vector's upper nibble is the task priority register's
// value while it is being serviced, so a line's level is decided by which vector it was given --
// three for the legacy lines, four and five for the messages. What this does with the caller's
// answer is refuse to pretend otherwise.
//
// The lock is built here rather than at startup for the reason the GIC port builds its own here:
// it is taken by the dispatcher with the handler still on it, so its level has to be the level the
// handler runs at. Raising to a lower level is a panic, and a lock left at dispatch level would be
// exactly that on the first interrupt this line ever delivered.
void configureInterrupt(int irq, bool level, bool activeLow, Irql) {
  if ((irq < 0) || (irq >= countof(IsrList))) {
    throw InvalidParameterException();
  }

  // Safe to rebuild: nothing can be holding it, because the interrupt it belongs to has never been
  // delivered.
  new (&IsrListLock[irq]) Spinlock(irqlForVector(kIrq0Vector + irq));

  // A message line has no redirection entry. Nothing routes it: the device writes the address and
  // the data straight into the local interrupt controller.
  if (isMessageLine(irq)) {
    return;
  }

  writeIoApicIrq(irq, !activeLow, level ? IrqTriggerMode::kLevel : IrqTriggerMode::kEdge);
}

// A message line is left alone by both of these, and losing nothing by it. Masking exists because a
// level triggered device goes on holding its line up until somebody quiets it, and an unmasked line
// would be raised again the instant end-of-interrupt is written. A message is not a line being held
// up: it is one write the device made, and it will make another when it has something else to say.
// So there is nothing to mask, and the count the interrupt object keeps is what does not lose the
// second message while the driver is still working on the first.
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

// One of the lines nothing is wired to, for a device that raises its interrupt by writing one.
bool allocateMessageInterrupt(unsigned &line) {
  Lock::Region lock(MessageLineLock);

  for (size_t i = 0; i < countof(MessageLineTaken); ++i) {
    if (!MessageLineTaken[i]) {
      MessageLineTaken[i] = true;
      line = static_cast<unsigned>(kMessageLineBase + i);
      return true;
    }
  }

  return false;
}

void releaseMessageInterrupt(unsigned line) {
  if (!isMessageLine(static_cast<int>(line))) {
    return;
  }

  Lock::Region lock(MessageLineLock);
  MessageLineTaken[line - kMessageLineBase] = false;
}

// What a device has to write, and where, to raise this line.
//
// The address names a processor and the data names a vector, which is the whole of what a message
// signalled interrupt is on this architecture: there is no controller in between to be programmed,
// no routing table to agree with, and nothing shared with any other device.
bool messageInterruptTarget(unsigned line, uint64_t &address, uint32_t &data) {
  if (!isMessageLine(static_cast<int>(line)) || (line >= countof(IsrList))) {
    return false;
  }

  // Bits 19:12 are the destination, which is the processor this was asked on. Fixed delivery, edge
  // triggered, physical destination mode: the rest of the address and data are zero because every
  // choice they offer is the default one.
  address = kLocalInterruptBase | (uint64_t{currentPcb()->apicId} << 12);
  data = kIrq0Vector + line;
  return true;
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
