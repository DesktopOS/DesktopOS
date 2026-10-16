/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The exceptions this kernel handles
 *   Desktop Kernel Core Component
 **********************************************************/
// Included rather than compiled, and deliberately without an include guard: the file that includes
// it defines TRAP and gets one expansion per exception. kernel.S builds an entry stub from each,
// init.cpp installs the matching gate, and arch/exception.h declares the stubs, so a vector is
// described here and nowhere else.
//
//   vector   the number the processor raises it on
//   handler  the extern "C" function that reports it; its entry stub is named <handler>Entry
//   gate     kTrap leaves the interrupt flag as the faulting code had it, kInterrupt clears it
//   ist      an interrupt stack table entry to switch to, or 0 to stay on the current stack
//   error    1 when the processor pushes an error code, which the stub must then not push itself
//   dpl      the lowest privilege that may raise it with an int instruction: 3 lets ring three's int3
//            reach the breakpoint handler, where 0 turns it into a general protection exception
//
// Vector 2 is not here. The non-maskable interrupt raises the interrupt level by hand and is the
// one trap that arrives during a panic, so it has its own stub in kernel.S.

TRAP(0x00, divideErrorHandler, kTrap, 0, 0, 0)
TRAP(0x01, debugHandler, kTrap, 0, 0, 0)
TRAP(0x03, breakpointHandler, kTrap, 0, 0, 3)
TRAP(0x04, overflowHandler, kTrap, 0, 0, 0)
TRAP(0x05, boundRangeExceededHandler, kTrap, 0, 0, 0)
TRAP(0x06, invalidOpcodeHandler, kTrap, 0, 0, 0)
TRAP(0x07, deviceNotAvailableHandler, kTrap, 0, 0, 0)

// Its own stack, because the fault it reports is often that the current one cannot be pushed to.
TRAP(0x08, doubleFaultHandler, kInterrupt, 1, 1, 0)
TRAP(0x0a, invalidTssHandler, kTrap, 0, 1, 0)
TRAP(0x0b, segmentNotPresentHandler, kTrap, 0, 1, 0)
TRAP(0x0c, stackFaultHandler, kTrap, 0, 1, 0)
TRAP(0x0d, generalProtectionHandler, kTrap, 0, 1, 0)

// An interrupt gate, unlike its neighbours. The handler reads cr2, which the next fault on this
// processor overwrites, so nothing may run between the fault and that read.
TRAP(0x0e, pageFaultHandler, kInterrupt, 0, 1, 0)

TRAP(0x10, x87FpuFloatingPointErrorHandler, kTrap, 0, 0, 0)
TRAP(0x11, alignmentCheckHandler, kTrap, 0, 1, 0)
// Its own stack as well: a machine check says the hardware under the current one is unreliable.
TRAP(0x12, machineCheckHandler, kInterrupt, 1, 0, 0)
TRAP(0x13, simdFloatingPointExceptionHandler, kTrap, 0, 0, 0)
TRAP(0x14, virtualizationExceptionHandler, kTrap, 0, 0, 0)
