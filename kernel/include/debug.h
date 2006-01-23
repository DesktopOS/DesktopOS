/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Kernel panic
* Desktop Core Component
****************************************/

#ifndef PANIC_H_131A37A
#define PANIC_H_131A37A

namespace Kernel
{
	extern "C" void Panic(char* message, unsigned param = 0);
}

#endif
