/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot command line
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <stdint.h>

namespace desktop::kernel {

// The boot command line: whitespace-separated words chosen at boot rather than build time.
//
// The kernel interprets the few words it must act on before any program runs, such as `smp=`,
// since the processor count is decided then, and `iommu=`, since translation starts then.
// Everything else is stored and passed on: the line arrives in memory that is unmapped long before
// any program runs (a file on the boot volume on the PC, /chosen/bootargs on a devicetree), and
// user space reads it through systemCommandLine. library/commandline.md lists every word.
//
// Never null; empty if the machine was booted without one.
const char *commandLine();

// The decimal value of `key=`, or `fallback` if no word has the key, the value is empty, or it is
// not a number. For the few options the kernel must read before user space exists; see
// library/commandline.md for program options.
uint64_t commandLineNumber(const char *key, uint64_t fallback);

// The same, from `line` rather than the stored line, reading at most `bound` bytes of it, for boot
// before the line is stored: placeKernel reads aslr= while it may print nothing.
uint64_t commandLineNumber(const char *line, size_t bound, const char *key, uint64_t fallback);

// Copies at most `bound` bytes, stopping at the first zero byte, so callers can pass the size of
// the field the line arrived in.
//
// Copied into a fixed buffer because this runs during machine startup, before there is an allocator
// and before the firmware handoff is released. A longer line is truncated, which is more useful to
// whoever typed it than dropping it.
void setCommandLine(const char *text, size_t bound);
} // namespace desktop::kernel
