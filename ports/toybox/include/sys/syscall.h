/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Placeholder for the Linux system call numbers
 *   toybox port
 **********************************************************/
#pragma once

// toys.h includes this unconditionally. There are no Linux system call numbers here -- the kernel
// interface is the handle calls in common-include/base/system -- and nothing in the commands this
// port builds reaches syscall() at all. It is empty rather than absent so that the include
// resolves; a command that wanted a number would fail to compile, which is the right answer.
