/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#include "mm.h"
#include "debug.h"
#include <rtl.h>
#include <io.h>
using namespace Kernel::Memory;

unsigned long* mmFreePages;
unsigned long mmNumFreePages;

PageDirectory::PageDirectory(unsigned long* address)
{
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
	return (unsigned long*)(pageDirectory[index] & 0xFFFFF000);
}

unsigned long* PageDirectory::GetAddress()
{
	return pageDirectory;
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

void PageTable::SetEntry(unsigned long* index, unsigned long* address, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	pageTable[(unsigned long)index/4096%1024] = ((unsigned long)address & 0xFFFFF000 | perm | rw | present);
}

void PageTable::Initialize()
{
	for (int i = 0; i < 1024; i++)
		pageTable[i] = 0;
}

unsigned long* PageTable::GetAddress()
{
	return pageTable;
}

void Kernel::Memory::PageFault(unsigned int error)
{
	Panic("Page fault in non-paged pool");
	unsigned long* address = read_cr2();
	PageDirectory pageDir(read_cr3());
	if (!pageDir.GetPageTable(address))
	{
		PageTable pageTable(MmAllocatePage());
		pageTable.Initialize();
		pageTable.SetEntry(address, MmAllocatePage());
		pageDir.SetPageTable(address, pageTable.GetAddress());
	}
	else
	{
		PageTable pageTable(pageDir.GetPageTable(address));
		pageTable.SetEntry(address, MmAllocatePage());
	}
}

void Kernel::Memory::InitializeFreePages(unsigned memory)
{
	mmNumFreePages = 0;
	mmFreePages = (unsigned long*)0xC0200000;
	unsigned start = (0x200000 + memory * 1024) / 4096 * 4096;
	for (unsigned i = start; i <= start + memory * 256; i += 4096)
	{
		mmFreePages[mmNumFreePages++] = (unsigned long*)i;
	}
}

unsigned long* Kernel::MmAllocatePage()
{
	return mmFreePages[--mmNumFreePages];
}
