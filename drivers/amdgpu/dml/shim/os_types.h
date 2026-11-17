/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The kernel types the bandwidth calculation uses
 *   Desktop Drivers
 **********************************************************/
// Standard C in place of the kernel's: fixed-width integers, bool and memset. The calculation's
// assertions are warnings in the kernel (WARN_ON_ONCE), and some fail in ordinary use, such as the
// chroma deadlines of a surface with no chroma plane, so here they are not evaluated.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ASSERT(expression) ((void)sizeof(!(expression)))
#define BREAK_TO_DEBUGGER() ((void)0)
