/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot command line
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>

namespace desktop::kernel {

// What the boot loader was told to hand this kernel: a line of whitespace separated words, chosen
// at the moment of booting rather than at the moment of building.
//
// The kernel reads none of it and gives none of it meaning. It is captured here because this is the
// only place it passes through -- a Multiboot2 tag on the PC, /chosen/bootargs on a board with a
// devicetree, both of them in memory that is unmapped long before any program runs -- and it is
// answered to user space by systemCommandLine, where the words are given their meaning. See
// library/commandline.md.
//
// Never null. A machine booted without one has an empty line.
const char *commandLine();

// Copies at most `bound` bytes, stopping at the first zero byte, which is what lets a caller pass
// the size of the field the line arrived in rather than measuring it first.
//
// Copied rather than pointed at, and into a fixed buffer: this runs during machine startup, before
// there is an allocator and before the firmware's handoff is taken apart. A line longer than the
// buffer is kept as much of as fits, because a truncated line is more use to whoever typed it than
// none at all.
void setCommandLine(const char *text, size_t bound);
} // namespace desktop::kernel
