/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   I/O port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Allows the calling process to use `in` and `out` on `count` ports from `base`, for the life of
// the process; grants cannot be returned. Requires kGrantIoPorts.
//
// The right covers the whole space, including ports the kernel uses, so it is for the ACPI service
// alone, whose interpreter reaches ports only the firmware's methods name. A driver opens its
// device's ports with deviceGrantPorts instead, which is limited to them; see drivers/README.md.
//
// Ports are not exclusive: two processes granted the same range can both use it, just as two
// pagesets over one physical page both reach it.
//
// The handle, right and range are checked on every architecture: a bad handle returns kBadFile, a
// missing right kAccessDenied, and a zero count or a range past the 16-bit I/O space kInvalid. Only
// the grant needs an I/O space; on architectures without one (every one here but x86-64) a valid
// request returns kNoCall. kOutOfBounds means the process already holds the maximum number of
// ranges.
SystemCall SystemCallError ioPortsGrant(SystemHandle system, uint32_t base, uint32_t count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/ioport.calls.h>
