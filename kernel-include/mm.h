/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Memory manager
* Desktop Core Component
****************************************/

#ifndef MM_H_131A37A
#define MM_H_131A37A

#include <const.h>
#include <rtl.h>

extern "C" void PageFault(unsigned error, unsigned);
void* operator new(size_t size);
void* operator new[](size_t size);
void operator delete(void* p);
void operator delete[](void* p);

namespace Kernel
{
	class Process;
	class MemoryRange;
	
	class Mapping : public Object
	{
	public:
		Mapping(const char* name = 0, Object* file = 0, unsigned size = 4096, Flags flags = NONE);
		void* Map(void* base=0, Process* process=0);
		
		Object* file;
		Flags flags;
		void* base;
		Process* originalProcess;
	};
	
	class MiVoidCompare
	{
	public:
		bool operator() (void* const p1, void* const p2) const;
	};

	extern "C"
	{
		void* MiAddMemoryRange(unsigned size = 0x1000, Flags flags = 0, void* preferredBase = 0, Mapping* sharedMapping = 0, Process* process = 0);
		MemoryRange* MiFindMemoryRange(void* address, Process* process = 0);
		void MiInitializeFreePages();
		bool MiRemoveMemoryRange(unsigned size, void* address, Process* process = 0);
		void* MmAllocateVirtualKernelMemory(unsigned size = 0x400000, Flags flags = NONE, void* preferredBase = (void*)0xC0000000, void* physicalBacking = 0);
		void* MmAllocateVirtualMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, unsigned processId = 0);
		void* MmAllocateVirtualUserMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, Process* process = 0);
		void* MmAllocatePhysicalMemory(unsigned size = 0x1000);
		void* MmAllocateLowMemory(int size = 512);
		int MmFreePhysicalMemory(void* address, unsigned size);
		int MmFreeVirtualMemory(void* address, unsigned size, Process* process = 0);
		int MmFreeVirtualMemoryByHandle(void* address, unsigned size, unsigned processId);
		void* MmMapByHandle(unsigned handle, void* base, unsigned process);
		void InitializePageTables();
		void* MmVirtualToPhysical(void* address);
		unsigned long read_cr0();
		void write_cr0(unsigned long);
		unsigned long* read_cr2();
		unsigned long* read_cr3();
		void write_cr3(unsigned long*);
		void load_segments();
	}
}

#endif
