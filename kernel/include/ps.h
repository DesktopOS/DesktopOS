/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Process Management
* Desktop Core Component
****************************************/

#ifndef PS_H_131F17E
#define PS_H_131F17E

namespace Kernel
{
	namespace Process
	{
		typedef struct
		{
			unsigned long edi, esi, ebp, esp, ebx, edx, ecx, eax;
			unsigned long eip, eflags;
			unsigned long id;
			int priority;
			char name[256];
		} ProcessInfo;

		extern "C" int save_registers(ProcessInfo info);

		void RunNextTask();
		void AddTask(void(*address)());
		void InitializeScheduler();
	}
}

#endif
