/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Memory manager
* Desktop Core Component
****************************************/

#ifndef MM_H_131A37A
#define MM_H_131A37A

#include <const.h>
#include <rtl.h>

typedef unsigned size_t;
typedef unsigned off_t;
extern "C" void PageFault(unsigned error, unsigned);
void* operator new(size_t size);
void* operator new[](size_t size);
void operator delete(void* p);
void operator delete[](void* p);
void* mmap(void *start, size_t length, int prot, int flags, int fd, off_t offset);
int munmap(void *start, size_t length);
void *memcpy(void *s1, const void *s2, size_t n);
void *memset(void *s, int c, size_t n);
void* sbrk(int addr);

namespace Kernel
{
	class MemoryRange : public Item
	{
	public:
		MemoryRange(int type, unsigned start, unsigned end);
		int type;
		unsigned start;
		unsigned end;
	};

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
			void InitializeFreePages();
			void InitializePageTables();
			unsigned* AllocatePhysicalPage(int pages = 1);
			unsigned* AllocateLargePhysicalPage(int pages = 1);
			unsigned* AllocateLargeVirtualPage(int pages = 1, Access rw = ReadWrite);
			unsigned* AllocateVirtualMemory(unsigned size = 4096, unsigned base = 0, Access rw = ReadWrite);
			void* Allocate(unsigned long size, bool align = false);
			void Free(void*);
			void Copy(void* src, void* dest, unsigned size);
			void FillBuffer(void* buffer, unsigned char c, unsigned size);
			void* VirtualToPhysical(void* address);
		}
	}
}

#endif
