/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#ifndef PAGING_H_131A37A
#define PAGING_H_131A37A

namespace Kernel
{
	namespace Memory
	{
		extern "C" unsigned int read_cr0();
		extern "C" void write_cr0(unsigned long);
		extern "C" unsigned int read_cr3();
		extern "C" void write_cr3(unsigned long*);

        enum PermissionLevel
		{
			Supervisor = 0,	User = 4
		};

		enum ReadWrite
		{
			Both = 2
		};

		enum IsPresent
		{
			Yes = 1, No = 0
		};

		class PageDirectory
		{
		public:
			PageDirectory();
			void AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present);
			void StartPaging();
		private:
			unsigned long* pageDirectory;
		};

		class PageTable
		{
		public:
			PageTable();
			void MapMemory(unsigned long address, unsigned int megabytes);
			unsigned long* GetAddress();
		private:
			unsigned long* pageTable;
		};
	}
}

#endif
