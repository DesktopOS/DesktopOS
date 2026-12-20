/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// IDT entry points. Each is a stub in arch/x86_64/kernel.S that builds a TrapFrame and calls into
// C++, so none can be called as a normal function.
namespace desktop::kernel {
// One handler registration on an interrupt line. Several may share a line; each is called in turn
// until one recognizes the interrupt.
//
// Named for what it holds rather than the line, since Interrupt is the kernel object programs hold
// handles to (see <kernel/interrupt.h>).
struct Isr : public boost::intrusive::slist_base_hook<> {
  void *context;
  IsrFunction isr;
};

// One entry stub per exception in arch/traps.inc, each named after the handler it calls.
#define TRAP(vector, handler, gate, ist, error, dpl) extern "C" void handler##Entry();
#include <arch/traps.inc>
#undef TRAP

// One entry stub per interrupt line, in order from kIrq0Vector. The stubs and this table are both
// generated in kernel.S, since they differ only in vector.
extern "C" const InterruptHandler InterruptLineStubs[kInterruptLineCount];

void dpcInterrupt();
void guestInterrupt();
void ipiInterrupt();
void nmiInterrupt();
void schedulerInterrupt();
void sleepInterrupt();
void spuriousInterrupt();
void systemCallEntry();
void timerInterrupt();

void capturePanicIpiState(TrapFrame *frame);
void systemCallHandler(TrapFrame *frame);

// The interrupt that stops a processor for a suspend; see arch/x86_64/sleep.cpp.
void sleepHandler(TrapFrame *frame);

// Runs every ipiCall another processor has asked this one for. The IPI's handler, and polled by a
// processor stopped for a suspend, which still has to answer them until every processor has
// stopped.
void serviceIpiCalls();

// The std::terminate handler (not an entry stub): reports the uncaught exception and panics.
void terminateHandler();

extern InterruptLineLock IsrListLock[kInterruptLineCount];
} // namespace desktop::kernel
