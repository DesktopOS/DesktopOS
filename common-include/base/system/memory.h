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

namespace desktop::base::system {

// Maps anonymous, zeroed, read/write memory. The hint is honoured only when it is zero. The result
// is the address of the mapping. The C library builds its heap and every thread control block out
// of this.
SystemCall long allocateMemory(void *hint, size_t length);

// Unmaps a range obtained from allocateMemory.
SystemCall long freeMemory(void *address, size_t length);
} // namespace desktop::base::system
