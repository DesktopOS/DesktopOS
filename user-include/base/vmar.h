/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address ranges
 *   Desktop Base Library
 **********************************************************/
#pragma once

// The reservation calls have nothing to add over the system calls, so this forwards to the
// interface rather than restating them; see base/handle.h for why a forwarding header is a file of
// its own. A program that only wants memory wants base/memory.h instead, which is these three used
// the way the C library uses them.
#include <base/system/vmar.h>
