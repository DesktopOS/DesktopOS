/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#include "mm.h"
using namespace Kernel::Memory;

PageDirectory::PageDirectory(unsigned long* address)
{
	if (!address)
		panic("Null page directory");
	pageDirectory = address;
}

void PageDirectory::Initialize()
{
	for (int i = 0; i < 1024; i++)
		AddPageTable(i, (unsigned long*)0, Supervisor, Both, No);
}

void PageDirectory::AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	pageDirectory[page] = (unsigned long)table;
	pageDirectory[page] = pageDirectory[page] | perm | rw | present;
}

unsigned long* PageDirectory::GetPageTable(unsigned long* address)
{
	int index = (unsigned long)address / 4194304;
	return (unsigned long*)index;
}

unsigned long* PageDirectory::GetAddress()
{
	return pageDirectory;
}

void Memory::StartPaging(unsigned long* directory)
{
	write_cr3(directory);
	write_cr0(read_cr0() | 0x80000000);
}

PageTable::PageTable(unsigned long* address)
{
	pageTable = address;
}

void PageDirectory::SetPageTable(unsigned long* address, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	int p = (unsigned long)address / 4194304;
	pageDirectory[p] = (unsigned long)table;
	pageDirectory[p] |= perm | rw | present;
	write_cr3(read_cr3());
}

void PageTable::MapMemory(unsigned long address, unsigned int megabytes)
{
	unsigned int iterations = megabytes * 256;
	for (unsigned int i = 0; i < iterations; i++)
	{
		pageTable[i] = (address | Supervisor | Both | Yes);
		address += 4096;
	}
}

unsigned long* PageTable::GetAddress()
{
	return pageTable;
}

void Memory::PageFault(unsigned int error)
{
   unsigned long* address = read_cr2();
   PageDirectory pageDir(read_cr3());
   if (!pageDir.GetPageTable(address))
   {
      PageTable pageTable;
      pageTable.SetEntry(address, (unsigned long*)Physical::AllocatePage());
      pageDir.SetPageTable(address, pageTable.GetAddress());
   }
   else
   {
      PageTable pageTable((unsigned long*)pageDir.GetPageTable(address));
      pageTable.SetEntry(address, (unsigned long*)Physical::AllocatePage());
   }
}