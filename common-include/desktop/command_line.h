/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot command line limit
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <stddef.h>

namespace desktop {

// The bytes a machine keeps of its boot command line, terminator included: the EFI loader's buffer
// and the kernel's, and what the installer checks a line against. Neither the loader nor the kernel
// reports a longer line it cuts short, so whatever writes one refuses it first. tools/run.py
// repeats the number.
//
// A person types a few words, but a test run adds the addresses of its servers and fixtures.
inline constexpr size_t kCommandLineCapacity = 4096;
} // namespace desktop
