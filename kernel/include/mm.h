/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Memory manager
* Desktop Core Component
****************************************/

#ifndef MM_H_131A37A
#define MM_H_131A37A

#include <const.h>
#include <rtl.h>
#include <ps.h>

typedef unsigned long size_t;
typedef unsigned off_t;
extern "C" void PageFault(unsigned error, unsigned);
void* operator new(size_t size);
void* operator new[](size_t size);
void operator delete(void* p);
void operator delete[](void* p);
void *memcpy(void *s1, const void *s2, size_t n);
void *memset(void *s, int c, size_t n);
void* sbrk(int addr);

namespace Kernel
{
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

	extern "C"
	{
		void* MmAllocateVirtualKernelMemory(unsigned size = 0x400000, Flags flags = NONE, void* preferredBase = (void*)0xC0000000, void* physicalBacking = 0);
		void* MmAllocateVirtualMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, unsigned processId = 0);
		void* MmAllocateVirtualUserMemory(unsigned size = 0x1000, Flags flags = NONE, void* preferredBase = 0, void* physicalBacking = 0, Process* process = 0);
		void MiInitializeFreePages();
		void* MmAllocatePhysicalMemory(unsigned size = 4096);
		void* MmAllocateLowMemory(int size = 512);
		int MmFreePhysicalMemory(void* address, unsigned size);
		void* MmMapByHandle(unsigned handle, void* base, unsigned process);
	}
		
	namespace Memory
	{
		extern "C" unsigned long read_cr0();
		extern "C" void write_cr0(unsigned long);
		extern "C" unsigned long* read_cr2();
		extern "C" unsigned long* read_cr3();
		extern "C" void write_cr3(unsigned long*);
		extern "C" void load_segments();

        enum PermissionLevel
		{
			Supervisor = 0,	User = 4
		};

		enum Access
		{
			ReadWrite = 2, ReadOnly = 0
		};

		enum IsPresent
		{
			Yes = 1, No = 0
		};

		extern "C"
		{
			void InitializePageTables();
			void* Allocate(unsigned long size, bool align = false);
			void Free(void*);
			void Copy(const void* src, void* dest, unsigned size);
			void FillBuffer(void* buffer, unsigned char c, unsigned size);
			void* VirtualToPhysical(void* address);
		}
	}
}

#endif
