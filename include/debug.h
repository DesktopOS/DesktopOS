/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Kernel panic
* Desktop Core Component
****************************************/

#ifndef PANIC_H_131A37A
#define PANIC_H_131A37A

namespace Kernel
{
	void panic(char* message);
	void DisplayRegisterDump(void);
	void DisplayStackTrace(void);
}

#endif
