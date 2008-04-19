/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright (C) 2003-2008 Andrew Harper
 * 
 * Debugging
 * Desktop Core Component
 ****************************************/

#ifndef DEBUG_H_13242D3
#define DEBUG_H_13242D3

#include <stdc.h>

#ifdef KDEBUG

#define DbgPrintf(...)	kpDebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
extern "C"
{
	int vsprintf(char* s, const char* format, va_list arg);
}

namespace Kernel
{
	void kpDebugInit();
	void kpDebugPrintf(const char* filename, int line, const char* message, ...);
}

#else
#define DbgPrintf(...)
#endif

#endif
