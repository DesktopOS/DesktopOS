/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Paging support
* Desktop Core Component
****************************************/

#include "mm/paging.h"
using namespace Kernel::Memory;

PageDirectory::PageDirectory()
{
	pageDirectory = (unsigned long*)0x0009C000;
	for (int i = 0; i < 1024; i++)
		AddPageTable(i, (unsigned long*)0, Supervisor, Both, No);
}

void PageDirectory::AddPageTable(int page, unsigned long* table, PermissionLevel perm, ReadWrite rw, IsPresent present)
{
	pageDirectory[page] = (unsigned long)table;
	pageDirectory[page] = pageDirectory[page] | perm | rw | present;
}

void PageDirectory::StartPaging()
{
	write_cr3(pageDirectory);
	write_cr0(read_cr0() | 0x80000000);
}

PageTable::PageTable()
{
	pageTable = (unsigned long*)0x0009D000;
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
