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

extern "C" void InitPDE();

namespace Kernel
{
	unsigned long* MmAllocatePage();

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

		void InitializeFreePages(unsigned);
		void StartPaging(unsigned long* directory);
		void PageFault(unsigned int error);

        enum PermissionLevel
		{
			Supervisor = 0,	User = 4
		};

		enum ReadWrite
		{
			Both = 2, Neither = 0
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
		};

		class Segments
		{
		public:
			Segments();
			void LoadGlobalDescriptorTable();
		private:
			GDTEntry gdt[256];
		};
	}
}

#endif
