/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupt system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Takes a device's interrupt line, which the handle is then the only way to reach.
//
// The number is the one the machine's controller uses, which is what <desktop/device_table.h>
// reports for a device -- a devicetree's number relative to its own range and an ACPI global system
// interrupt are both turned into it where they are read. `flags` are that header's kInterruptLevel
// and kInterruptActiveLow, and say how the line is signalled; the controller is programmed to
// match.
//
// The line is exclusive. kAlreadyExists when something already holds it, because two holders would
// each be masking and unmasking a line the other was in the middle of servicing, and there is no
// way to divide one line's arrivals between them. kInvalid is a number this machine's controller
// does not have.
//
// The object counts rather than latching, the way a channel's queued messages do: a waiter that
// drains its device is told once for however many arrived while it was working, and there is
// nothing to re-arm. objectWaitAsync is how a driver waits for one.
//
// The system handle must carry kCreateInterrupt. Taking a line is taking a piece of the machine
// away from everything else on it, which is not something a program does because it asked.
SystemCall SystemCallError interruptCreate(SystemHandle system, uint32_t number, uint32_t flags,
                                           InterruptHandle *interrupt);

// Says the device has been dealt with, which lets the line be raised again. The handle must carry
// kAck.
//
// A driver has to make this call, and has to make it after quieting the device rather than before.
// The line is masked from the moment the interrupt arrives -- end of interrupt is written on the
// way out of the vector whether anything handled it or not, so an unmasked line whose device is
// still asserting would be raised again immediately and forever.
//
// Acknowledging a line that is not masked is harmless: a driver woken by something else that looked
// at its device anyway is not an error.
// Takes a line for a device that raises its interrupt by writing a message rather than by holding a
// wire up, and says what it has to write and where.
//
// The caller programs the device with `address` and `data` -- into its MSI or MSI-X capability, for
// a PCI function. Nothing else can: those registers are the device's, and a kernel that wrote them
// would have to know what kind of device this is.
//
// There is no number to ask for and none comes back. A wired line is the board's and is claimed by
// its number; a message line has no identity until one is handed out, which is what this does.
//
// kNotImplemented on a machine that has none. The system handle must carry kCreateInterrupt.
SystemCall SystemCallError interruptCreateMessage(SystemHandle system, uint32_t requester,
                                                  InterruptHandle *interrupt, uint64_t *address,
                                                  uint32_t *data);

SystemCall SystemCallError interruptAck(InterruptHandle interrupt);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
