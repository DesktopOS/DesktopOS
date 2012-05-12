/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright (C) 2003-2011 Andrew Harper
 *
 * Debugging
 * Desktop Core Component
 ****************************************/

#ifndef DEBUG_H_13242D3
#define DEBUG_H_13242D3

#define KDEBUG

namespace Kernel
{
	void Breakpoint();
	void Panic(const char* message, void* param1 = 0, void* param2 = 0, void* param3 = 0, void* param4 = 0) __attribute__((noreturn));
}

#ifdef KDEBUG

#define DbgPrintf(...)	kpDebugPrintf(__FILE__, __LINE__, __VA_ARGS__);

namespace Kernel
{
	void kpDebugInit();
	void kpDebugPrintf(const char* filename, int line, const char* message, ...);
}

#else
#define DbgPrintf(...)
#endif

#endif
