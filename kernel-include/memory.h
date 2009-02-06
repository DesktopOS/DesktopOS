/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Memory manager
* Desktop Core Component
****************************************/

#ifndef MM_H_131A37A
#define MM_H_131A37A

#include <object.h>

namespace Kernel
{
	class Process;
	class MemoryRange;

	class Mapping : public Object
	{
	public:
		Mapping(const char* name = 0, Object* file = 0, unsigned size = 4096, int flags = 0);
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

	Mapping* CreateMapping(const std::string& name="", int flags=0, CreateObjectMode createMode=CREATE_ONLY, Object* file=0, fileoffset size=0);
	void* MiAddMemoryRange(unsigned size = 0x1000, Flags flags = 0, void* preferredBase = 0, Mapping* sharedMapping = 0, Process* process = 0);
	MemoryRange* MiFindMemoryRange(void* address, Process* process = 0);
	void MiInitializeFreePages();
	bool MiRemoveMemoryRange(unsigned size, void* address, Process* process = 0);
	void* AllocateVirtualKernelMemory(unsigned size = 0x400000, Flags flags = NONE, void* preferredBase = (void*)0xC0000000, void* physicalBacking = 0);
	void* AllocateVirtualMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, unsigned processId = 0);
	void* AllocateVirtualUserMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, Process* process = 0);
	void* AllocatePhysicalMemory(unsigned size = 0x1000);
	void* AllocateLowMemory(int size = 512);
	int FreePhysicalMemory(void* address, unsigned size);
	int FreeVirtualMemory(void* address, unsigned size, Process* process = 0);
	int FreeVirtualMemoryByHandle(void* address, unsigned size, unsigned processId);
	void* MapByHandle(unsigned handle, void* base, unsigned process);
	void InitializePageTables();
	void* VirtualToPhysical(void* address);
	unsigned long read_cr0();
	void write_cr0(unsigned long);
	unsigned long* read_cr2();
	unsigned long* read_cr3();
	void write_cr3(unsigned long*);
	void load_segments();

	extern "C" void PageFault(unsigned error, unsigned);
}

#endif
