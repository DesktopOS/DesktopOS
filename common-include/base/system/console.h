/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base::system {

// Writes to the console. The result is the number of bytes written, which can be short if only part
// of the buffer was mapped. The descriptor must be 1 or 2 -- there is no descriptor table yet, and
// both go to the same console -- and anything else is -kSystemCallErrorBadFile.
SystemCall long write(long descriptor, const void *buffer, size_t length);
} // namespace desktop::base::system
