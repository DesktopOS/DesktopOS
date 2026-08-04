/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>

namespace desktop::base {

// Destroys the calling thread. Takes an exit code and does not return.
[[noreturn]] SystemCall void exitThread(long code);

// Sets the calling thread's thread pointer, which on x86_64 is the base of fs. Takes the address
// the thread control block sits at. It is read back through fs-relative addressing by every
// thread-local access the C library makes.
SystemCall SystemCallError setThreadPointer(void *address);
} // namespace desktop::base
