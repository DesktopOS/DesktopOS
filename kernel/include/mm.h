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
			PageDirectory(unsigned long* address);
			void Initialize();
			void AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present);
			unsigned long* GetPageTable(unsigned long* address);
			unsigned long* GetAddress();
		private:
			unsigned long* pageDirectory;
		};

		class PageTable
		{
		public:
			PageTable(unsigned long* address);
			void MapMemory(unsigned long address, unsigned int megabytes);
			unsigned long* GetAddress();
		private:
			unsigned long* pageTable;
		};

		namespace Physical
		{
			unsigned long* AllocatePage();
			void InitializeFreePages();
		}

		void StartPaging(unsigned long* directory);
		PageDirectory CurrentPageDirectory;
	}
}

#endif
