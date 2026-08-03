/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support functions
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/types.h>

#ifdef DBG
#define DbgPrintf(...) debugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
#define DbgPrintf(...)
#endif

namespace desktop {
void breakpoint();
void debugPrintf(const char *filename, int line, const char *message, ...);
} // namespace desktop
