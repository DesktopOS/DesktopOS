/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Memory manager
* Desktop Core Component
****************************************/

#ifndef MM_H_131A37A
#define MM_H_131A37A

#include <stddef.h>

extern "C" void PageFault(unsigned error, unsigned);
void* operator new(size_t size);
void operator delete(void* p);

namespace Kernel
{
	namespace Memory
	{
		typedef struct
		{
			unsigned short limit;
			unsigned short base;
			unsigned char base2;
			unsigned short settings;
			unsigned char base3;
		} __attribute__ ((packed)) GDTEntry;

		typedef struct
		{
			unsigned short limit;
			unsigned long base;
		} __attribute__ ((packed)) GlobalDescriptorTable;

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

		void InitializeFreePages(unsigned);
		void InitializePageTables();
		unsigned* AllocatePhysicalPage();
		unsigned* AllocateVirtualPage(int pages = 999, Access rw = ReadWrite);
		void* Allocate(unsigned long size);
		void Free(void*);
		void Copy(void* src, void* dest, unsigned size);

		/*class PageDirectory
		{
		public:
			PageDirectory(unsigned long* address);
			void Initialize();
			void AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present);
			void SetPageTable(unsigned long* address, unsigned long* table, PermissionLevel perm = Supervisor, ReadWrite rw = Both, IsPresent present = Yes);
			unsigned long* GetPageTable(unsigned long* address);
			unsigned long* GetAddress();
			static PageDirectory* CurrentPageDirectory;
		private:
			unsigned long* pageDirectory;
		};

		class PageTable
		{
		public:
			PageTable(unsigned long* address);
			void MapMemory(unsigned long address, unsigned int megabytes);
			void SetEntry(unsigned long* index, unsigned long* address, PermissionLevel perm = Supervisor, ReadWrite rw = Both, IsPresent present = Yes);
			unsigned long* GetAddress();
			void Initialize();
		private:
			unsigned long* pageTable;
		};*/
	}
}

#endif
