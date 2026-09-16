/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   I/O port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Lets the calling process execute `in` and `out` against `count` ports from `base`, and keeps
// letting it for the life of the process: there is no way to give a range back. Requires
// kGrantIoPorts on system.
//
// This is the port-space counterpart of pagesetCreatePhysical, and it is weaker in the same way
// that call is: the right is authority over the whole space rather than over one device's share of
// it, so the range a driver asks for is the one its device description gave it, not one the kernel
// checked. A driver declares the right in its manifest and the Device Manager tells it which ports
// its device decodes; see drivers/README.md.
//
// Ports are not exclusive. Two processes granted the same range both reach it, exactly as two
// pagesets over the same physical page both reach that.
//
// The handle, the right and the range are checked on every architecture, so a bad handle answers
// kBadFile, a handle without the right kAccess, and a count of zero or a range reaching past the
// sixteen bits an I/O address has kInvalid, wherever the program runs. Only the grant itself needs
// an I/O space: an architecture without one -- every one here but x86-64 -- answers kNoCall once
// the request has been found to be a good one. kOutOfBounds is a process that already holds as many
// separate ranges as it may.
SystemCall SystemCallError ioPortsGrant(SystemHandle system, uint32_t base, uint32_t count);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
