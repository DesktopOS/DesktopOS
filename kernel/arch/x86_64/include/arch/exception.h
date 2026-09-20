/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception and interrupt entry points
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/apic.h>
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

void interrupt40();
void interrupt41();
void interrupt42();
void interrupt43();
void interrupt44();
void interrupt45();
void interrupt46();
void interrupt47();
void interrupt48();
void interrupt49();
void interrupt4a();
void interrupt4b();
void interrupt4c();
void interrupt4d();
void interrupt4e();
void interrupt4f();
void interrupt50();
void interrupt51();
void interrupt52();
void interrupt53();
void interrupt54();
void interrupt55();
void interrupt56();
void interrupt57();
void interrupt58();
void interrupt59();
void interrupt5a();
void interrupt5b();
void interrupt5c();
void interrupt5d();
void interrupt5e();
void interrupt5f();
void interrupt60();
void interrupt61();
void interrupt62();
void interrupt63();
void interrupt64();
void interrupt65();
void interrupt66();
void interrupt67();
void interrupt68();
void interrupt69();
void interrupt6a();
void interrupt6b();
void interrupt6c();
void interrupt6d();
void interrupt6e();
void interrupt6f();
void interrupt70();
void interrupt71();
void interrupt72();
void interrupt73();
void interrupt74();
void interrupt75();
void interrupt76();
void interrupt77();
void interrupt78();
void interrupt79();
void interrupt7a();
void interrupt7b();
void interrupt7c();
void interrupt7d();
void interrupt7e();
void interrupt7f();
void interruptd0();
void interrupte0();
void invalidTssException();
void machineCheckException();
void nmiInterrupt();
#ifdef DBG
void capturePanicIpiState(TrapFrame *frame);
#endif
void schedulerInterrupt();
void segmentNotPresent();
void simdFloatingPointException();
void spuriousInterrupt();
void systemCallEntry();
void systemCallHandler(TrapFrame *frame);
void terminateHandler();
void virtualizationException();
void x87FpuFloatingPointError();

extern Spinlock IsrListLock[kInterruptLineCount];
} // namespace desktop::kernel
