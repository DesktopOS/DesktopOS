/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Minidumps
 *   Desktop Crash Reporter
 **********************************************************/
#pragma once
#include "record.h"
#include <cstdint>
#include <vector>

namespace desktop::crashreporter {

// The crash as a minidump, the format Windows defined and Breakpad, Crashpad and lldb read: the
// stopped threads' registers, each thread's stack, the loaded objects with their build IDs, and
// the exception. See services/crashreporter.md#minidumps for what each stream holds.
std::vector<uint8_t> minidump(const Crash &crash);
} // namespace desktop::crashreporter
