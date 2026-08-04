/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handles
 *   Desktop Base Library
 **********************************************************/
#include <base/handle.h>
#include <base/system/handle.h>

namespace desktop::base {

// Straight over the system call, unlike write and exit, which go through the C library so that
// buffered output and atexit handlers are not lost. There is no C library entry point that means
// this: a handle is not a file descriptor, and the C library has nothing buffered against one.
long closeHandle(long value) { return system::closeHandle(value); }
} // namespace desktop::base
