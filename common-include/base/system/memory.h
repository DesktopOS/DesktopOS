/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Maps anonymous, zeroed, read/write memory. The hint is honoured only when it is zero. The address
// of the mapping is stored through `address`. The C library builds its heap and every thread
// control block out of this.
SystemCall SystemCallError allocateMemory(void *hint, size_t length, void **address);

// Unmaps a range obtained from allocateMemory.
SystemCall SystemCallError freeMemory(void *address, size_t length);
} // namespace desktop::base
