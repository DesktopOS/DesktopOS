/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#include <base/process.h>
#include <stdlib.h>

namespace desktop::base {

// Over the C library's exit rather than over the system call, so that a program leaving from here
// still runs its atexit handlers and flushes what printf has buffered. Exiting through the trap
// directly would discard both.
void exit(long code) { ::exit(static_cast<int>(code)); }
} // namespace desktop::base
