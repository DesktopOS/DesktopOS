/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception and interrupt entry points
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/intrusive/slist.hpp>
#include <kernel/lock.h>
#include <kernel/processor.h>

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

void exception00();
void exception01();
void exception03();
void exception04();
void exception05();
void exception06();
void exception07();
void exception08();
void exception0a();
void exception0b();
void exception0c();
void exception0d();
void exception0e();
void exception10();
void exception11();
void exception12();
void exception13();
void exception14();
void interrupt20();
void interrupt30();
void interrupt31();
void interrupt32();
void interrupt33();
void interrupt34();
void interrupt35();
void interrupt36();
void interrupt37();
void interrupt38();
void interrupt39();
void interrupt3a();
void interrupt3b();
void interrupt3c();
void interrupt3d();
void interrupt3e();
void interrupt3f();
void interruptd0();
void interrupte0();
void invalidTssException();
void machineCheckException();
void nmiInterrupt();
void schedulerInterrupt();
void segmentNotPresent();
void simdFloatingPointException();
void spuriousInterrupt();
void systemCallEntry();
void systemCallHandler(TrapFrame *frame);
void terminateHandler();
void virtualizationException();
void x87FpuFloatingPointError();

extern Spinlock IsrListLock[16];
} // namespace desktop::kernel
