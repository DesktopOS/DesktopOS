/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception and interrupt entry points
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/apic.h>
#include <arch/descriptor.h>
#include <boost/intrusive/slist.hpp>
#include <kernel/processor.h>
#include <kernel/spinlock.h>

// The entry points the IDT is filled with. Each is a stub in arch/x86_64/kernel.S that builds a
// TrapFrame and calls into C++, so none of them is callable as an ordinary function.
namespace desktop::kernel {
// One registration on an interrupt line. Several may share a line, and each is asked in turn until
// one says it recognised the interrupt.
//
// Named for what it holds rather than for the line, because Interrupt is the kernel object a
// program holds a handle to -- see <kernel/interrupt.h>.
struct Isr : public boost::intrusive::slist_base_hook<> {
  void *context;
  IsrFunction isr;
};

// One entry stub per exception in arch/traps.inc, each named after the handler it calls.
#define TRAP(vector, handler, gate, ist, error) extern "C" void handler##Entry();
#include <arch/traps.inc>
#undef TRAP

// One entry stub per interrupt line, in line order from kIrq0Vector. Both the stubs and this table
// of them are generated in kernel.S, because they differ only in the vector they carry.
extern "C" const InterruptHandler InterruptLineStubs[kInterruptLineCount];

void dpcInterrupt();
void ipiInterrupt();
void nmiInterrupt();
void schedulerInterrupt();
void spuriousInterrupt();
void systemCallEntry();
void timerInterrupt();

#ifdef DBG
void capturePanicIpiState(TrapFrame *frame);
#endif
void systemCallHandler(TrapFrame *frame);

// What std::terminate is set to, which is not an entry stub: it reports the exception that was not
// caught and panics.
void terminateHandler();

extern Spinlock IsrListLock[kInterruptLineCount];
} // namespace desktop::kernel
