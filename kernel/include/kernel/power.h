/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Stopping the machine
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>

namespace desktop {
struct SystemIdleWake;
}

namespace desktop::kernel {

// Board-specific power operations, implemented under kernel/machine.
//
// Neither returns on success. Returning means the machine has no such path, and the system call
// returns kNoCall: powering off a PC needs \_S5_ from the DSDT, which needs the AML interpreter in
// the Acpi service.
//
// Nothing here ends programs or flushes volumes; that sequence is described in services/power.md.
void machinePowerOff();
void machineReset();

// Records that the machine panicked, with what kind of panic it was and the processor it is about,
// somewhere a reset leaves alone, for the next boot to report, and on the PC writes the end of the
// log to firmware variables and then ends the panic (finishPanic in <kernel/processor.h>) without
// returning. Called by panic once it has stopped the other processors, so nothing else touches what
// it writes. `stopped` is false if one of them did not stop (stopOtherProcessors): the record says
// so, and the firmware, which could wait for that processor forever, is not called. Nothing on a
// machine with no such place. See kernel/watchdog.md#the-panic-record.
enum class PanicKind : uint8_t;
void machineRecordPanic(PanicKind kind, unsigned processor, bool stopped);

// Resets the machine as machineReset does, at the end of a panic: without stopping the hardware
// watchdog, whose lock a processor the panic stopped may hold. Returns if nothing here can reset
// this machine.
void machinePanicReset();

// The machine's hardware watchdog, which resets the machine unless petted. See kernel/watchdog.md.
//
// machineWatchdogStart arms it to reset the machine `seconds` after the last pet, and returns its
// name, or null if the machine has none it can use. `fired` says whether its reset ended the last
// boot. The others do nothing unless it is armed. Stopping is for a machine about to stop on
// purpose, which the watchdog could otherwise reset or turn back on.
const char *machineWatchdogStart(unsigned seconds, bool &fired);
void machineWatchdogPet();
void machineWatchdogStop();

// Suspends the machine to RAM and returns once it has woken, with kSuccess. The values are what the
// PM1 control registers are written with to enter the state, sleep type and enable bit included;
// the Acpi service computes them from \_S3_, which needs the interpreter. Returns kNoCall on a
// machine with no such registers, kBusy if a suspend is already in progress, kTimedOut if a
// processor would not stop, and kUnexpected if the register write did not stop the machine.
//
// Nothing here prepares devices or runs the firmware's _PTS and _WAK; that sequence is described in
// services/power.md.
SystemCallError machineSuspend(uint32_t pm1aControl, uint32_t pm1bControl);

// Stops every processor, saves what each needs to carry on, and calls `enter` on the boot processor
// with interrupts off and caches written back. `enter` returns only if the machine did not sleep;
// then the other processors carry on from where they stopped and this returns kUnexpected. On
// waking the firmware jumps to the trampoline at `boot::StartApCode` on the boot processor, which
// restores itself and starts the rest. Architecture-specific; see arch/x86_64/sleep.cpp.
SystemCallError suspendProcessors(void (*enter)(void *context), void *context);

// Suspends the machine to idle: stops every processor but the boot one, each in its deepest idle
// state, and returns once an interrupt reaches the boot processor, saying in `wake` which and how
// long the machine slept. Every wired line but `wakeLines` is masked meanwhile; message interrupts
// cannot be, but a device suspended raises none. Returns kNoCall on a machine that cannot, kBusy if
// a suspend is already in progress and kTimedOut if a processor would not stop. Devices and the
// firmware's part are the caller's, as for machineSuspend. See kernel/suspend.md.
SystemCallError machineSuspendToIdle(const uint32_t *wakeLines, size_t count, SystemIdleWake &wake);

// The processors' half of machineSuspendToIdle. Architecture-specific; see arch/x86_64/sleep.cpp.
SystemCallError freezeProcessors(const uint32_t *wakeLines, size_t count, SystemIdleWake &wake);
} // namespace desktop::kernel
