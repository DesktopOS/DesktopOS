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
	void KePanic(char* message);
	void KeDisplayRegisterDump(void);
	void KeDisplayStackTrace(void);

	typedef struct
		{
			unsigned long eax;
			unsigned long ebx;
			unsigned long ecx;
			unsigned long edx;
			unsigned long esi;
			unsigned long edi;
			unsigned long esp;
			unsigned long ebp;
			unsigned long eip;
			unsigned short cs;
			unsigned short ds;
			unsigned short es;
			unsigned short fs;
			unsigned short gs;
			unsigned short ss;
		} __attribute__ ((packed)) Registers;

	extern "C" void get_registers(Registers);
}

#endif
