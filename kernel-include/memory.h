/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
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

    class Memory
    {
    public:
        static size_t Total;
    };

	enum AllocationFlags
	{
		ALLOCATE_ALLOW_USERMODE = 1,
		ALLOCATE_GLOBAL_CACHE = 2,
		ALLOCATE_LARGE_PAGES = 4,
		ALLOCATE_SUGGESTED_BASE = 8
	};

	class Mapping : public Object
	{
	public:
		Mapping(const char* name = 0, Object* file = 0, unsigned size = 4096, int flags = 0);
		void* Map(void* base=0, Process* process=0);

		Object* file;
		void* base;
		Process* originalProcess;
	};

	class MemoryRange
	{
	public:
		MemoryRange(Flags flags, unsigned start, unsigned end, Mapping* map=0);
		Flags flags;
		Mapping* map;
		unsigned start;
		unsigned end;
	};

	class MiVoidCompare
	{
	public:
		bool operator() (void* const p1, void* const p2) const;
	};

	Mapping* CreateMapping(const std::string& name = "",
                           int flags = 0,
                           CreateObjectMode::Enum createMode = CreateObjectMode::CreateOnly,
                           Object* file = nullptr,
                           fileoffset size = 0);

	void* MiAddMemoryRange(unsigned size = 0x1000, Flags flags = 0, void* preferredBase = 0, Mapping* sharedMapping = 0, Process* process = 0);
	MemoryRange* MiFindMemoryRange(void* address, Process* process = 0);
	void MiInitializeFreePages();
	bool MiRemoveMemoryRange(unsigned size, void* address, Process* process = 0);
	void* AllocateKernelVirtualMemory(unsigned size, int permissions, int flags = 0, void* preferredBase = 0);
	void* AllocateUserVirtualMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, Process* process = 0);
	void* AllocatePhysicalMemory(unsigned size = 0x1000);
	void* AllocateLowMemory(int size = 512);
	void FreePhysicalMemory(void* address, unsigned size);
	int FreeVirtualMemory(void* address, unsigned size, Process* process = 0);
	int FreeVirtualMemoryByHandle(void* address, unsigned size, unsigned processId);
	void* MapByHandle(unsigned handle, void* base, unsigned process);
	void* MapPhysicalMemory(void* physicalAddress);
	void InitializePageTables();
	unsigned PrvSmallVirtualKernelPageHelper(unsigned base, unsigned size, bool doAllocation, int permissions, int flags);
	void UnmapPhysicalMemory(void* virtualAddress);
	void* VirtualToPhysical(void* address);
	unsigned long read_cr0();
	void write_cr0(unsigned long);
	unsigned long* read_cr2();
	unsigned long* read_cr3();
	void write_cr3(unsigned long*);
	void load_segments();

	extern "C" void PageFault(unsigned error, unsigned);

	namespace Private
	{
		void InvalidateTLBPage(void* virtualAddress);
		void InvalidateUserTLB();
	}
}

#endif
