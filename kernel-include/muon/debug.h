/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support functions
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <muon/types.h>

#ifdef DBG
#define DbgPrintf(...) DebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
#define DbgPrintf(...)
#endif

namespace Desktop {
void Breakpoint();
void DebugPrintf(const char *filename, int line, const char *message, ...);
} // namespace Desktop
