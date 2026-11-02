/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Capturing a crashed process
 *   Desktop Crash Reporter
 **********************************************************/
#pragma once
#include "record.h"
#include "symbols.h"
#include <base/system/handle.h>

namespace desktop::crashreporter {

// Fills `crash` from the stopped process, through a handle with ProcessRights::kInspect: every
// thread's registers and the program counters of its frames, the loaded objects, and the memory
// of each thread's stack from its stack pointer up. Only the kernel is asked, never the process or
// a service it may be serving, so nothing here can wait for the crashed process. See
// services/crashreporter.md#capturing.
void capture(ProcessHandle process, Crash &crash);

// Names each frame's object and function, and fills in the build IDs the process's memory did not
// give, from the objects' files. Reads files, so a crashed service is ended before this.
void name(Crash &crash, SymbolCache &symbols);
} // namespace desktop::crashreporter
