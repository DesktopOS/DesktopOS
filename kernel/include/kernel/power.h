/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Stopping the machine
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

namespace desktop::kernel {

// What a machine can be asked to do with its power, implemented per board under kernel/machine.
//
// Neither returns when it works. A return means this machine has no such path, and the system call
// answers kNoCall: a PC cannot be turned off without \_S5_ out of the DSDT, which means the AML
// interpreter, which is the Acpi service's rather than the kernel's.
//
// Nothing here ends a program or flushes a volume. That ordering is services/power.md's.
void machinePowerOff();
void machineReset();
} // namespace desktop::kernel
