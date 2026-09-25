/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Stopping the machine
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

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
} // namespace desktop::kernel
