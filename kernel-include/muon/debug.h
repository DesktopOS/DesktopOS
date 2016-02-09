/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel debug support functions
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <muon/types.h>

#ifdef DBG
    #define DbgPrintf(...)  DebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
    #define DbgPrintf(...)
#endif

namespace Muon::Kernel
{
    void Breakpoint();
    void DebugPrintf(const char* filename, int line, const char* message, ...);
}
